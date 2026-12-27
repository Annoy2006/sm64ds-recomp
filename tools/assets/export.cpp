#include "export.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <sstream>

#include "lz.hpp"
#include "narc.hpp"
#include "png_codec.hpp"
#include "render3d_tex.hpp"
#include "tool_lang.hpp"

namespace assets {

using toollang::tr;

namespace {

constexpr double kPi = 3.14159265358979323846;

std::string hex16(uint64_t v) {
    char buf[17];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(v));
    return buf;
}

// A name from the game as part of a file name: letters, digits, - and _ kept, the rest _.
std::string file_part(const std::string& s, const std::string& fallback) {
    std::string r;
    for (const char c : s) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
        r.push_back(ok ? c : '_');
    }
    return r.empty() ? fallback : r;
}

uint32_t argb5(uint16_t c, uint32_t alpha) {
    auto e = [](uint32_t v) { return (v << 3) | (v >> 2); };
    return (alpha << 24) | (e(c & 31) << 16) | (e((c >> 5) & 31) << 8) | e((c >> 10) & 31);
}

bool power_of_two(int v) { return v >= 8 && v <= 1024 && (v & (v - 1)) == 0; }

int log2i(int v) {
    int n = 0;
    while ((1 << n) < v) ++n;
    return n;
}

std::vector<uint8_t> read_file(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

// ---- Matrices of the rest pose (row vectors, as the DS: v' = v * M) ---------------------------------

struct M43 {
    double m[4][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {0, 0, 0}};
};

M43 concat(const M43& a, const M43& b) {  // a, then b
    M43 r;
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 3; ++j) {
            double v = i == 3 ? b.m[3][j] : 0;
            for (int k = 0; k < 3; ++k) v += a.m[i][k] * b.m[k][j];
            r.m[i][j] = v;
        }
    return r;
}

// A bone's own matrix (ModelComponents.cpp: func_02045178, with the scale func_02048234): rows of the
// rotation scaled by the bone's scale, then its translation.
M43 bone_matrix(const BmdBone& b) {
    auto angle = [](uint16_t a) { return (a & 0xFFF) * 2 * kPi / 4096; };
    const double sa = std::sin(angle(b.rot[0])), ca = std::cos(angle(b.rot[0]));
    const double sb = std::sin(angle(b.rot[1])), cb = std::cos(angle(b.rot[1]));
    const double sc = std::sin(angle(b.rot[2])), cc = std::cos(angle(b.rot[2]));
    M43 m;
    const double r[3][3] = {{cb * cc, cb * sc, -sb},
                            {sb * sa * cc - ca * sc, ca * cc + sb * sa * sc, cb * sa},
                            {sa * sc + sb * ca * cc, sb * ca * sc - sa * cc, cb * ca}};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) m.m[i][j] = r[i][j] * b.scale[i] / 4096.0;
    for (int j = 0; j < 3; ++j) m.m[3][j] = b.trans[j] / 4096.0;
    return m;
}

// The transforms of the rest pose: each bone's matrix times its parent's, from bone 0 down the child
// and sibling links (UpdateVertsUsingBones); the weighted matrices past them are identities there (the
// game blends bone matrices with their inverse rest pose).
std::vector<M43> rest_pose(const Bmd& m) {
    std::vector<M43> t(m.bones.size() + m.weighted);
    std::vector<bool> seen(m.bones.size(), false);
    std::vector<size_t> stack;
    if (!m.bones.empty()) stack.push_back(0);
    while (!stack.empty()) {
        const size_t i = stack.back();
        stack.pop_back();
        if (i >= m.bones.size() || seen[i]) continue;
        seen[i] = true;
        const BmdBone& b = m.bones[i];
        const long parent = static_cast<long>(i) + b.parent;
        const M43 base = b.parent && parent >= 0 && static_cast<size_t>(parent) < m.bones.size() ? t[static_cast<size_t>(parent)] : M43{};
        t[i] = concat(bone_matrix(b), base);
        if (b.sibling) stack.push_back(static_cast<size_t>(static_cast<long>(i) + b.sibling));
        if (b.child) stack.push_back(static_cast<size_t>(static_cast<long>(i) + b.child));
    }
    // Bones the links do not reach: on their own.
    for (size_t i = 0; i < m.bones.size(); ++i)
        if (!seen[i]) t[i] = bone_matrix(m.bones[i]);
    return t;
}

// A billboard's matrix as func_02044534 builds it with no model matrix and no scale: the place of the
// bone, its turn within the picture's plane only, no scale, facing along z.
M43 facing(const M43& a) {
    M43 r;
    for (int k = 0; k < 3; ++k) r.m[3][k] = a.m[3][k];
    const double y2 = a.m[1][0] * a.m[1][0] + a.m[1][1] * a.m[1][1];
    if (y2 > 1.0 / 1024) {  // 0x4000 in the game's units
        const double l = std::sqrt(y2), x = a.m[1][0] / l, y = a.m[1][1] / l;
        r.m[0][0] = y, r.m[0][1] = -x, r.m[1][0] = x, r.m[1][1] = y;
    } else {
        const double x2 = a.m[0][0] * a.m[0][0] + a.m[0][1] * a.m[0][1];
        const double l = x2 > 0 ? std::sqrt(x2) : 1, x = x2 > 0 ? a.m[0][0] / l : 1, y = x2 > 0 ? a.m[0][1] / l : 0;
        r.m[0][0] = x, r.m[0][1] = y, r.m[1][0] = -y, r.m[1][1] = x;
    }
    return r;
}

int sext(uint32_t v, int bits) { return static_cast<int>(v << (32 - bits)) >> (32 - bits); }

}  // namespace

int gx_param_count(uint8_t c) {
    switch (c) {
        case 0x16: case 0x18: return 16;
        case 0x17: case 0x19: return 12;
        case 0x1A: return 9;
        case 0x1B: case 0x1C: case 0x70: return 3;
        case 0x23: case 0x71: return 2;
        case 0x34: return 32;
        case 0x10: case 0x12: case 0x13: case 0x14: case 0x20: case 0x21: case 0x22: case 0x24: case 0x25:
        case 0x26: case 0x27: case 0x28: case 0x29: case 0x2A: case 0x2B: case 0x30: case 0x31: case 0x32:
        case 0x33: case 0x40: case 0x50: case 0x60: case 0x72: return 1;
        default: return 0;
    }
}

void texture_matrix(const BmdMaterial& mat, int tw, int th, double tm[4][2]) {
    const double init[4][2] = {{1, 0}, {0, 1}, {0, 0}, {0, 0}};
    for (int i = 0; i < 4; ++i) tm[i][0] = init[i][0], tm[i][1] = init[i][1];
    if ((mat.teximage >> 30) != 1 || tw <= 0 || th <= 0) return;
    const double sn = std::sin((mat.rotation & 0xFFF) * 2 * kPi / 4096) * 4096,
                 cs = std::cos((mat.rotation & 0xFFF) * 2 * kPi / 4096) * 4096;
    const double ss = mat.scale_s, st = mat.scale_t;
    const double sSin = ss * sn / 4096, sCos = ss * cs / 4096, tSin = st * sn / 4096, tCos = st * cs / 4096;
    tm[0][0] = sCos / 4096;
    tm[0][1] = tSin * -th / tw / 4096;
    tm[1][0] = sSin * tw / th / 4096;
    tm[1][1] = tCos / 4096;
    tm[3][0] = (tw * (ss - (sSin + sCos)) * 8 - tw * (ss * mat.trans_s / 256)) / 4096;
    tm[3][1] = (th * (tSin - tCos - st + 0x2000) * 8 + th * (st * mat.trans_t / 256)) / 4096;
}

namespace {

int param_count(uint8_t c) { return gx_param_count(c); }

}  // namespace

bool decode_texture(const Bmd& m, uint32_t texture, uint32_t palette, bool color0, Picture& out, uint64_t& id,
                    std::string& error) {
    if (texture >= m.textures.size()) {
        error = tr("no texture", "keine Textur");
        return false;
    }
    const BmdTexture& t = m.textures[texture];
    const uint32_t format = t.format();
    if (format == 0) {
        error = tr("format 0 (no texture)", "Format 0 (keine Textur)");
        return false;
    }
    if (!power_of_two(t.width) || !power_of_two(t.height)) {
        error = tr("size ", "Größe ") + std::to_string(t.width) + " x " + std::to_string(t.height);
        return false;
    }
    static constexpr uint32_t kBits[8] = {0, 8, 2, 4, 8, 2, 8, 16};
    const uint32_t n = static_cast<uint32_t>(t.width * t.height), bytes = n * kBits[format] / 8;
    const uint8_t* texels = m.at(t.data, bytes);
    if (!texels) {
        error = tr("picture data outside the file", "Bilddaten außerhalb der Datei");
        return false;
    }
    std::vector<uint8_t> image;
    if (format == 5) {  // the block indices as the hardware finds them: at 0x20000 for texels at 0
        const uint32_t idx_bytes = n / 16 * 2;
        const uint8_t* idx = m.at(t.data + t.size, idx_bytes);  // Model4.cpp: right after the texels
        if (!idx || bytes > 0x20000) {
            error = tr("block indices outside the file", "Blockindizes außerhalb der Datei");
            return false;
        }
        image.assign(0x20000 + idx_bytes, 0);
        std::copy(texels, texels + bytes, image.begin());
        std::copy(idx, idx + idx_bytes, image.begin() + 0x20000);
    } else {
        image.assign(texels, texels + bytes);
    }
    std::vector<uint8_t> pal(0x20000, 0);  // past the file's palette: zeros, nothing wraps around
    if (format != 7) {
        if (palette >= m.palettes.size()) {
            error = tr("without a palette", "ohne Palette");
            return false;
        }
        const BmdPalette& p = m.palettes[palette];
        const uint8_t* colors = m.at(p.data, std::min<uint32_t>(p.size, 0x20000));
        if (!colors) {
            error = tr("palette outside the file", "Palette außerhalb der Datei");
            return false;
        }
        std::copy(colors, colors + std::min<uint32_t>(p.size, 0x20000), pal.begin());
    }
    const uint32_t tp = (format << 26) | (static_cast<uint32_t>(log2i(t.width) - 3) << 20) |
                        (static_cast<uint32_t>(log2i(t.height) - 3) << 23) | (color0 ? 1u << 29 : 0);
    const ds::tex3d::Texture tx = ds::tex3d::Texture::of(image, pal, tp, 0);
    out.width = t.width;
    out.height = t.height;
    out.pixels.resize(n);
    for (int y = 0; y < t.height; ++y)
        for (int x = 0; x < t.width; ++x) {
            int a = 31;
            const uint16_t c = tx.fetch(x, y, a);
            out.pixels[static_cast<size_t>(y) * t.width + x] = argb5(c, static_cast<uint32_t>((a * 255 + 15) / 31));
        }
    id = ds::tex3d::identity(tx);
    return true;
}

std::string model_obj(const Bmd& m, const std::string& mtl, const std::vector<std::string>& texture_file,
                      std::string& mtl_text, std::vector<std::string>& notes) {
    const std::vector<M43> pose = rest_pose(m);
    const double unit = std::ldexp(1.0, m.scale_shift) / 4096.0;
    std::ostringstream v, vt, vn, f;
    v.setf(std::ios::fixed);
    v.precision(6);
    vt.setf(std::ios::fixed);
    vt.precision(6);
    vn.setf(std::ios::fixed);
    vn.precision(4);
    size_t nv = 0, nt = 0, nn = 0;
    std::set<std::string> unknown;
    std::vector<std::string> names(m.materials.size());
    {
        std::set<std::string> used;
        for (size_t i = 0; i < m.materials.size(); ++i) {
            std::string n = file_part(m.materials[i].name, "material" + std::to_string(i));
            while (used.count(n)) n += "_";
            used.insert(n);
            names[i] = n;
        }
    }
    struct Vert {
        size_t v = 0, t = 0, n = 0;
    };
    std::set<std::string> objects;
    for (size_t bi = 0; bi < m.bones.size(); ++bi) {
        const BmdBone& bone = m.bones[bi];
        // ModelComponents::Render draws every bone; bit 0 only sends it the billboard way (func_02044534).
        if (bone.materials.empty()) continue;
        const bool billboard = bone.flags & 1;
        std::string object = file_part(bone.name, "teil" + std::to_string(bi));
        while (objects.count(object)) object += "_";
        objects.insert(object);
        f << "o " << object << "\n";
        for (size_t j = 0; j < bone.materials.size() && j < bone.lists.size(); ++j) {
            const uint32_t mi = bone.materials[j], gi = bone.lists[j];
            if (gi >= m.groups.size()) continue;
            const BmdMaterial* mat = mi < m.materials.size() ? &m.materials[mi] : nullptr;
            if (mat && (mat->polyattr & 0x80000000u)) continue;  // bit 31: the game does not draw it
            int tw = 0, th = 0;
            if (mat && mat->texture < m.textures.size()) {
                tw = m.textures[mat->texture].width;
                th = m.textures[mat->texture].height;
            }
            const bool textured = tw > 0 && th > 0 && mi < texture_file.size() && !texture_file[mi].empty();
            // The texture matrix of the "texture coordinates" mode (ModelComponents::func_02044b30).
            double tm[4][2] = {{1, 0}, {0, 1}, {0, 0}, {0, 0}};
            if (mat) texture_matrix(*mat, tw, th, tm);
            f << "usemtl " << (mat ? names[mi] : std::string("none")) << "\n";
            for (const BmdList& list : m.groups[gi]) {
                std::vector<M43> slots;
                for (const uint8_t ti : list.transforms) {
                    const uint32_t k = ti == 0xFF ? kNone : m.transform(ti);
                    const M43 at = k < pose.size() ? pose[k] : M43{};
                    slots.push_back(billboard ? facing(at) : at);
                }
                M43 cur = slots.empty() ? M43{} : slots.back();
                const uint8_t* d = m.at(list.data, list.size);
                if (!d) continue;
                const uint32_t words = list.size / 4;
                auto word = [&](uint32_t i) {
                    return uint32_t{d[4 * i]} | (uint32_t{d[4 * i + 1]} << 8) | (uint32_t{d[4 * i + 2]} << 16) |
                           (uint32_t{d[4 * i + 3]} << 24);
                };
                int32_t pos[3] = {0, 0, 0};
                double nrm[3] = {0, 0, 0}, s = 0, t = 0;
                bool have_normal = false, have_color = false;
                uint16_t color = 0x7FFF;
                int prim = -1;
                std::vector<Vert> verts;
                auto flush = [&]() {
                    auto face = [&](std::initializer_list<size_t> idx) {
                        f << "f";
                        for (const size_t i : idx) {
                            const Vert& q = verts[i];
                            f << ' ' << q.v;
                            if (q.t || q.n) f << '/';
                            if (q.t) f << q.t;
                            if (q.n) f << '/' << q.n;
                        }
                        f << "\n";
                    };
                    const size_t c = verts.size();
                    if (prim == 0)
                        for (size_t i = 0; i + 2 < c; i += 3) face({i, i + 1, i + 2});
                    else if (prim == 1)
                        for (size_t i = 0; i + 3 < c; i += 4) face({i, i + 1, i + 2, i + 3});
                    else if (prim == 2)
                        for (size_t i = 2; i < c; ++i) {
                            if (i % 2 == 0) face({i - 2, i - 1, i});
                            else face({i - 1, i - 2, i});
                        }
                    else if (prim == 3)
                        for (size_t i = 3; i < c; i += 2) face({i - 3, i - 2, i, i - 1});
                    verts.clear();
                };
                auto vertex = [&]() {
                    const double x = pos[0] * unit, y = pos[1] * unit, z = pos[2] * unit;
                    double w[3];
                    for (int k = 0; k < 3; ++k) w[k] = x * cur.m[0][k] + y * cur.m[1][k] + z * cur.m[2][k] + cur.m[3][k];
                    v << "v " << w[0] << ' ' << w[1] << ' ' << w[2];
                    if (have_color)
                        v << ' ' << (color & 31) / 31.0 << ' ' << ((color >> 5) & 31) / 31.0 << ' ' << ((color >> 10) & 31) / 31.0;
                    v << "\n";
                    Vert q;
                    q.v = ++nv;
                    if (textured) {
                        vt << "vt " << s / 16.0 / tw << ' ' << 1.0 - t / 16.0 / th << "\n";
                        q.t = ++nt;
                    }
                    if (have_normal) {
                        double r[3], len = 0;
                        for (int k = 0; k < 3; ++k) {
                            r[k] = nrm[0] * cur.m[0][k] + nrm[1] * cur.m[1][k] + nrm[2] * cur.m[2][k];
                            len += r[k] * r[k];
                        }
                        len = len > 0 ? std::sqrt(len) : 1;
                        vn << "vn " << r[0] / len << ' ' << r[1] / len << ' ' << r[2] / len << "\n";
                        q.n = ++nn;
                    }
                    verts.push_back(q);
                };
                for (uint32_t i = 0; i < words;) {
                    const uint32_t cmds = word(i++);
                    for (int k = 0; k < 4; ++k) {
                        const uint8_t c = static_cast<uint8_t>(cmds >> (8 * k));
                        const int np = param_count(c);
                        if (i + static_cast<uint32_t>(np) > words) {
                            i = words;
                            break;
                        }
                        uint32_t p[32] = {};
                        for (int q = 0; q < np; ++q) p[q] = word(i++);
                        switch (c) {
                            case 0x00: break;
                            case 0x14: {
                                const uint32_t slot = p[0] & 31;
                                cur = slot < slots.size() ? slots[slot] : M43{};
                                break;
                            }
                            case 0x20:
                                color = static_cast<uint16_t>(p[0] & 0x7FFF);
                                have_color = true;
                                break;
                            case 0x21:
                                for (int q = 0; q < 3; ++q) nrm[q] = sext(p[0] >> (10 * q), 10) / 512.0;
                                have_normal = true;
                                break;
                            case 0x22: {
                                const double rs = static_cast<int16_t>(p[0]), rt = static_cast<int16_t>(p[0] >> 16);
                                s = rs * tm[0][0] + rt * tm[1][0] + tm[3][0];
                                t = rs * tm[0][1] + rt * tm[1][1] + tm[3][1];
                                break;
                            }
                            case 0x23:
                                pos[0] = static_cast<int16_t>(p[0]);
                                pos[1] = static_cast<int16_t>(p[0] >> 16);
                                pos[2] = static_cast<int16_t>(p[1]);
                                vertex();
                                break;
                            case 0x24:
                                for (int q = 0; q < 3; ++q) pos[q] = sext(p[0] >> (10 * q), 10) << 6;
                                vertex();
                                break;
                            case 0x25: pos[0] = static_cast<int16_t>(p[0]); pos[1] = static_cast<int16_t>(p[0] >> 16); vertex(); break;
                            case 0x26: pos[0] = static_cast<int16_t>(p[0]); pos[2] = static_cast<int16_t>(p[0] >> 16); vertex(); break;
                            case 0x27: pos[1] = static_cast<int16_t>(p[0]); pos[2] = static_cast<int16_t>(p[0] >> 16); vertex(); break;
                            case 0x28:
                                for (int q = 0; q < 3; ++q) pos[q] = static_cast<int16_t>(pos[q] + sext(p[0] >> (10 * q), 10));
                                vertex();
                                break;
                            case 0x40:
                                flush();
                                prim = static_cast<int>(p[0] & 3);
                                break;
                            case 0x41: flush(); break;
                            case 0x10: case 0x29: case 0x2A: case 0x2B: case 0x30: case 0x31: case 0x32: case 0x33:
                            case 0x34: break;
                            default: {
                                char buf[48];
                                std::snprintf(buf, sizeof buf, tr("command 0x%02X skipped", "Befehl 0x%02X übergangen"), c);
                                unknown.insert(buf);
                                break;
                            }
                        }
                    }
                }
                flush();
            }
        }
    }
    for (const std::string& u : unknown) notes.push_back(u);
    // The materials.
    std::ostringstream ml;
    ml.setf(std::ios::fixed);
    ml.precision(4);
    ml << tr("# The model's materials, exported from your own ROM (SM64DS-Recomp)\n",
             "# Materialien des Modells, aus dem eigenen ROM exportiert (SM64DS-Recomp)\n");
    for (size_t i = 0; i < m.materials.size(); ++i) {
        const BmdMaterial& mat = m.materials[i];
        auto c5 = [](uint32_t c, int s) { return ((c >> s) & 31) / 31.0; };
        const int alpha = static_cast<int>((mat.polyattr >> 16) & 31);
        ml << "\nnewmtl " << names[i] << "\n";
        ml << "Kd " << c5(mat.difamb, 0) << ' ' << c5(mat.difamb, 5) << ' ' << c5(mat.difamb, 10) << "\n";
        ml << "Ka " << c5(mat.difamb, 16) << ' ' << c5(mat.difamb, 21) << ' ' << c5(mat.difamb, 26) << "\n";
        ml << "Ks " << c5(mat.speemi, 0) << ' ' << c5(mat.speemi, 5) << ' ' << c5(mat.speemi, 10) << "\n";
        ml << "d " << (alpha == 0 ? 1.0 : alpha / 31.0) << "\nillum 2\n";
        if (i < texture_file.size() && !texture_file[i].empty()) {
            ml << "map_Kd " << texture_file[i] << "\n";
            ml << "map_d " << texture_file[i] << "\n";
        }
    }
    mtl_text = ml.str();
    std::ostringstream obj;
    obj << tr("# The model in its rest pose, exported from your own ROM (SM64DS-Recomp)\n",
              "# Modell in der Ruhepose, aus dem eigenen ROM exportiert (SM64DS-Recomp)\n");
    obj << tr("# DS units: 1.0 = 4096 (times 2^", "# Einheiten des DS: 1.0 = 4096 (mal 2^") << m.scale_shift
        << tr("); colours after v are the corner colours.\n", "); Farben hinter v sind die Eckfarben.\n");
    obj << "mtllib " << mtl << "\n" << v.str() << vt.str() << vn.str() << f.str();
    return obj.str();
}

Picture draw_screen(const std::vector<uint8_t>& tiles, const std::vector<uint8_t>& palette,
                    const std::vector<uint8_t>& screen, int bpp) {
    Picture p;
    const size_t entries = screen.size() / 2;
    // The usual sizes of a text screen; 32 x 32 blocks side by side, then below.
    int tw = 32, th = static_cast<int>((entries + 31) / 32);
    if (entries == 32 * 24) th = 24;
    else if (entries == 64 * 32) tw = 64, th = 32;
    else if (entries == 64 * 64) tw = 64, th = 64;
    p.width = tw * 8;
    p.height = th * 8;
    p.pixels.assign(static_cast<size_t>(p.width) * p.height, 0);
    const size_t colors = palette.size() / 2;
    auto color = [&](size_t i) -> uint16_t { return i < colors ? static_cast<uint16_t>(palette[2 * i] | (palette[2 * i + 1] << 8)) : 0; };
    for (int ty = 0; ty < th; ++ty)
        for (int tx = 0; tx < tw; ++tx) {
            const size_t e_index = tw == 64 ? static_cast<size_t>((tx / 32) + (ty / 32) * 2) * 1024 + (ty % 32) * 32 + tx % 32
                                            : static_cast<size_t>(ty) * 32 + tx;
            if (e_index >= entries) continue;
            const uint16_t e = static_cast<uint16_t>(screen[2 * e_index] | (screen[2 * e_index + 1] << 8));
            const size_t tile = e & 0x3FF;
            const bool hf = e & 0x400, vf = e & 0x800;
            const size_t pal = e >> 12;
            for (int y = 0; y < 8; ++y)
                for (int x = 0; x < 8; ++x) {
                    const int sx = hf ? 7 - x : x, sy = vf ? 7 - y : y;
                    size_t index = 0;
                    if (bpp == 8) {
                        const size_t o = tile * 64 + static_cast<size_t>(sy) * 8 + sx;
                        index = o < tiles.size() ? tiles[o] : 0;
                    } else {
                        const size_t o = tile * 32 + static_cast<size_t>(sy) * 4 + sx / 2;
                        index = o < tiles.size() ? (tiles[o] >> ((sx & 1) * 4)) & 15 : 0;
                    }
                    if (index == 0) continue;  // transparent
                    const size_t ci = bpp == 8 ? index : pal * 16 + index;
                    p.pixels[static_cast<size_t>(ty * 8 + y) * p.width + tx * 8 + x] = argb5(color(ci), 255);
                }
        }
    return p;
}

Picture draw_tiles(const std::vector<uint8_t>& tiles, const std::vector<uint8_t>& palette, int bpp) {
    const size_t bytes = bpp == 8 ? 64 : 32, count = tiles.size() / bytes;
    Picture p;
    const int rows = static_cast<int>((count + 15) / 16);
    p.width = 128;
    p.height = std::max(8, rows * 8);
    p.pixels.assign(static_cast<size_t>(p.width) * p.height, 0);
    for (size_t i = 0; i < count; ++i) {
        std::vector<uint8_t> one(tiles.begin() + static_cast<std::ptrdiff_t>(i * bytes),
                                 tiles.begin() + static_cast<std::ptrdiff_t>((i + 1) * bytes));
        const Picture t = draw_screen(one, palette, {0, 0}, bpp);
        const int ox = static_cast<int>(i % 16) * 8, oy = static_cast<int>(i / 16) * 8;
        for (int y = 0; y < 8; ++y)
            for (int x = 0; x < 8; ++x) p.pixels[static_cast<size_t>(oy + y) * p.width + ox + x] = t.pixels[static_cast<size_t>(y) * t.width + x];
    }
    return p;
}

Picture draw_palette(const std::vector<uint8_t>& palette) {
    const size_t n = palette.size() / 2;
    Picture p;
    p.width = 128;
    p.height = static_cast<int>(std::max<size_t>(1, (n + 15) / 16)) * 8;
    p.pixels.assign(static_cast<size_t>(p.width) * p.height, 0);
    for (size_t i = 0; i < n; ++i) {
        const uint32_t c = argb5(static_cast<uint16_t>(palette[2 * i] | (palette[2 * i + 1] << 8)), 255);
        const int ox = static_cast<int>(i % 16) * 8, oy = static_cast<int>(i / 16) * 8;
        for (int y = 0; y < 8; ++y)
            for (int x = 0; x < 8; ++x) p.pixels[static_cast<size_t>(oy + y) * p.width + ox + x] = c;
    }
    return p;
}

bool write_picture(const fs::path& file, const Picture& p) {
    if (p.width <= 0 || p.height <= 0) return false;
    const std::vector<uint8_t> png = ds::image::encode_png(p.pixels.data(), p.width, p.height);
    std::ofstream f(file, std::ios::binary);
    f.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    return static_cast<bool>(f);
}

namespace {

struct Overview {
    std::ostringstream text;
    void line(const std::string& s) { text << s << "\n"; }
};

std::string rel(const fs::path& p, const fs::path& base) {
    std::error_code ec;
    const fs::path r = fs::relative(p, base, ec);
    const std::u8string s = (ec ? p : r).generic_u8string();
    return std::string(s.begin(), s.end());
}

// A model: its textures with each palette a material (or, for textures no material names, the palette
// of the same name) uses, then the OBJ.
void export_model(const Bmd& m, const std::string& name, const fs::path& dir, ExportResult& r, Overview& o) {
    fs::create_directories(dir);
    struct Use {
        uint32_t tex, pal;
        bool color0;
        bool guessed;
    };
    std::vector<Use> uses;
    auto add = [&](uint32_t tex, uint32_t pal, bool color0, bool guessed) {
        for (const Use& u : uses)
            if (u.tex == tex && u.pal == pal && u.color0 == color0) return;
        uses.push_back({tex, pal, color0, guessed});
    };
    std::vector<int> mat_use(m.materials.size(), -1);
    for (size_t i = 0; i < m.materials.size(); ++i) {
        const BmdMaterial& mat = m.materials[i];
        if (mat.texture >= m.textures.size()) continue;
        const BmdTexture& t = m.textures[mat.texture];
        const bool color0 = ((mat.teximage | t.flags) >> 29) & 1;
        add(mat.texture, t.format() == 7 ? kNone : mat.palette, color0, false);
    }
    for (uint32_t ti = 0; ti < m.textures.size(); ++ti) {
        bool used = false;
        for (const Use& u : uses) used |= u.tex == ti;
        if (used) continue;
        const BmdTexture& t = m.textures[ti];
        uint32_t pal = kNone;
        bool guessed = false;
        if (t.format() != 7 && !m.palettes.empty()) {
            for (uint32_t pi = 0; pi < m.palettes.size() && pal == kNone; ++pi) {
                const std::string& pn = m.palettes[pi].name;
                if (pn == t.name || pn == t.name + "_pl" || pn == t.name + "_pal") pal = pi;
            }
            if (pal == kNone) {
                pal = 0;
                guessed = true;
            }
        }
        add(ti, pal, (t.flags >> 29) & 1, guessed);
    }
    // File names: the texture's name, with the palette's when it has several, then its identity.
    std::map<uint32_t, int> palettes_of;
    for (const Use& u : uses) ++palettes_of[u.tex];
    std::set<std::string> taken;
    std::vector<std::string> files(uses.size());
    for (size_t i = 0; i < uses.size(); ++i) {
        const Use& u = uses[i];
        Picture pic;
        uint64_t id = 0;
        std::string error;
        const BmdTexture& t = m.textures[u.tex];
        if (!decode_texture(m, u.tex, u.pal, u.color0, pic, id, error)) {
            o.line("  " + t.name + tr(": not exported (", ": nicht exportiert (") + error + ")");
            ++r.failed;
            continue;
        }
        std::string base = file_part(t.name, "textur" + std::to_string(u.tex));
        if (palettes_of[u.tex] > 1 && u.pal < m.palettes.size()) base += "@" + file_part(m.palettes[u.pal].name, "palette" + std::to_string(u.pal));
        std::string file = base + "__" + hex16(id) + ".png";
        for (int k = 2; taken.count(file); ++k) file = base + "_" + std::to_string(k) + "__" + hex16(id) + ".png";
        taken.insert(file);
        if (!write_picture(dir / file, pic)) {
            r.problems.push_back(tr("Could not write ", "Konnte ") + rel(dir / file, dir.parent_path()) + tr("", " nicht schreiben"));
            ++r.failed;
            continue;
        }
        files[i] = file;
        ++r.textures;
        static const char* const kFormatEn[8] = {"-", "A3I5", "4 colours", "16 colours", "256 colours", "4x4 blocks", "A5I3", "direct colour"};
        static const char* const kFormatDe[8] = {"-", "A3I5", "4 Farben", "16 Farben", "256 Farben", "4x4-Blöcke", "A5I3", "Direktfarbe"};
        o.line("  " + file + "  (" + std::to_string(pic.width) + " x " + std::to_string(pic.height) + ", " +
               tr(kFormatEn[t.format()], kFormatDe[t.format()]) +
               (u.guessed ? tr(", palette guessed: no material names it", ", Palette geraten: kein Material nennt sie") : "") + ")");
    }
    // The model, its materials with their pictures.
    std::vector<std::string> mat_files(m.materials.size());
    for (size_t i = 0; i < m.materials.size(); ++i) {
        const BmdMaterial& mat = m.materials[i];
        if (mat.texture >= m.textures.size()) continue;
        const BmdTexture& t = m.textures[mat.texture];
        const bool color0 = ((mat.teximage | t.flags) >> 29) & 1;
        const uint32_t pal = t.format() == 7 ? kNone : mat.palette;
        for (size_t k = 0; k < uses.size(); ++k)
            if (uses[k].tex == mat.texture && uses[k].pal == pal && uses[k].color0 == color0) mat_files[i] = files[k];
    }
    if (!m.groups.empty() && !m.bones.empty()) {
        std::string mtl;
        std::vector<std::string> notes;
        const std::string obj = model_obj(m, name + ".mtl", mat_files, mtl, notes);
        std::ofstream(dir / (name + ".obj"), std::ios::binary) << obj;
        std::ofstream(dir / (name + ".mtl"), std::ios::binary) << mtl;
        ++r.objs;
        for (const std::string& n : notes) o.line("  " + name + ".obj: " + n);
    }
}

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
    return s;
}

size_t common_prefix(const std::string& a, const std::string& b) {
    size_t n = 0;
    while (n < a.size() && n < b.size() && a[n] == b[n]) ++n;
    return n;
}

}  // namespace

std::vector<uint8_t> RomFile::bytes() const {
    if (!archive) return read_file(path);
    return std::vector<uint8_t>(archive->begin() + offset, archive->begin() + offset + size);
}

std::vector<RomFile> rom_files(const fs::path& files, std::vector<std::string>& archives) {
    std::vector<RomFile> all;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(files, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file()) continue;
        const fs::path p = it->path();
        if (lower(p.extension().string()) == ".narc") {
            auto arc = std::make_shared<const std::vector<uint8_t>>(unpack_file(read_file(p), false));
            std::vector<NarcFile> list;
            std::string error;
            if (parse_narc(*arc, list, error)) {
                bool named = false;
                for (const NarcFile& f : list) named |= f.named;
                for (const NarcFile& f : list) all.push_back({p / fs::path(f.path), arc, f.offset, f.size, !named});
                archives.push_back(rel(p, files) + ": " + std::to_string(list.size()) + tr(" files", " Dateien") + (named ? "" : tr(" without names", " ohne Namen")));
                continue;
            }
            archives.push_back(rel(p, files) + tr(": skipped (", ": übergangen (") + error + ")");
        }
        all.push_back({p, nullptr, 0, 0, false});
    }
    std::sort(all.begin(), all.end(), [](const RomFile& a, const RomFile& b) { return a.path < b.path; });
    return all;
}

ExportResult export_all(const fs::path& files, const fs::path& out, const Say& say) {
    ExportResult r;
    Overview o;
    std::error_code ec;
    fs::remove_all(out, ec);
    fs::create_directories(out);
    o.line(tr("Exported from your own ROM (SM64DS-Recomp). For you only; do not pass it on.",
              "Aus deinem eigenen ROM exportiert (SM64DS-Recomp). Nur für dich; nicht weitergeben."));
    o.line("");
    o.line(tr("3D: a folder per model with its textures and the model as OBJ (for Blender: File, Import,",
              "3D: je Modell ein Ordner mit seinen Texturen und dem Modell als OBJ (für Blender: Datei,"));
    o.line(tr("Wavefront (.obj)). The part after \"__\" in a texture's name is its identity: an edited",
              "Importieren, Wavefront (.obj)). Der Teil nach \"__\" im Namen einer Textur ist ihre Kennung:"));
    o.line(tr("copy with the same identity in its name replaces it in the game (folder",
              "Eine bearbeitete Kopie mit derselben Kennung im Namen ersetzt sie im Spiel (Ordner"));
    o.line(tr("data\\textures\\ersetzen; F5 in the game loads again). Files from archives (.narc) are in a",
              "data\\textures\\ersetzen; F5 im Spiel lädt neu). Dateien aus Archiven (.narc) liegen in einem"));
    o.line(tr("folder named like the archive.", "Ordner, der wie das Archiv heißt."));
    o.line(tr("2D: pictures from tiles, palette and screen file, otherwise tile sheets (16 tiles per row).",
              "2D: Bilder aus Kacheln, Palette und Bildschirm-Datei, sonst Kachelblätter (16 Kacheln je Zeile)."));
    o.line("");
    // The files, those in NARC archives too (as folders named after the archive).
    using Source = RomFile;
    auto load = [](const Source& s) { return s.bytes(); };
    std::vector<std::string> archives;
    const std::vector<Source> all = rom_files(files, archives);
    if (!archives.empty()) {
        o.line(tr("== Archives (NARC) ==", "== Archive (NARC) =="));
        for (const std::string& a : archives) o.line(a);
        o.line("");
    }

    // ---- 3D ----
    o.line(tr("== 3D models ==", "== 3D-Modelle =="));
    for (const Source& src : all) {
        const fs::path& p = src.path;
        if (lower(p.extension().string()) != ".bmd" && !src.unnamed) continue;
        Bmd m;
        std::string error;
        bool packed = false;
        const std::vector<uint8_t> bytes = unpack_file(load(src), false, &packed);
        const std::string where = rel(p, files);
        if (!parse_bmd(bytes, m, error)) {
            if (src.unnamed) continue;  // not a model
            o.line(where + tr(": skipped (", ": übergangen (") + error + ")");
            ++r.failed;
            continue;
        }
        if (src.unnamed && (m.bones.empty() || m.groups.empty())) continue;
        const fs::path dir = out / "3d" / rel(p.parent_path(), files) / p.stem();
        o.line(where + (packed ? tr(" (packed)", " (gepackt)") : "") + ": " + std::to_string(m.textures.size()) + tr(" textures, ", " Texturen, ") +
               std::to_string(m.materials.size()) + tr(" materials, ", " Materialien, ") + std::to_string(m.bones.size()) + tr(" bones", " Knochen"));
        export_model(m, p.stem().string(), dir, r, o);
        if (++r.models % 50 == 0) say("  " + std::to_string(r.models) + tr(" models ...", " Modelle ..."));
    }

    // ---- 2D ----
    o.line("");
    o.line(tr("== 2D graphics ==", "== 2D-Grafik =="));
    struct Part {
        fs::path path;
        std::string base;  // the name without _ncg.bin and so on, lower case
        char family;       // 'n' or 'i'
        std::vector<uint8_t> data;
        bool used = false;
    };
    std::map<fs::path, std::vector<Part>> tiles, pals, screens;  // per folder
    for (const Source& src : all) {
        const fs::path& p = src.path;
        const std::string n = lower(p.filename().string());
        if (n.size() < 9 || n.compare(n.size() - 4, 4, ".bin") != 0) continue;
        const std::string kind = n.substr(n.size() - 8, 4);  // "_ncg"
        if (kind.size() != 4 || kind[0] != '_' || (kind[1] != 'n' && kind[1] != 'i')) continue;
        const std::string what = kind.substr(2);
        if (what != "cg" && what != "cl" && what != "sc") continue;
        Part part{p, n.substr(0, n.size() - 8), kind[1], unpack_file(load(src), true)};
        (what == "cg" ? tiles : what == "cl" ? pals : screens)[p.parent_path()].push_back(std::move(part));
    }
    auto best = [](std::vector<Part>& list, const Part& for_part) -> Part* {
        Part* b = nullptr;
        size_t best_len = 0;
        for (Part& c : list) {
            if (c.family != for_part.family) continue;
            const size_t len = c.base == for_part.base ? 1000 : common_prefix(c.base, for_part.base);
            if (len > best_len) {
                best_len = len;
                b = &c;
            }
        }
        return best_len >= 3 ? b : nullptr;
    };
    auto out_dir = [&](const fs::path& folder) {
        const fs::path d = out / "2d" / rel(folder, files);
        fs::create_directories(d);
        return d;
    };
    auto bpp_hint = [](const std::string& name) { return name.find("8bit") != std::string::npos ? 8 : name.find("4bit") != std::string::npos ? 4 : 0; };
    std::set<fs::path> folders;
    for (auto& [f, l] : screens) folders.insert(f);
    for (auto& [f, l] : tiles) folders.insert(f);
    for (auto& [f, l] : pals) folders.insert(f);
    for (const fs::path& folder : folders) {
        auto& ts = tiles[folder];
        auto& ps = pals[folder];
        for (Part& s : screens[folder]) {
            Part* t = best(ts, s);
            Part* pl = best(ps, s);
            if (!t || !pl) {
                o.line(rel(s.path, files) + tr(": skipped (no fitting tiles or palette found)", ": übergangen (keine passenden Kacheln oder Palette gefunden)"));
                continue;
            }
            t->used = pl->used = s.used = true;
            int bpp = bpp_hint(s.base) ? bpp_hint(s.base) : bpp_hint(t->base);
            if (!bpp) {  // a palette number in an entry: 16 colors; else 256 if the tiles are large enough
                bool pal_bits = false;
                size_t most = 0;
                for (size_t i = 0; i + 1 < s.data.size(); i += 2) {
                    const uint16_t e = static_cast<uint16_t>(s.data[i] | (s.data[i + 1] << 8));
                    pal_bits |= (e >> 12) != 0;
                    most = std::max<size_t>(most, e & 0x3FF);
                }
                bpp = !pal_bits && pl->data.size() > 0x20 && (most + 1) * 64 <= t->data.size() ? 8 : 4;
            }
            const Picture pic = draw_screen(t->data, pl->data, s.data, bpp);
            const fs::path file = out_dir(folder) / (s.path.stem().string() + ".png");
            if (write_picture(file, pic)) {
                ++r.screens;
                o.line(rel(file, out) + "  (" + std::to_string(pic.width) + " x " + std::to_string(pic.height) + ", " + std::to_string(bpp) +
                       tr(" bit, tiles ", " Bit, Kacheln ") + t->path.filename().string() + ", Palette " + pl->path.filename().string() + ")");
            }
        }
        for (Part& t : ts) {
            if (t.used) continue;
            Part* pl = best(ps, t);
            if (!pl) {
                o.line(rel(t.path, files) + tr(": skipped (no palette found)", ": übergangen (keine Palette gefunden)"));
                continue;
            }
            pl->used = true;
            const int hint = bpp_hint(t.base);
            std::vector<int> depths;
            if (hint) depths = {hint};
            else if (pl->data.size() <= 0x20) depths = {4};
            else depths = {4, 8};  // unclear: both
            for (const int bpp : depths) {
                const Picture pic = draw_tiles(t.data, pl->data, bpp);
                const std::string suffix = depths.size() > 1 ? "_" + std::to_string(bpp) + "bit" : "";
                const fs::path file = out_dir(folder) / (t.path.stem().string() + suffix + ".png");
                if (write_picture(file, pic)) {
                    ++r.sheets;
                    o.line(rel(file, out) + tr("  (tile sheet, ", "  (Kachelblatt, ") + std::to_string(bpp) + tr(" bit, palette ", " Bit, Palette ") +
                           pl->path.filename().string() +
                           (bpp == 4 ? ", Palette 0" : "") + ")");
                }
            }
        }
        for (Part& pl : ps) {
            const fs::path file = out_dir(folder) / (pl.path.stem().string() + ".png");
            if (write_picture(file, draw_palette(pl.data))) ++r.palettes;
        }
    }
    o.line("");
    o.line(std::to_string(r.models) + tr(" models, ", " Modelle, ") + std::to_string(r.textures) + tr(" textures, ", " Texturen, ") +
           std::to_string(r.objs) + tr(" OBJ files, ", " OBJ-Dateien, ") + std::to_string(r.screens) + tr(" 2D pictures, ", " 2D-Bilder, ") +
           std::to_string(r.sheets) + tr(" tile sheets, ", " Kachelblätter, ") + std::to_string(r.palettes) + tr(" palettes; ", " Paletten; ") +
           std::to_string(r.failed) + tr(" not exported.", " nicht exportiert."));
    std::ofstream(out / "uebersicht.txt", std::ios::binary) << o.text.str();
    return r;
}

}  // namespace assets
