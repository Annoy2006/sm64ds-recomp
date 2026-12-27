#include "replace.hpp"
#include "tool_lang.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>

#include "export.hpp"
#include "lz.hpp"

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

// What one of the model's display lists holds, read without matrices (the corners as the list gives them).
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

ListScan scan(const Bmd& m, const BmdList& list) {
    ListScan r;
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
        const Vec3 v{static_cast<double>(pos[0]), static_cast<double>(pos[1]), static_cast<double>(pos[2])};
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
    std::vector<uint32_t> words;
    std::vector<std::pair<uint8_t, std::vector<uint32_t>>> pending;
    void cmd(uint8_t c, std::initializer_list<uint32_t> p = {}) {
        pending.push_back({c, std::vector<uint32_t>(p)});
        if (pending.size() == 4) flush();
    }
    void flush() {
        if (pending.empty()) return;
        uint32_t w = 0;
        for (size_t k = 0; k < pending.size(); ++k) w |= uint32_t{pending[k].first} << (8 * k);
        words.push_back(w);
        for (const auto& [c, p] : pending) words.insert(words.end(), p.begin(), p.end());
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

bool dark_material(std::string name) {
    for (char& ch : name) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return name.find("eye") != std::string::npos || name.find("auge") != std::string::npos;
}

}  // namespace

bool build_replacement(const Bmd& target, Mesh mesh, ModelReplacement& out, std::string& error) {
    out = ModelReplacement{};
    // The lists the model draws (ModelComponents::Render: every bone, its materials that are not hidden).
    std::vector<ListScan> lists;
    std::map<std::pair<uint32_t, uint32_t>, bool> seen;
    for (const BmdBone& bone : target.bones)
        for (size_t j = 0; j < bone.materials.size() && j < bone.lists.size(); ++j) {
            const uint32_t mi = bone.materials[j], gi = bone.lists[j];
            if (gi >= target.groups.size()) continue;
            if (mi < target.materials.size() && (target.materials[mi].polyattr & 0x80000000u)) continue;
            for (uint32_t li = 0; li < target.groups[gi].size(); ++li) {
                if (seen[{gi, li}]) continue;
                seen[{gi, li}] = true;
                ListScan s = scan(target, target.groups[gi][li]);
                s.group = gi, s.index = li, s.material = mi;
                lists.push_back(s);
            }
        }
    const auto main_it = std::max_element(lists.begin(), lists.end(), [](const ListScan& a, const ListScan& b) { return a.vertices < b.vertices; });
    if (main_it == lists.end() || main_it->vertices == 0) {
        error = toollang::tr("the original model draws nothing", "das Originalmodell zeichnet nichts");
        return false;
    }
    const ListScan main = *main_it;
    // The box of the main list's group (one bone and material, maybe in several lists) and its turning sense.
    Vec3 olo{1e300, 1e300, 1e300}, ohi{-1e300, -1e300, -1e300};
    double ovol = 0;
    for (const ListScan& s : lists)
        if (s.group == main.group && s.vertices) {
            olo.x = std::min(olo.x, s.lo.x), olo.y = std::min(olo.y, s.lo.y), olo.z = std::min(olo.z, s.lo.z);
            ohi.x = std::max(ohi.x, s.hi.x), ohi.y = std::max(ohi.y, s.hi.y), ohi.z = std::max(ohi.z, s.hi.z);
            ovol += s.volume;
        }

    out.dropped_parts = drop_repeated_parts(mesh);
    if (mesh.parts.empty() || mesh.triangles() == 0) {
        error = toollang::tr("the new model has no triangles", "das neue Modell hat keine Dreiecke");
        return false;
    }
    smooth_normals(mesh);
    Vec3 nlo, nhi;
    mesh_bounds(mesh, nlo, nhi);
    const double next = std::max({nhi.x - nlo.x, nhi.y - nlo.y, nhi.z - nlo.z});
    const double oext = std::max({ohi.x - olo.x, ohi.y - olo.y, ohi.z - olo.z});
    if (next <= 0) {
        error = toollang::tr("the new model is as flat as a point", "das neue Modell ist flach wie ein Punkt");
        return false;
    }
    const Vec3 nc{(nlo.x + nhi.x) / 2, (nlo.y + nhi.y) / 2, (nlo.z + nhi.z) / 2}, oc{(olo.x + ohi.x) / 2, (olo.y + ohi.y) / 2, (olo.z + ohi.z) / 2};
    double s = (oext > 0 ? oext : 4096) / next;
    // The corners are 16-bit numbers: smaller if the new shape would reach past them.
    const double reach = std::max({std::fabs(oc.x) + (nhi.x - nlo.x) / 2 * s, std::fabs(oc.y) + (nhi.y - nlo.y) / 2 * s,
                                   std::fabs(oc.z) + (nhi.z - nlo.z) / 2 * s});
    if (reach > 32767) {
        s *= 32767 / reach;
        out.notes.push_back(toollang::tr("a bit smaller than the original (larger does not fit the DS's numbers)",
                                     "etwas kleiner als das Original (größer geht mit den Zahlen des DS nicht)"));
    }
    out.scale = s;
    const double nvol = mesh_volume(mesh);
    out.flipped = ovol != 0 && nvol != 0 && ((ovol < 0) != (nvol < 0));

    // Texture coordinates as the main list's material uses them.
    const BmdMaterial* mat = main.material < target.materials.size() ? &target.materials[main.material] : nullptr;
    const uint32_t texmode = mat ? mat->teximage >> 30 : 0;
    int tw = 0, th = 0;
    if (mat && mat->texture < target.textures.size()) tw = target.textures[mat->texture].width, th = target.textures[mat->texture].height;
    const bool per_vertex_uv = main.texcoord && texmode <= 1 && tw > 0 && th > 0;
    double tm[4][2];
    if (mat) texture_matrix(*mat, tw, th, tm);
    const double det = mat ? tm[0][0] * tm[1][1] - tm[0][1] * tm[1][0] : 1;

    Packer pk;
    if (main.restore_slot >= 0) pk.cmd(0x14, {static_cast<uint32_t>(main.restore_slot)});
    if (main.color && !main.normal) pk.cmd(0x20, {main.first_color});
    if (main.texcoord && !per_vertex_uv) pk.cmd(0x22, {main.first_texcoord});
    std::vector<const MeshPart*> order;
    for (const MeshPart& p : mesh.parts)
        if (!dark_material(p.material)) order.push_back(&p);
    for (const MeshPart& p : mesh.parts)
        if (dark_material(p.material)) order.push_back(&p);
    bool dark = false;
    for (const MeshPart* part : order) {
        if (dark_material(part->material) && !dark) {
            // The rest dark: little light, the texture's colours multiplied by almost black.
            dark = true;
            pk.cmd(0x30, {(3u | (3u << 5) | (3u << 10)) | 0x8000u | ((2u | (2u << 5) | (2u << 10)) << 16)});
            pk.cmd(0x31, {0});
            pk.cmd(0x20, {3u | (3u << 5) | (3u << 10)});
        }
        if (dark) ++out.dark_parts;
        pk.cmd(0x40, {0});
        for (size_t t = 0; t < part->pos.size(); ++t) {
            static constexpr int kKeep[3] = {0, 1, 2}, kFlip[3] = {0, 2, 1};
            const int* idx = out.flipped ? kFlip : kKeep;
            for (int q = 0; q < 3; ++q) {
                const size_t c = static_cast<size_t>(idx[q]);
                if (per_vertex_uv && !dark) {
                    const int ui = part->uv[t][c];
                    const double u = ui >= 0 ? mesh.uvs[static_cast<size_t>(ui)][0] : 0, v = ui >= 0 ? mesh.uvs[static_cast<size_t>(ui)][1] : 0;
                    double ss = u * tw * 16, tt = (1 - v) * th * 16;
                    if (texmode == 1 && det != 0) {
                        const double a = ss - tm[3][0], b = tt - tm[3][1];
                        ss = (a * tm[1][1] - b * tm[1][0]) / det;
                        tt = (b * tm[0][0] - a * tm[0][1]) / det;
                    }
                    pk.cmd(0x22, {pack16(ss, tt)});
                }
                if (main.normal || dark) {
                    const int ni = part->nrm[t][c];
                    pk.cmd(0x21, {pack_normal(ni >= 0 ? mesh.normals[static_cast<size_t>(ni)] : Vec3{0, 1, 0})});
                }
                const Vec3& p = mesh.positions[static_cast<size_t>(part->pos[t][c])];
                const double x = (p.x - nc.x) * s + oc.x, y = (p.y - nc.y) * s + oc.y, z = (p.z - nc.z) * s + oc.z;
                pk.cmd(0x23, {pack16(x, y), pack16(z, 0) & 0xFFFF});
            }
            ++out.triangles;
        }
        pk.cmd(0x41);
    }
    if (dark) {  // the material's light and colour back, for whatever the game draws next with it
        pk.cmd(0x30, {mat ? mat->difamb : 0x7FFF7FFFu});
        pk.cmd(0x31, {mat ? mat->speemi : 0});
        if (main.color) pk.cmd(0x20, {main.first_color});
    }
    pk.flush();

    // The main list draws the new shape; the model's other lists nothing.
    const uint8_t* md = target.at(main.list->data, main.list->size);
    ListReplacement first;
    first.id = list_identity(md, main.list->size);
    first.size = main.list->size;
    first.words = std::move(pk.words);
    out.lists.push_back(std::move(first));
    for (const ListScan& l : lists) {
        if (l.list == main.list) continue;
        const uint8_t* d = target.at(l.list->data, l.list->size);
        if (!d || l.list->size == 0) continue;
        ListReplacement r;
        r.id = list_identity(d, l.list->size);
        r.size = l.list->size;
        if (r.id == out.lists[0].id) continue;
        out.lists.push_back(std::move(r));
        ++out.hidden_lists;
    }
    if (main.list->transforms.size() > 1)
        out.notes.push_back(toollang::tr("the original moves with several bones; the new model follows only the first",
                                     "das Original bewegt sich mit mehreren Knochen; das neue Modell folgt nur dem ersten"));
    return true;
}

std::vector<uint8_t> encode_model_pack(const std::vector<ListReplacement>& lists) {
    std::vector<uint8_t> b = {'S', 'M', 'D', 'L'};
    auto u32 = [&](uint32_t v) {
        for (int k = 0; k < 4; ++k) b.push_back(static_cast<uint8_t>(v >> (8 * k)));
    };
    u32(1);
    u32(static_cast<uint32_t>(lists.size()));
    for (const ListReplacement& l : lists) {
        u32(static_cast<uint32_t>(l.id));
        u32(static_cast<uint32_t>(l.id >> 32));
        u32(l.size);
        u32(static_cast<uint32_t>(l.words.size()));
        for (const uint32_t w : l.words) u32(w);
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
            if (!build_replacement(bmd, mesh, r, error)) {
                res.lines.push_back(label + " -> " + where + ": " + error);
                continue;
            }
            std::string line = label + " -> " + where + ": " + std::to_string(r.triangles) + toollang::tr(" triangles, scale ", " Dreiecke, Maßstab ") + number(r.scale);
            auto count = [](int n, const char* one, const char* many) { return std::to_string(n) + " " + (n == 1 ? one : many); };
            if (r.dropped_parts) line += ", " + count(r.dropped_parts, toollang::tr("double part", "doppelter Teil"), toollang::tr("double parts", "doppelte Teile")) + toollang::tr(" left out", " weggelassen");
            if (r.dark_parts) line += ", " + count(r.dark_parts, toollang::tr("part", "Teil"), toollang::tr("parts", "Teile")) + toollang::tr(" dark (eyes)", " dunkel (Augen)");
            if (r.flipped) line += toollang::tr(", front faces turned round", ", Vorderseiten umgedreht");
            if (r.hidden_lists)
                line += ", " + count(r.hidden_lists, toollang::tr("further part", "weiterer Teil"), toollang::tr("further parts", "weitere Teile")) +
                        toollang::tr(" of the original hidden", " des Originals ausgeblendet");
            res.lines.push_back(line);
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
        const std::vector<uint8_t> bytes = encode_model_pack(lists);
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
