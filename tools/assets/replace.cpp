#include "replace.hpp"
#include "tool_lang.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <set>
#include <tuple>

#include "export.hpp"
#include "lz.hpp"
#include "png_codec.hpp"

namespace assets {

uint64_t list_identity(const uint8_t* data, size_t size) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < size; ++i) {
        h ^= data[i];
        h *= 0x100000001b3ull;
    }
    return h;
}

namespace {

int sext(uint32_t v, int bits) { return static_cast<int>(v << (32 - bits)) >> (32 - bits); }

// A corner of the original in its rest pose: where it is in the model, and the transform it follows.
struct Corner {
    Vec3 p;
    uint32_t k = kNone;
};

// What one of the model's display lists holds: without matrices the corners as the list gives them; with
// the matrices of its slots (and their transforms) where they are in the model.
struct ListScan {
    uint32_t group = 0, index = 0, material = 0;
    const BmdList* list = nullptr;
    int vertices = 0;
    Vec3 lo{1e300, 1e300, 1e300}, hi{-1e300, -1e300, -1e300};
    double volume = 0;
    bool normal = false, texcoord = false, color = false;
    uint32_t first_texcoord = 0, first_color = 0x7FFF;
    int restore_slot = -1;  // the matrix slot it takes before its first corner
};

ListScan scan(const Bmd& m, const BmdList& list, const std::vector<M43>* slot_m = nullptr,
              const std::vector<uint32_t>* slot_k = nullptr, double unit = 1, std::vector<Corner>* corners = nullptr) {
    ListScan r;
    // After the game stored the slots' matrices the last one is the current one.
    size_t cur = slot_m && !slot_m->empty() ? slot_m->size() - 1 : 0;
    r.list = &list;
    const uint8_t* d = m.at(list.data, list.size);
    if (!d) return r;
    const uint32_t words = list.size / 4;
    auto word = [&](uint32_t i) {
        return uint32_t{d[4 * i]} | (uint32_t{d[4 * i + 1]} << 8) | (uint32_t{d[4 * i + 2]} << 16) | (uint32_t{d[4 * i + 3]} << 24);
    };
    int32_t pos[3] = {0, 0, 0};
    int prim = -1;
    std::vector<Vec3> verts;
    auto tri = [&](const Vec3& a, const Vec3& b, const Vec3& c) {
        r.volume += (a.x * (b.y * c.z - b.z * c.y) - a.y * (b.x * c.z - b.z * c.x) + a.z * (b.x * c.y - b.y * c.x)) / 6;
    };
    auto flush = [&]() {
        const size_t c = verts.size();
        if (prim == 0)
            for (size_t i = 0; i + 2 < c; i += 3) tri(verts[i], verts[i + 1], verts[i + 2]);
        else if (prim == 1)
            for (size_t i = 0; i + 3 < c; i += 4) tri(verts[i], verts[i + 1], verts[i + 2]), tri(verts[i], verts[i + 2], verts[i + 3]);
        else if (prim == 2)
            for (size_t i = 2; i < c; ++i) {
                if (i % 2 == 0) tri(verts[i - 2], verts[i - 1], verts[i]);
                else tri(verts[i - 1], verts[i - 2], verts[i]);
            }
        else if (prim == 3)
            for (size_t i = 3; i < c; i += 2) tri(verts[i - 3], verts[i - 2], verts[i]), tri(verts[i - 3], verts[i], verts[i - 1]);
        verts.clear();
    };
    auto vertex = [&]() {
        Vec3 v{static_cast<double>(pos[0]), static_cast<double>(pos[1]), static_cast<double>(pos[2])};
        if (slot_m) {
            const M43 a = cur < slot_m->size() ? (*slot_m)[cur] : M43{};
            const double x = v.x * unit, y = v.y * unit, z = v.z * unit;
            v = {x * a.m[0][0] + y * a.m[1][0] + z * a.m[2][0] + a.m[3][0], x * a.m[0][1] + y * a.m[1][1] + z * a.m[2][1] + a.m[3][1],
                 x * a.m[0][2] + y * a.m[1][2] + z * a.m[2][2] + a.m[3][2]};
            if (corners) corners->push_back({v, slot_k && cur < slot_k->size() ? (*slot_k)[cur] : kNone});
        }
        r.lo.x = std::min(r.lo.x, v.x), r.lo.y = std::min(r.lo.y, v.y), r.lo.z = std::min(r.lo.z, v.z);
        r.hi.x = std::max(r.hi.x, v.x), r.hi.y = std::max(r.hi.y, v.y), r.hi.z = std::max(r.hi.z, v.z);
        ++r.vertices;
        verts.push_back(v);
    };
    for (uint32_t i = 0; i < words;) {
        const uint32_t cmds = word(i++);
        for (int k = 0; k < 4; ++k) {
            const uint8_t c = static_cast<uint8_t>(cmds >> (8 * k));
            const int np = gx_param_count(c);
            if (i + static_cast<uint32_t>(np) > words) {
                i = words;
                break;
            }
            uint32_t p[32] = {};
            for (int q = 0; q < np; ++q) p[q] = word(i++);
            switch (c) {
                case 0x14:
                    if (r.vertices == 0 && r.restore_slot < 0) r.restore_slot = static_cast<int>(p[0] & 31);
                    cur = p[0] & 31;
                    break;
                case 0x20:
                    if (!r.color) r.first_color = p[0] & 0x7FFF;
                    r.color = true;
                    break;
                case 0x21: r.normal = true; break;
                case 0x22:
                    if (!r.texcoord) r.first_texcoord = p[0];
                    r.texcoord = true;
                    break;
                case 0x23:
                    pos[0] = static_cast<int16_t>(p[0]), pos[1] = static_cast<int16_t>(p[0] >> 16), pos[2] = static_cast<int16_t>(p[1]);
                    vertex();
                    break;
                case 0x24:
                    for (int q = 0; q < 3; ++q) pos[q] = sext(p[0] >> (10 * q), 10) << 6;
                    vertex();
                    break;
                case 0x25: pos[0] = static_cast<int16_t>(p[0]), pos[1] = static_cast<int16_t>(p[0] >> 16); vertex(); break;
                case 0x26: pos[0] = static_cast<int16_t>(p[0]), pos[2] = static_cast<int16_t>(p[0] >> 16); vertex(); break;
                case 0x27: pos[1] = static_cast<int16_t>(p[0]), pos[2] = static_cast<int16_t>(p[0] >> 16); vertex(); break;
                case 0x28:
                    for (int q = 0; q < 3; ++q) pos[q] = static_cast<int16_t>(pos[q] + sext(p[0] >> (10 * q), 10));
                    vertex();
                    break;
                case 0x40:
                    flush();
                    prim = static_cast<int>(p[0] & 3);
                    break;
                case 0x41: flush(); break;
                default: break;
            }
        }
    }
    flush();
    return r;
}

// Commands packed four to a word, each followed by its parameters, as in the game's display lists.
struct Packer {
    struct Pending {
        uint8_t c;
        std::vector<uint32_t> p;
        bool marked;
    };
    std::vector<uint32_t> words;
    std::vector<uint32_t> marked;  // words that are a marked command's (first) parameter
    std::vector<Pending> pending;
    void cmd(uint8_t c, std::initializer_list<uint32_t> p = {}, bool mark = false) {
        pending.push_back({c, std::vector<uint32_t>(p), mark});
        if (pending.size() == 4) flush();
    }
    void flush() {
        if (pending.empty()) return;
        uint32_t w = 0;
        for (size_t k = 0; k < pending.size(); ++k) w |= uint32_t{pending[k].c} << (8 * k);
        words.push_back(w);
        for (const Pending& e : pending) {
            if (e.marked && !e.p.empty()) marked.push_back(static_cast<uint32_t>(words.size()));
            words.insert(words.end(), e.p.begin(), e.p.end());
        }
        pending.clear();
    }
};

uint32_t pack_normal(const Vec3& n) {
    auto c = [](double v) { return static_cast<uint32_t>(std::clamp(static_cast<int>(std::lround(v * 512)), -512, 511)) & 0x3FF; };
    return c(n.x) | (c(n.y) << 10) | (c(n.z) << 20);
}

uint32_t pack16(double a, double b) {
    auto c = [](double v) { return static_cast<uint32_t>(static_cast<uint16_t>(std::clamp(static_cast<long>(std::lround(v)), -32768L, 32767L))); };
    return c(a) | (c(b) << 16);
}

constexpr double kUnit3[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};

bool dark_material(std::string name) {
    for (char& ch : name) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return name.find("eye") != std::string::npos || name.find("auge") != std::string::npos;
}

}  // namespace

namespace {

// A transform of the rest pose turned round: from a place in the model back to the numbers a corner that
// follows it has (and the same for normals, whose matrix the game takes with rows of length one).
struct Inverse {
    bool ok = false;
    double r[3][3] = {}, n[3][3] = {};
    Vec3 t;
};

bool invert3(const double a[3][3], double out[3][3]) {
    const double det = a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
                       a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
    if (!(std::fabs(det) > 1e-12)) return false;
    out[0][0] = (a[1][1] * a[2][2] - a[1][2] * a[2][1]) / det;
    out[0][1] = (a[0][2] * a[2][1] - a[0][1] * a[2][2]) / det;
    out[0][2] = (a[0][1] * a[1][2] - a[0][2] * a[1][1]) / det;
    out[1][0] = (a[1][2] * a[2][0] - a[1][0] * a[2][2]) / det;
    out[1][1] = (a[0][0] * a[2][2] - a[0][2] * a[2][0]) / det;
    out[1][2] = (a[0][2] * a[1][0] - a[0][0] * a[1][2]) / det;
    out[2][0] = (a[1][0] * a[2][1] - a[1][1] * a[2][0]) / det;
    out[2][1] = (a[0][1] * a[2][0] - a[0][0] * a[2][1]) / det;
    out[2][2] = (a[0][0] * a[1][1] - a[0][1] * a[1][0]) / det;
    return true;
}

Inverse inverse_of(const M43& m) {
    Inverse r;
    double rows[3][3], unit_rows[3][3];
    for (int i = 0; i < 3; ++i) {
        double len = 0;
        for (int j = 0; j < 3; ++j) rows[i][j] = m.m[i][j], len += m.m[i][j] * m.m[i][j];
        len = std::sqrt(len);
        for (int j = 0; j < 3; ++j) unit_rows[i][j] = len > 0 ? m.m[i][j] / len : 0;
    }
    r.t = {m.m[3][0], m.m[3][1], m.m[3][2]};
    r.ok = invert3(rows, r.r) && invert3(unit_rows, r.n);
    return r;
}

Vec3 times(const Vec3& v, const double a[3][3]) {
    return {v.x * a[0][0] + v.y * a[1][0] + v.z * a[2][0], v.x * a[0][1] + v.y * a[1][1] + v.z * a[2][1],
            v.x * a[0][2] + v.y * a[1][2] + v.z * a[2][2]};
}

int log2_size(int n) {  // the DS's size field for a side of n texels (8 << field)
    int f = 0;
    while (f < 7 && (8 << f) < n) ++f;
    return f;
}

uint32_t color15(const double c[3]) {
    uint32_t r = 0;
    for (int k = 0; k < 3; ++k) r |= static_cast<uint32_t>(std::clamp(static_cast<int>(std::lround(c[k] * 31)), 0, 31)) << (5 * k);
    return r;
}

// One of the model's lists, as a place for the new shape's triangles.
struct Host {
    ListScan s;
    std::vector<uint32_t> slot_k;  // per matrix slot the transform it has (kNone: none)
    uint64_t id = 0;
    bool billboard = false;
    int score = 0;
    int first_slot(uint32_t k) const {
        for (size_t j = 0; j < slot_k.size(); ++j)
            if (slot_k[j] == k) return static_cast<int>(j);
        return -1;
    }
};

// How a part is drawn: kPicture + 4 * the picture's number for one with a picture.
enum Mode : int { kPlain = 0, kDark = 1, kColor = 2, kPicture = 3 };

struct Tri {
    const MeshPart* part = nullptr;
    size_t index = 0;    // the triangle in the part
    int mode = kPlain;   // with kPicture: + the picture's number * 4
    int slot[3] = {0, 0, 0};
    uint32_t k[3] = {kNone, kNone, kNone};
};

// Lower-case letters and digits of a name, in pieces at everything else ("Kino_Foot_R": kino, foot, r).
std::vector<std::string> name_pieces(const std::string& name) {
    std::vector<std::string> out(1);
    for (const char ch : name) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (std::isalnum(c)) out.back() += static_cast<char>(std::tolower(c));
        else if (!out.back().empty()) out.emplace_back();
    }
    if (out.back().empty()) out.pop_back();
    return out;
}

// The bone (of those that can be drawn) a joint is named after: the same name, or the end of a bone's name
// ("head" for "kinopio_head", "footr" for "kino_foot_r"), but only if exactly one bone ends so. kNone if none.
uint32_t bone_by_name(const Bmd& m, const std::string& joint, const std::set<uint32_t>& drawable) {
    std::string want;
    for (const std::string& p : name_pieces(joint)) want += p;
    if (want.size() < 3) return kNone;
    uint32_t same = kNone, ends = kNone;
    int ending = 0;
    for (const uint32_t k : drawable) {
        if (k >= m.bones.size()) continue;
        const std::vector<std::string> pieces = name_pieces(m.bones[k].name);
        std::string tail;
        for (size_t i = pieces.size(); i-- > 0;) {
            tail = pieces[i] + tail;
            if (tail != want) continue;
            if (i == 0) same = k;
            else ends = k, ++ending;
            break;
        }
    }
    if (same != kNone) return same;
    return ending == 1 ? ends : kNone;
}

std::string bone_name(const Bmd& m, uint32_t k) {
    if (k == kNone) return toollang::tr("no bone", "kein Knochen");
    if (k < m.bones.size()) return m.bones[k].name.empty() ? "#" + std::to_string(k) : m.bones[k].name;
    return toollang::tr("weighted matrix ", "gewichtete Matrix ") + std::to_string(k - m.bones.size());
}

}  // namespace

bool build_replacement(const Bmd& target, Mesh mesh, ModelReplacement& out, std::string& error, const std::vector<PackTexture>& images) {
    out = ModelReplacement{};
    const std::vector<M43> pose = rest_pose(target);
    const double unit = std::ldexp(1.0, target.scale_shift) / 4096.0;
    std::vector<Inverse> inv(pose.size());
    for (size_t k = 0; k < pose.size(); ++k) inv[k] = inverse_of(pose[k]);
    // A slot without a transform has the identity (as scan reads it).
    static const Inverse kIdentityInverse = [] {
        Inverse i;
        i.ok = true;
        for (int a = 0; a < 3; ++a) i.r[a][a] = i.n[a][a] = 1;
        return i;
    }();
    auto inverse = [&](uint32_t k) -> const Inverse& { return k < inv.size() ? inv[k] : kIdentityInverse; };

    // The lists the model draws (ModelComponents::Render: every bone, its materials that are not hidden),
    // with their corners in the rest pose.
    std::vector<Host> lists;
    std::vector<Corner> corners;
    double ovol = 0;
    std::map<std::pair<uint32_t, uint32_t>, bool> seen;
    std::map<uint64_t, int> same_id;
    for (const BmdBone& bone : target.bones)
        for (size_t j = 0; j < bone.materials.size() && j < bone.lists.size(); ++j) {
            const uint32_t mi = bone.materials[j], gi = bone.lists[j];
            if (gi >= target.groups.size()) continue;
            if (mi < target.materials.size() && (target.materials[mi].polyattr & 0x80000000u)) continue;
            for (uint32_t li = 0; li < target.groups[gi].size(); ++li) {
                if (seen[{gi, li}]) continue;
                seen[{gi, li}] = true;
                const BmdList& list = target.groups[gi][li];
                Host h;
                h.billboard = bone.flags & 1;
                std::vector<M43> slot_m;
                for (const uint8_t ti : list.transforms) {
                    const uint32_t k = ti == 0xFF ? kNone : target.transform(ti);
                    h.slot_k.push_back(k < pose.size() ? k : kNone);
                    const M43 at = k < pose.size() ? pose[k] : M43{};
                    slot_m.push_back(h.billboard ? facing(at) : at);
                }
                std::vector<Corner> mine;
                h.s = scan(target, list, &slot_m, &h.slot_k, unit, &mine);
                h.s.group = gi, h.s.index = li, h.s.material = mi;
                const uint8_t* d = target.at(list.data, list.size);
                h.id = d && list.size ? list_identity(d, list.size) : 0;
                if (h.id) ++same_id[h.id];
                if (!h.billboard) {
                    for (const Corner& c : mine)
                        if (inverse(c.k).ok) corners.push_back(c);
                    ovol += h.s.volume;
                }
                lists.push_back(std::move(h));
            }
        }
    if (corners.empty()) {
        error = toollang::tr("the original model draws nothing", "das Originalmodell zeichnet nichts");
        return false;
    }

    out.dropped_parts = drop_repeated_parts(mesh);
    out.variants = drop_variant_parts(mesh);
    if (mesh.parts.empty() || mesh.triangles() == 0) {
        error = toollang::tr("the new model has no triangles", "das neue Modell hat keine Dreiecke");
        return false;
    }
    smooth_normals(mesh);
    Vec3 nlo, nhi;
    mesh_bounds(mesh, nlo, nhi);
    const double next = std::max({nhi.x - nlo.x, nhi.y - nlo.y, nhi.z - nlo.z});
    if (next <= 0) {
        error = toollang::tr("the new model is as flat as a point", "das neue Modell ist flach wie ein Punkt");
        return false;
    }

    // Where it goes: as high as the original, on the same ground, the same middle across (or for a flat or
    // wide original as large as its largest side, in its middle).
    Vec3 olo{1e300, 1e300, 1e300}, ohi{-1e300, -1e300, -1e300};
    for (const Corner& c : corners) {
        olo.x = std::min(olo.x, c.p.x), olo.y = std::min(olo.y, c.p.y), olo.z = std::min(olo.z, c.p.z);
        ohi.x = std::max(ohi.x, c.p.x), ohi.y = std::max(ohi.y, c.p.y), ohi.z = std::max(ohi.z, c.p.z);
    }
    const double oh = ohi.y - olo.y, oext = std::max({ohi.x - olo.x, oh, ohi.z - olo.z}), nh = nhi.y - nlo.y;
    out.by_height = oh > 0 && nh > 0 && oh * 3 >= oext;
    const double s = out.by_height ? oh / nh : (oext > 0 ? oext : 4096 * unit) / next;
    out.scale = s;
    const Vec3 off{(olo.x + ohi.x) / 2 - (nlo.x + nhi.x) / 2 * s,
                   out.by_height ? olo.y - nlo.y * s : (olo.y + ohi.y) / 2 - (nlo.y + nhi.y) / 2 * s,
                   (olo.z + ohi.z) / 2 - (nlo.z + nhi.z) / 2 * s};
    auto place = [&](const Vec3& p) { return Vec3{p.x * s + off.x, p.y * s + off.y, p.z * s + off.z}; };
    out.flipped = ovol != 0 && mesh_volume(mesh) != 0 && ((ovol < 0) != (mesh_volume(mesh) < 0));

    // Each corner of the new shape follows the bone of the original's nearest corner.
    std::sort(corners.begin(), corners.end(), [](const Corner& a, const Corner& b) {
        return std::tie(a.k, a.p.x, a.p.y, a.p.z) < std::tie(b.k, b.p.x, b.p.y, b.p.z);
    });
    corners.erase(std::unique(corners.begin(), corners.end(), [](const Corner& a, const Corner& b) {
                      return a.k == b.k && a.p.x == b.p.x && a.p.y == b.p.y && a.p.z == b.p.z;
                  }), corners.end());
    std::vector<uint32_t> kpos(mesh.positions.size(), kNone);
    std::vector<char> used(mesh.positions.size(), 0);
    for (const MeshPart& p : mesh.parts)
        for (const auto& t : p.pos)
            for (const int i : t) used[static_cast<size_t>(i)] = 1;
    for (size_t i = 0; i < mesh.positions.size(); ++i) {
        if (!used[i]) continue;
        const Vec3 p = place(mesh.positions[i]);
        double best = 1e300;
        for (const Corner& c : corners) {
            const double dx = c.p.x - p.x, dy = c.p.y - p.y, dz = c.p.z - p.z, d = dx * dx + dy * dy + dz * dz;
            if (d < best) best = d, kpos[i] = c.k;
        }
    }
    // A skinned shape: each joint's corners together, with the bone most of them are nearest to.
    if (!mesh.joints.empty() && mesh.joint.size() == mesh.positions.size()) {
        std::vector<std::map<uint32_t, int>> votes(mesh.joints.size());
        for (size_t i = 0; i < mesh.positions.size(); ++i)
            if (used[i] && mesh.joint[i] >= 0 && static_cast<size_t>(mesh.joint[i]) < votes.size()) ++votes[static_cast<size_t>(mesh.joint[i])][kpos[i]];
        std::set<uint32_t> drawable;
        for (const Corner& c : corners) drawable.insert(c.k);
        std::vector<uint32_t> joint_k(mesh.joints.size(), kNone);
        for (size_t j = 0; j < votes.size(); ++j) {
            int most = 0;
            for (const auto& [k, n] : votes[j])
                if (n > most) most = n, joint_k[j] = k;
            if (!most) continue;
            const uint32_t named = bone_by_name(target, mesh.joints[j], drawable);
            if (named != kNone) joint_k[j] = named;
            out.bones.push_back(mesh.joints[j] + " -> " + bone_name(target, joint_k[j]) +
                                (named != kNone ? toollang::tr(" (by name)", " (nach Name)") : ""));
        }
        for (size_t i = 0; i < mesh.positions.size(); ++i)
            if (used[i] && mesh.joint[i] >= 0 && static_cast<size_t>(mesh.joint[i]) < joint_k.size() && joint_k[static_cast<size_t>(mesh.joint[i])] != kNone)
                kpos[i] = joint_k[static_cast<size_t>(mesh.joint[i])];
    } else {
        std::map<uint32_t, int> count;
        for (size_t i = 0; i < kpos.size(); ++i)
            if (used[i]) ++count[kpos[i]];
        if (count.size() > 1)
            for (const auto& [k, n] : count)
                out.bones.push_back(std::to_string(n) + toollang::tr(" corners -> ", " Ecken -> ") + bone_name(target, k));
    }

    // The lists that can take triangles, best first: opaque, lit, with texture coordinates of the usual
    // kind, many corners; not a billboard's, not one whose bytes another list has too.
    std::vector<size_t> ranked;
    for (size_t h = 0; h < lists.size(); ++h) {
        Host& l = lists[h];
        if (l.billboard || l.id == 0 || l.s.vertices == 0) continue;
        const BmdMaterial* mat = l.s.material < target.materials.size() ? &target.materials[l.s.material] : nullptr;
        l.score = (same_id[l.id] > 1 ? -100 : 0) + (mat && ((mat->polyattr >> 16) & 31) == 31 ? 16 : 0) +
                  (mat && (mat->polyattr & 15) ? 4 : 0) + (!mat || (mat->teximage >> 30) <= 1 ? 2 : 0);
        ranked.push_back(h);
    }
    std::stable_sort(ranked.begin(), ranked.end(), [&](size_t a, size_t b) {
        return lists[a].score != lists[b].score ? lists[a].score > lists[b].score : lists[a].s.vertices > lists[b].s.vertices;
    });
    if (ranked.empty()) {
        error = toollang::tr("the original model has no list to draw into", "das Originalmodell hat keine Liste, in die gezeichnet werden kann");
        return false;
    }

    // How each part is drawn, and each triangle's list.
    std::vector<std::vector<Tri>> per_host(lists.size());
    std::set<int> pictures;
    for (const MeshPart& part : mesh.parts) {
        int mode = kPlain;
        if (part.image >= 0 && static_cast<size_t>(part.image) < images.size() && !images[static_cast<size_t>(part.image)].png.empty()) {
            mode = kPicture + 4 * part.image;
            pictures.insert(part.image);
            ++out.textured_parts;
        } else if (dark_material(part.material) || dark_material(part.name)) {
            mode = kDark;
            ++out.dark_parts;
        } else if (part.has_color && part.image < 0) {
            mode = kColor;
            ++out.color_parts;
        }
        for (size_t t = 0; t < part.pos.size(); ++t) {
            Tri tri;
            tri.part = &part, tri.index = t, tri.mode = mode;
            for (int q = 0; q < 3; ++q) tri.k[q] = kpos[static_cast<size_t>(part.pos[t][q])];
            size_t pick = ranked.front();
            int covered = -1;
            for (const size_t h : ranked) {
                int n = 0;
                for (int q = 0; q < 3; ++q) n += lists[h].first_slot(tri.k[q]) >= 0;
                if (n > covered) covered = n, pick = h;
                if (n == 3) break;
            }
            const Host& host = lists[pick];
            // Corners whose bone the list lacks follow another corner's.
            uint32_t fallback = kNone;
            for (int q = 0; q < 3; ++q)
                if (host.first_slot(tri.k[q]) >= 0) {
                    fallback = tri.k[q];
                    break;
                }
            if (fallback == kNone)
                for (const uint32_t k : host.slot_k)
                    if (inverse(k).ok) {
                        fallback = k;
                        break;
                    }
            for (int q = 0; q < 3; ++q) {
                if (host.first_slot(tri.k[q]) < 0) tri.k[q] = fallback;
                tri.slot[q] = std::max(0, host.first_slot(tri.k[q]));
            }
            per_host[pick].push_back(tri);
        }
    }
    out.textures.assign(pictures.begin(), pictures.end());

    bool clipped = false;
    std::vector<ListReplacement> drawn;
    for (const size_t h : ranked) {
        std::vector<Tri>& tris = per_host[h];
        if (tris.empty()) continue;
        const Host& host = lists[h];
        std::stable_sort(tris.begin(), tris.end(), [](const Tri& a, const Tri& b) {
            return a.mode != b.mode ? a.mode < b.mode : a.slot[0] < b.slot[0];
        });
        const BmdMaterial* mat = host.s.material < target.materials.size() ? &target.materials[host.s.material] : nullptr;
        const bool lit = !mat || (mat->polyattr & 15);
        const uint32_t ambient = mat ? mat->difamb & 0x7FFF0000u : (8u | 8u << 5 | 8u << 10) << 16;
        // The material's own texture coordinates, for parts drawn with its texture.
        const uint32_t texmode = mat ? mat->teximage >> 30 : 0;
        int tw = 0, th = 0;
        if (mat && mat->texture < target.textures.size()) tw = target.textures[mat->texture].width, th = target.textures[mat->texture].height;
        const bool per_vertex_uv = host.s.texcoord && texmode <= 1 && tw > 0 && th > 0;
        double tm[4][2] = {{1, 0}, {0, 1}, {0, 0}, {0, 0}};
        if (mat) texture_matrix(*mat, tw, th, tm);
        const double det = tm[0][0] * tm[1][1] - tm[0][1] * tm[1][0];

        Packer pk;
        ListReplacement r;
        r.id = host.id;
        r.size = host.s.list->size;
        int cur_slot = -1, mode = -1, pw = 0, ph = 0;
        bool normals = false;
        for (const Tri& tri : tris) {
            if (tri.mode != mode) {
                if (mode >= 0) pk.cmd(0x41);
                mode = tri.mode;
                const MeshPart& part = *tri.part;
                if (mode == kPlain) {
                    normals = host.s.normal;
                    if (host.s.color && !host.s.normal) pk.cmd(0x20, {host.s.first_color});
                    if (host.s.texcoord && !per_vertex_uv) pk.cmd(0x22, {host.s.first_texcoord});
                } else if (mode == kDark) {
                    // Little light, the texture's colours multiplied by almost black.
                    normals = true;
                    r.material = true;
                    pk.cmd(0x30, {(3u | (3u << 5) | (3u << 10)) | 0x8000u | ((2u | (2u << 5) | (2u << 10)) << 16)});
                    pk.cmd(0x31, {0});
                    pk.cmd(0x20, {3u | (3u << 5) | (3u << 10)});
                } else if (mode == kColor) {
                    normals = lit;
                    r.material = true;
                    pk.cmd(0x2A, {0});
                    if (lit) pk.cmd(0x30, {color15(part.color) | 0x8000u | ambient});
                    else pk.cmd(0x20, {color15(part.color)});
                } else {
                    // The picture: direct colors, repeated, coordinates as given.
                    const int img = (mode - kPicture) / 4;
                    const PackTexture& pt = images[static_cast<size_t>(img)];
                    const int fw = log2_size(pt.width), fh = log2_size(pt.height);
                    pw = 8 << fw, ph = 8 << fh;
                    normals = lit;
                    r.material = true;
                    pk.cmd(0x2A, {(1u << 16) | (1u << 17) | (static_cast<uint32_t>(fw) << 20) | (static_cast<uint32_t>(fh) << 23) | (7u << 26)});
                    pk.cmd(0x2B, {kPackTextureMark | (static_cast<uint32_t>(img) << 13)}, true);
                    if (lit) pk.cmd(0x30, {0x7FFFu | 0x8000u | ambient});
                    else pk.cmd(0x20, {0x7FFF});
                }
                pk.cmd(0x40, {0});
            }
            const MeshPart& part = *tri.part;
            static constexpr int kKeep[3] = {0, 1, 2}, kFlip[3] = {0, 2, 1};
            const int* idx = out.flipped ? kFlip : kKeep;
            // A picture's coordinates moved by whole repeats near zero (the DS's numbers are 16 bits).
            double du = 0, dv = 0;
            if (mode >= kPicture && !mesh.uvs.empty()) {
                double mu = 1e300, mv = 1e300;
                for (int q = 0; q < 3; ++q) {
                    const int ui = part.uv[tri.index][q];
                    if (ui < 0) continue;
                    mu = std::min(mu, mesh.uvs[static_cast<size_t>(ui)][0]);
                    mv = std::min(mv, 1 - mesh.uvs[static_cast<size_t>(ui)][1]);
                }
                if (mu < 1e300) du = std::floor(mu), dv = std::floor(mv);
            }
            for (int q = 0; q < 3; ++q) {
                const size_t c = static_cast<size_t>(idx[q]);
                if (tri.slot[c] != cur_slot) {
                    cur_slot = tri.slot[c];
                    pk.cmd(0x14, {static_cast<uint32_t>(cur_slot)});
                }
                const int ui = part.uv[tri.index][c];
                const double u = ui >= 0 ? mesh.uvs[static_cast<size_t>(ui)][0] : 0, v = ui >= 0 ? mesh.uvs[static_cast<size_t>(ui)][1] : 0;
                if (mode >= kPicture) {
                    pk.cmd(0x22, {pack16((u - du) * pw * 16, ((1 - v) - dv) * ph * 16)});
                } else if (mode == kPlain && per_vertex_uv) {
                    double ss = u * tw * 16, tt = (1 - v) * th * 16;
                    if (texmode == 1 && det != 0) {
                        const double a = ss - tm[3][0], b = tt - tm[3][1];
                        ss = (a * tm[1][1] - b * tm[1][0]) / det;
                        tt = (b * tm[0][0] - a * tm[0][1]) / det;
                    }
                    pk.cmd(0x22, {pack16(ss, tt)});
                }
                const uint32_t k = tri.k[c];
                const Inverse& iv = inverse(k);
                if (normals) {
                    const int ni = part.nrm[tri.index][c];
                    Vec3 n = times(ni >= 0 ? mesh.normals[static_cast<size_t>(ni)] : Vec3{0, 1, 0}, iv.ok ? iv.n : kUnit3);
                    const double len = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
                    if (len > 0) n = {n.x / len, n.y / len, n.z / len};
                    pk.cmd(0x21, {pack_normal(n)});
                }
                const Vec3 p = place(mesh.positions[static_cast<size_t>(part.pos[tri.index][c])]);
                Vec3 l = iv.ok ? times(Vec3{p.x - iv.t.x, p.y - iv.t.y, p.z - iv.t.z}, iv.r) : p;
                l = {l.x / unit, l.y / unit, l.z / unit};
                if (std::max({std::fabs(l.x), std::fabs(l.y), std::fabs(l.z)}) > 32767) clipped = true;
                pk.cmd(0x23, {pack16(l.x, l.y), pack16(l.z, 0) & 0xFFFF});
            }
            ++out.triangles;
        }
        pk.cmd(0x41);
        pk.flush();
        r.words = std::move(pk.words);
        r.texture_words = std::move(pk.marked);
        drawn.push_back(std::move(r));
    }
    out.hosts = static_cast<int>(drawn.size());
    if (clipped)
        out.notes.push_back(toollang::tr("parts reach past the DS's numbers around their bone and are cut off there",
                                         "Teile reichen über die Zahlen des DS um ihren Knochen hinaus und sind dort abgeschnitten"));
    if (out.triangles > kManyTriangles)
        out.notes.push_back(toollang::tr("many triangles: each one costs time in every picture, and several such figures at once can reach the "
                                         "limit of what is drawn; a few thousand are enough (in Blender: the Decimate modifier)",
                                         "viele Dreiecke: jedes kostet in jedem Bild Zeit, und mehrere solche Figuren auf einmal können an die "
                                         "Grenze des Gezeichneten kommen; ein paar tausend reichen (in Blender: der Modifikator Decimate)"));
    if (out.hosts > 1)
        out.notes.push_back(toollang::tr("drawn in ", "gezeichnet in ") + std::to_string(out.hosts) +
                            toollang::tr(" lists of the original (for their bones)", " Listen des Originals (wegen ihrer Knochen)"));

    // The model's other lists nothing.
    std::set<uint64_t> ids;
    for (ListReplacement& r : drawn) {
        ids.insert(r.id);
        out.lists.push_back(std::move(r));
    }
    for (const Host& l : lists) {
        if (l.id == 0 || ids.count(l.id)) continue;
        ids.insert(l.id);
        ListReplacement r;
        r.id = l.id;
        r.size = l.s.list->size;
        out.lists.push_back(std::move(r));
        ++out.hidden_lists;
    }
    return true;
}

std::vector<uint8_t> encode_model_pack(const std::vector<ListReplacement>& lists, const std::vector<PackTexture>& textures) {
    std::vector<uint8_t> b = {'S', 'M', 'D', 'L'};
    auto u32 = [&](uint32_t v) {
        for (int k = 0; k < 4; ++k) b.push_back(static_cast<uint8_t>(v >> (8 * k)));
    };
    u32(2);
    u32(static_cast<uint32_t>(textures.size()));
    u32(static_cast<uint32_t>(lists.size()));
    for (const PackTexture& t : textures) {
        u32(static_cast<uint32_t>(t.width));
        u32(static_cast<uint32_t>(t.height));
        u32(static_cast<uint32_t>(t.png.size()));
        b.insert(b.end(), t.png.begin(), t.png.end());
        while (b.size() % 4) b.push_back(0);
    }
    for (const ListReplacement& l : lists) {
        u32(static_cast<uint32_t>(l.id));
        u32(static_cast<uint32_t>(l.id >> 32));
        u32(l.size);
        u32(l.material ? 1 : 0);
        u32(static_cast<uint32_t>(l.words.size()));
        for (const uint32_t w : l.words) u32(w);
        u32(static_cast<uint32_t>(l.texture_words.size()));
        for (const uint32_t w : l.texture_words) u32(w);
    }
    return b;
}

namespace {

namespace fs = std::filesystem;

std::string lower_text(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string shown(const fs::path& p, const fs::path& base) {
    const fs::path r = p.lexically_relative(base);
    const std::u8string u = (r.empty() ? p : r).generic_u8string();
    return std::string(u.begin(), u.end());
}

std::string number(double v) {
    char b[32];
    std::snprintf(b, sizeof b, v >= 100 ? "%.0f" : v >= 10 ? "%.1f" : "%.3g", v);
    return b;
}

bool is_mesh_file(const fs::path& p) {
    const std::string e = lower_text(p.extension().string());
    return e == ".dae" || e == ".obj";
}

}  // namespace

ModelPackResult build_model_packs(const fs::path& files, const fs::path& models, const fs::path& out) {
    ModelPackResult res;
    std::error_code ec;
    // Which source for which model: files named like the model, or the first model file in a folder named so.
    std::vector<std::pair<std::string, fs::path>> sources;
    if (fs::is_directory(models, ec)) {
        std::vector<fs::path> entries;
        for (const auto& e : fs::directory_iterator(models, ec)) entries.push_back(e.path());
        std::sort(entries.begin(), entries.end());
        for (const fs::path& p : entries) {
            if (fs::is_regular_file(p, ec) && is_mesh_file(p)) {
                sources.push_back({lower_text(p.stem().string()), p});
            } else if (fs::is_directory(p, ec) && p != out) {
                std::vector<fs::path> inside;
                for (const auto& e : fs::directory_iterator(p, ec))
                    if (e.is_regular_file(ec) && is_mesh_file(e.path())) inside.push_back(e.path());
                std::sort(inside.begin(), inside.end());
                if (!inside.empty()) sources.push_back({lower_text(p.filename().string()), inside.front()});
            }
        }
    }
    fs::create_directories(out, ec);
    for (const auto& e : fs::directory_iterator(out, ec))
        if (e.is_regular_file(ec) && lower_text(e.path().extension().string()) == ".smdl") fs::remove(e.path(), ec);
    res.sources = static_cast<int>(sources.size());
    if (sources.empty()) return res;

    std::vector<std::string> archives;
    const std::vector<RomFile> all = rom_files(files, archives);
    for (const auto& [name, src] : sources) {
        const std::string label = shown(src, models);
        Mesh mesh;
        std::string error;
        if (!load_mesh(src, mesh, error)) {
            res.lines.push_back(label + ": " + error);
            ++res.failed;
            continue;
        }
        // The pictures the shape's materials name, beside it.
        std::vector<PackTexture> images(mesh.images.size());
        std::vector<std::string> image_label(mesh.images.size());
        for (size_t i = 0; i < mesh.images.size(); ++i) {
            const fs::path file = find_image(src, mesh.images[i]);
            image_label[i] = file.empty() ? mesh.images[i] : shown(file, models);
            if (file.empty()) {
                res.lines.push_back(label + toollang::tr(": picture ", ": Bild ") + mesh.images[i] +
                                    toollang::tr(" not found (put it beside the model file); its parts keep the original's texture",
                                                 " nicht gefunden (neben die Modelldatei legen); seine Teile behalten die Textur des Originals"));
                continue;
            }
            std::ifstream in(file, std::ios::binary);
            std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
            ds::image::Image pic;
            std::string why;
            if (!ds::image::decode_png(bytes.data(), bytes.size(), pic, why)) {
                res.lines.push_back(label + ": " + image_label[i] + toollang::tr(" is not a PNG picture this reads (", " ist kein PNG-Bild, das sich lesen lässt (") + why +
                                    toollang::tr("); its parts keep the original's texture", "); seine Teile behalten die Textur des Originals"));
                continue;
            }
            images[i].width = 8 << log2_size(pic.width);
            images[i].height = 8 << log2_size(pic.height);
            images[i].png = std::move(bytes);
        }
        std::vector<bool> image_used(images.size(), false);
        std::vector<const RomFile*> targets;
        for (const RomFile& f : all)
            if (lower_text(f.path.extension().string()) == ".bmd" && lower_text(f.path.stem().string()) == name) targets.push_back(&f);
        if (targets.empty()) {
            res.lines.push_back(label + toollang::tr(": no model ", ": kein Modell ") + name +
                                toollang::tr(".bmd in the ROM (the names are in the export under textures\\export\\3d)",
                                   ".bmd im ROM (die Namen stehen im Export unter textures\\export\\3d)"));
            ++res.failed;
            continue;
        }
        std::vector<ListReplacement> lists;
        for (const RomFile* t : targets) {
            Bmd bmd;
            const std::string where = shown(t->path, files);
            if (!parse_bmd(unpack_file(t->bytes(), false), bmd, error)) {
                res.lines.push_back(label + " -> " + where + toollang::tr(": the original cannot be read (", ": das Original lässt sich nicht lesen (") + error + ")");
                continue;
            }
            ModelReplacement r;
            if (!build_replacement(bmd, mesh, r, error, images)) {
                res.lines.push_back(label + " -> " + where + ": " + error);
                continue;
            }
            std::string line = label + " -> " + where + ": " + std::to_string(r.triangles) + toollang::tr(" triangles, scale ", " Dreiecke, Maßstab ") + number(r.scale);
            if (r.by_height) line += toollang::tr(" (to the original's height)", " (auf die Höhe des Originals)");
            auto count = [](int n, const char* one, const char* many) { return std::to_string(n) + " " + (n == 1 ? one : many); };
            if (r.dropped_parts) line += ", " + count(r.dropped_parts, toollang::tr("double part", "doppelter Teil"), toollang::tr("double parts", "doppelte Teile")) + toollang::tr(" left out", " weggelassen");
            if (r.textured_parts) {
                line += ", " + count(r.textured_parts, toollang::tr("part", "Teil"), toollang::tr("parts", "Teile")) + toollang::tr(" with own picture (", " mit eigenem Bild (");
                for (size_t q = 0; q < r.textures.size(); ++q) {
                    line += (q ? ", " : "") + image_label[static_cast<size_t>(r.textures[q])];
                    image_used[static_cast<size_t>(r.textures[q])] = true;
                }
                line += ")";
            }
            if (r.color_parts) line += ", " + count(r.color_parts, toollang::tr("part", "Teil"), toollang::tr("parts", "Teile")) + toollang::tr(" in its color", " in seiner Farbe");
            if (r.dark_parts) line += ", " + count(r.dark_parts, toollang::tr("part", "Teil"), toollang::tr("parts", "Teile")) + toollang::tr(" dark (eyes)", " dunkel (Augen)");
            if (r.flipped) line += toollang::tr(", front faces turned round", ", Vorderseiten umgedreht");
            if (r.hidden_lists)
                line += ", " + count(r.hidden_lists, toollang::tr("further part", "weiterer Teil"), toollang::tr("further parts", "weitere Teile")) +
                        toollang::tr(" of the original hidden", " des Originals ausgeblendet");
            res.lines.push_back(line);
            if (!r.variants.empty()) {
                std::string v = toollang::tr("    left out as poses of other parts: ", "    als Posen anderer Teile weggelassen: ");
                for (size_t q = 0; q < r.variants.size() && q < 6; ++q) v += (q ? ", " : "") + r.variants[q];
                if (r.variants.size() > 6)
                    v += toollang::tr(" and ", " und ") + std::to_string(r.variants.size() - 6) + toollang::tr(" more", " weitere");
                res.lines.push_back(v);
            }
            if (!r.bones.empty()) {
                std::string b = toollang::tr("    bones: ", "    Knochen: ");
                for (size_t q = 0; q < r.bones.size(); ++q) b += (q ? ", " : "") + r.bones[q];
                res.lines.push_back(b);
            }
            for (const std::string& n : r.notes) res.lines.push_back("    " + n);
            if (r.triangles > 8000) res.lines.push_back(toollang::tr("    very many triangles: on weak devices the game may get slower",
                                                       "    sehr viele Dreiecke: auf schwachen Geräten kann das Spiel langsamer werden"));
            for (ListReplacement& l : r.lists) {
                const bool known = std::any_of(lists.begin(), lists.end(), [&](const ListReplacement& k) { return k.id == l.id && k.size == l.size; });
                if (!known) lists.push_back(std::move(l));
            }
        }
        if (lists.empty()) {
            ++res.failed;
            continue;
        }
        for (size_t i = 0; i < images.size(); ++i)
            if (!image_used[i]) images[i] = PackTexture{};
        const std::vector<uint8_t> bytes = encode_model_pack(lists, images);
        std::ofstream f(out / (name + ".smdl"), std::ios::binary);
        f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        if (!f) {
            res.lines.push_back(label + toollang::tr(": could not write ", ": konnte ") + shown(out / (name + ".smdl"), models) + toollang::tr("", " nicht schreiben"));
            ++res.failed;
            continue;
        }
        ++res.built;
    }
    return res;
}

}  // namespace assets
