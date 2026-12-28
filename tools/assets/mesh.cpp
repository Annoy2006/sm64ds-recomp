#include "mesh.hpp"
#include "tool_lang.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <sstream>

namespace assets {

namespace fs = std::filesystem;

size_t Mesh::triangles() const {
    size_t n = 0;
    for (const MeshPart& p : parts) n += p.pos.size();
    return n;
}

namespace {

constexpr double kPi = 3.14159265358979323846;

// ---- A small XML reader: elements, attributes, text; enough for COLLADA ------------------------------

struct Element {
    std::string name;  // without a namespace prefix
    std::map<std::string, std::string> attrs;
    std::string text;
    std::vector<std::unique_ptr<Element>> children;
    const Element* parent = nullptr;

    const Element* child(const std::string& n) const {
        for (const auto& c : children)
            if (c->name == n) return c.get();
        return nullptr;
    }
    std::vector<const Element*> all(const std::string& n) const {
        std::vector<const Element*> r;
        for (const auto& c : children)
            if (c->name == n) r.push_back(c.get());
        return r;
    }
    std::string attr(const std::string& n) const {
        const auto it = attrs.find(n);
        return it == attrs.end() ? std::string() : it->second;
    }
};

std::string unescape(const std::string& s) {
    if (s.find('&') == std::string::npos) return s;
    std::string r;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '&') {
            r += s[i];
            continue;
        }
        const size_t end = s.find(';', i);
        if (end == std::string::npos) {
            r += s[i];
            continue;
        }
        const std::string e = s.substr(i + 1, end - i - 1);
        if (e == "lt") r += '<';
        else if (e == "gt") r += '>';
        else if (e == "amp") r += '&';
        else if (e == "quot") r += '"';
        else if (e == "apos") r += '\'';
        else if (!e.empty() && e[0] == '#') {
            const long c = e.size() > 1 && (e[1] == 'x' || e[1] == 'X') ? std::strtol(e.c_str() + 2, nullptr, 16) : std::strtol(e.c_str() + 1, nullptr, 10);
            if (c > 0 && c < 128) r += static_cast<char>(c);
        } else {
            r += s.substr(i, end - i + 1);
        }
        i = end;
    }
    return r;
}

std::unique_ptr<Element> parse_xml(const std::string& s, std::string& error) {
    auto root = std::make_unique<Element>();
    Element* cur = root.get();
    size_t i = 0;
    const size_t n = s.size();
    while (i < n) {
        if (s[i] != '<') {
            const size_t next = s.find('<', i);
            const size_t end = next == std::string::npos ? n : next;
            cur->text.append(s, i, end - i);
            i = end;
            continue;
        }
        if (s.compare(i, 4, "<!--") == 0) {
            const size_t e = s.find("-->", i + 4);
            i = e == std::string::npos ? n : e + 3;
            continue;
        }
        if (s.compare(i, 9, "<![CDATA[") == 0) {
            const size_t e = s.find("]]>", i + 9);
            const size_t end = e == std::string::npos ? n : e;
            cur->text.append(s, i + 9, end - i - 9);
            i = e == std::string::npos ? n : e + 3;
            continue;
        }
        if (i + 1 < n && (s[i + 1] == '?' || s[i + 1] == '!')) {
            const size_t e = s.find('>', i);
            i = e == std::string::npos ? n : e + 1;
            continue;
        }
        if (i + 1 < n && s[i + 1] == '/') {
            const size_t e = s.find('>', i);
            if (cur->parent) cur = const_cast<Element*>(cur->parent);
            i = e == std::string::npos ? n : e + 1;
            continue;
        }
        // A start tag.
        size_t j = i + 1;
        while (j < n && !std::isspace(static_cast<unsigned char>(s[j])) && s[j] != '>' && s[j] != '/') ++j;
        auto el = std::make_unique<Element>();
        std::string name = s.substr(i + 1, j - i - 1);
        const size_t colon = name.find(':');
        el->name = colon == std::string::npos ? name : name.substr(colon + 1);
        el->parent = cur;
        bool closed = false;
        while (j < n) {
            while (j < n && std::isspace(static_cast<unsigned char>(s[j]))) ++j;
            if (j >= n) break;
            if (s[j] == '>') {
                ++j;
                break;
            }
            if (s[j] == '/') {
                closed = true;
                ++j;
                continue;
            }
            size_t k = j;
            while (k < n && s[k] != '=' && !std::isspace(static_cast<unsigned char>(s[k])) && s[k] != '>' && s[k] != '/') ++k;
            const std::string key = s.substr(j, k - j);
            while (k < n && std::isspace(static_cast<unsigned char>(s[k]))) ++k;
            std::string value;
            if (k < n && s[k] == '=') {
                ++k;
                while (k < n && std::isspace(static_cast<unsigned char>(s[k]))) ++k;
                if (k < n && (s[k] == '"' || s[k] == '\'')) {
                    const char q = s[k];
                    const size_t e = s.find(q, k + 1);
                    if (e == std::string::npos) {
                        error = toollang::tr("XML: attribute without an end", "XML: Attribut ohne Ende");
                        return nullptr;
                    }
                    value = unescape(s.substr(k + 1, e - k - 1));
                    k = e + 1;
                }
            }
            el->attrs[key] = value;
            j = k;
        }
        Element* raw = el.get();
        cur->children.push_back(std::move(el));
        if (!closed) cur = raw;
        i = j;
    }
    return root;
}

const Element* find_first(const Element* e, const std::string& name) {
    if (e->name == name) return e;
    for (const auto& c : e->children)
        if (const Element* f = find_first(c.get(), name)) return f;
    return nullptr;
}

void find_all(const Element* e, const std::string& name, std::vector<const Element*>& out) {
    if (e->name == name) out.push_back(e);
    for (const auto& c : e->children) find_all(c.get(), name, out);
}

std::vector<double> numbers(const std::string& text) {
    std::vector<double> r;
    const char* p = text.c_str();
    char* end = nullptr;
    for (;;) {
        while (*p && std::isspace(static_cast<unsigned char>(*p))) ++p;
        if (!*p) break;
        const double v = std::strtod(p, &end);
        if (end == p) {
            ++p;
            continue;
        }
        r.push_back(v);
        p = end;
    }
    return r;
}

std::vector<int> integers(const std::string& text) {
    std::vector<int> r;
    const char* p = text.c_str();
    char* end = nullptr;
    for (;;) {
        while (*p && std::isspace(static_cast<unsigned char>(*p))) ++p;
        if (!*p) break;
        const long v = std::strtol(p, &end, 10);
        if (end == p) {
            ++p;
            continue;
        }
        r.push_back(static_cast<int>(v));
        p = end;
    }
    return r;
}

// 4 x 4, column vectors as COLLADA writes them: p' = M p.
struct M44 {
    double m[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
    M44 operator*(const M44& b) const {
        M44 r;
        for (int i = 0; i < 4; ++i)
            for (int j = 0; j < 4; ++j) {
                r.m[i][j] = 0;
                for (int k = 0; k < 4; ++k) r.m[i][j] += m[i][k] * b.m[k][j];
            }
        return r;
    }
    Vec3 point(const Vec3& p) const {
        return {m[0][0] * p.x + m[0][1] * p.y + m[0][2] * p.z + m[0][3], m[1][0] * p.x + m[1][1] * p.y + m[1][2] * p.z + m[1][3],
                m[2][0] * p.x + m[2][1] * p.y + m[2][2] * p.z + m[2][3]};
    }
    Vec3 dir(const Vec3& p) const {
        return {m[0][0] * p.x + m[0][1] * p.y + m[0][2] * p.z, m[1][0] * p.x + m[1][1] * p.y + m[1][2] * p.z,
                m[2][0] * p.x + m[2][1] * p.y + m[2][2] * p.z};
    }
};

M44 node_matrix(const Element* node) {
    M44 r;
    for (const auto& c : node->children) {
        const std::vector<double> v = numbers(c->text);
        M44 t;
        if (c->name == "matrix" && v.size() >= 16) {
            for (int i = 0; i < 4; ++i)
                for (int j = 0; j < 4; ++j) t.m[i][j] = v[static_cast<size_t>(i * 4 + j)];
        } else if (c->name == "translate" && v.size() >= 3) {
            t.m[0][3] = v[0], t.m[1][3] = v[1], t.m[2][3] = v[2];
        } else if (c->name == "scale" && v.size() >= 3) {
            t.m[0][0] = v[0], t.m[1][1] = v[1], t.m[2][2] = v[2];
        } else if (c->name == "rotate" && v.size() >= 4) {
            double x = v[0], y = v[1], z = v[2];
            const double l = std::sqrt(x * x + y * y + z * z);
            if (l == 0) continue;
            x /= l, y /= l, z /= l;
            const double a = v[3] * kPi / 180, cs = std::cos(a), sn = std::sin(a), t1 = 1 - cs;
            t.m[0][0] = cs + x * x * t1, t.m[0][1] = x * y * t1 - z * sn, t.m[0][2] = x * z * t1 + y * sn;
            t.m[1][0] = y * x * t1 + z * sn, t.m[1][1] = cs + y * y * t1, t.m[1][2] = y * z * t1 - x * sn;
            t.m[2][0] = z * x * t1 - y * sn, t.m[2][1] = z * y * t1 + x * sn, t.m[2][2] = cs + z * z * t1;
        } else {
            continue;
        }
        r = r * t;
    }
    return r;
}

struct Source {
    std::vector<double> values;
    int stride = 1;
};

std::string url_id(const std::string& url) { return !url.empty() && url[0] == '#' ? url.substr(1) : url; }

// A <source>: its numbers and how many make one value (accessor stride).
Source source_of(const std::map<std::string, const Element*>& ids, const std::string& id) {
    Source s;
    const auto it = ids.find(url_id(id));
    if (it == ids.end()) return s;
    const Element* fa = find_first(it->second, "float_array");
    if (!fa) return s;
    s.values = numbers(fa->text);
    if (const Element* acc = find_first(it->second, "accessor")) {
        const int st = std::atoi(acc->attr("stride").c_str());
        if (st > 0) s.stride = st;
    }
    return s;
}

M44 matrix16(const std::vector<double>& v, size_t at) {
    M44 r;
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) r.m[i][j] = v[at + static_cast<size_t>(i * 4 + j)];
    return r;
}

M44 weighted_sum(const M44& a, double wa, const M44& b, double wb) {
    M44 r;
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) r.m[i][j] = a.m[i][j] * wa + b.m[i][j] * wb;
    return r;
}

std::string trimmed(const std::string& s) {
    const size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    const size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

using Ids = std::map<std::string, const Element*>;

// The file an <image> names (COLLADA 1.4: init_from text; 1.5: init_from/ref).
std::string image_path(const Ids& ids, const std::string& image_id) {
    const auto it = ids.find(url_id(trimmed(image_id)));
    if (it == ids.end() || it->second->name != "image") return "";
    const Element* init = it->second->child("init_from");
    if (!init) return "";
    if (const Element* ref = init->child("ref")) return trimmed(ref->text);
    return trimmed(init->text);
}

// The picture a <texture texture="..."> of an effect shows: through its sampler and surface parameters
// (1.4), the sampler's instance_image (1.5), or an image named directly.
std::string texture_image(const Ids& ids, const Element* effect, const std::string& texture) {
    std::vector<const Element*> params;
    find_all(effect, "newparam", params);
    auto param = [&](const std::string& sid) -> const Element* {
        for (const Element* p : params)
            if (p->attr("sid") == sid) return p;
        return nullptr;
    };
    if (const Element* np = param(texture)) {
        if (const Element* s2 = find_first(np, "sampler2D")) {
            if (const Element* ii = s2->child("instance_image")) return image_path(ids, ii->attr("url"));
            if (const Element* src = s2->child("source"))
                if (const Element* sp = param(trimmed(src->text)))
                    if (const Element* surf = find_first(sp, "surface"))
                        if (const Element* init = surf->child("init_from")) return image_path(ids, init->text);
        }
        if (const Element* surf = find_first(np, "surface"))
            if (const Element* init = surf->child("init_from")) return image_path(ids, init->text);
    }
    return image_path(ids, texture);
}

struct MaterialInfo {
    std::string image;
    bool has_color = false;
    double color[3] = {1, 1, 1};
};

// A material's diffuse picture or colour, from its effect.
MaterialInfo material_info(const Ids& ids, const std::string& material_id) {
    MaterialInfo r;
    const auto it = ids.find(material_id);
    if (it == ids.end()) return r;
    const Element* ie = it->second->child("instance_effect");
    if (!ie) return r;
    const auto ef = ids.find(url_id(ie->attr("url")));
    if (ef == ids.end()) return r;
    std::vector<const Element*> diffuse;
    find_all(ef->second, "diffuse", diffuse);
    for (const Element* d : diffuse) {
        if (const Element* t = d->child("texture"))
            if (r.image.empty()) r.image = texture_image(ids, ef->second, t->attr("texture"));
        if (const Element* c = d->child("color")) {
            const std::vector<double> v = numbers(c->text);
            if (v.size() >= 3 && !r.has_color) {
                r.has_color = true;
                for (int k = 0; k < 3; ++k) r.color[k] = std::clamp(v[static_cast<size_t>(k)], 0.0, 1.0);
            }
        }
    }
    return r;
}

// The names a <source> holds (Name_array or IDREF_array).
std::vector<std::string> names_of(const Ids& ids, const std::string& source) {
    std::vector<std::string> r;
    const auto it = ids.find(url_id(source));
    if (it == ids.end()) return r;
    const Element* a = find_first(it->second, "Name_array");
    if (!a) a = find_first(it->second, "IDREF_array");
    if (!a) return r;
    std::istringstream in(a->text);
    std::string w;
    while (in >> w) r.push_back(w);
    return r;
}

// An instanced shape: a geometry with the transform of the nodes above it, or (skin) one matrix per corner.
struct Instance {
    const Element* geometry = nullptr;
    M44 m;
    std::string name;
    std::map<std::string, std::string> materials;  // symbol -> material id
    const Element* controller = nullptr;
    std::vector<std::string> skeletons;  // ids of the nodes the joints are looked for under
};

void add_geometry(Mesh& out, const Ids& ids, const Instance& in, const std::vector<M44>* skin, const std::vector<int>* joint_of,
                  std::map<std::string, MaterialInfo>& infos) {
    const Element* mesh = in.geometry->child("mesh");
    if (!mesh) return;
    for (const auto& prim : mesh->children) {
        const std::string kind = prim->name;
        if (kind != "triangles" && kind != "polylist" && kind != "polygons") continue;
        struct Input {
            std::string semantic;
            Source src;
            int offset = 0;
            size_t base = 0;  // where its values went in the mesh
        };
        std::vector<Input> inputs;
        int stride = 0;
        bool have_uv = false;
        for (const Element* ie : prim->all("input")) {
            Input x;
            x.semantic = ie->attr("semantic");
            x.offset = std::atoi(ie->attr("offset").c_str());
            stride = std::max(stride, x.offset + 1);
            if (x.semantic == "VERTEX") {
                // The <vertices> element: its POSITION (and maybe NORMAL, TEXCOORD) at the same index.
                const auto vt = ids.find(url_id(ie->attr("source")));
                if (vt == ids.end()) continue;
                for (const Element* vi : vt->second->all("input")) {
                    Input y;
                    y.semantic = vi->attr("semantic");
                    y.offset = x.offset;
                    y.src = source_of(ids, vi->attr("source"));
                    if (y.semantic == "POSITION" || y.semantic == "NORMAL" || (y.semantic == "TEXCOORD" && !have_uv)) {
                        have_uv |= y.semantic == "TEXCOORD";
                        inputs.push_back(std::move(y));
                    }
                }
                continue;
            }
            if (x.semantic != "NORMAL" && !(x.semantic == "TEXCOORD" && !have_uv)) continue;
            have_uv |= x.semantic == "TEXCOORD";
            x.src = source_of(ids, ie->attr("source"));
            inputs.push_back(std::move(x));
        }
        const Input* pos_in = nullptr;
        for (const Input& x : inputs)
            if (x.semantic == "POSITION") pos_in = &x;
        if (!pos_in || stride == 0) continue;
        const int pos_offset = pos_in->offset;
        // The values into the mesh: positions through the node's transform or their skin matrix; normals
        // the same way (with a skin: per corner, by the corner's position).
        std::vector<Vec3> raw_normals;
        for (Input& x : inputs) {
            const int st = std::max(1, x.src.stride);
            const size_t count = x.src.values.size() / static_cast<size_t>(st);
            auto vec = [&](size_t k) {
                return Vec3{x.src.values[k * st], st > 1 ? x.src.values[k * st + 1] : 0, st > 2 ? x.src.values[k * st + 2] : 0};
            };
            if (x.semantic == "POSITION") {
                x.base = out.positions.size();
                for (size_t k = 0; k < count; ++k) {
                    const bool skinned = skin && k < skin->size();
                    out.positions.push_back(skinned ? (*skin)[k].point(vec(k)) : in.m.point(vec(k)));
                    out.joint.push_back(skinned && joint_of && k < joint_of->size() ? (*joint_of)[k] : -1);
                }
            } else if (x.semantic == "NORMAL") {
                if (skin) {
                    x.base = 0;
                    for (size_t k = 0; k < count; ++k) raw_normals.push_back(vec(k));
                    continue;
                }
                x.base = out.normals.size();
                for (size_t k = 0; k < count; ++k) {
                    Vec3 d = in.m.dir(vec(k));
                    const double l = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
                    if (l > 0) d.x /= l, d.y /= l, d.z /= l;
                    out.normals.push_back(d);
                }
            } else {
                x.base = out.uvs.size();
                for (size_t k = 0; k < count; ++k) out.uvs.push_back({x.src.values[k * st], st > 1 ? x.src.values[k * st + 1] : 0});
            }
        }
        std::map<std::pair<int, int>, int> skinned_normal;  // (position, normal) -> index in out.normals
        MeshPart part;
        part.name = in.name;
        const std::string symbol = prim->attr("material");
        const auto mt = in.materials.find(symbol);
        const std::string material_id = mt != in.materials.end() ? mt->second : url_id(symbol);
        {
            const auto me = ids.find(material_id);
            part.material = me != ids.end() && !me->second->attr("name").empty() ? me->second->attr("name") : material_id;
            auto info = infos.find(material_id);
            if (info == infos.end()) info = infos.emplace(material_id, material_info(ids, material_id)).first;
            if (!info->second.image.empty()) {
                const auto f = std::find(out.images.begin(), out.images.end(), info->second.image);
                part.image = static_cast<int>(f - out.images.begin());
                if (f == out.images.end()) out.images.push_back(info->second.image);
            }
            part.has_color = info->second.has_color;
            for (int k = 0; k < 3; ++k) part.color[k] = info->second.color[k];
        }
        // The polygons: corner lists of `stride` indices each.
        std::vector<std::vector<int>> polys;
        if (kind == "triangles") {
            const Element* p = prim->child("p");
            if (p) {
                const std::vector<int> idx = integers(p->text);
                for (size_t k = 0; k + 3 * static_cast<size_t>(stride) <= idx.size(); k += 3 * static_cast<size_t>(stride))
                    polys.emplace_back(idx.begin() + static_cast<long>(k), idx.begin() + static_cast<long>(k + 3 * static_cast<size_t>(stride)));
            }
        } else if (kind == "polylist") {
            const Element* p = prim->child("p");
            const Element* vc = prim->child("vcount");
            if (p && vc) {
                const std::vector<int> idx = integers(p->text), counts = integers(vc->text);
                size_t k = 0;
                for (const int c : counts) {
                    const size_t len = static_cast<size_t>(std::max(0, c)) * static_cast<size_t>(stride);
                    if (k + len > idx.size()) break;
                    polys.emplace_back(idx.begin() + static_cast<long>(k), idx.begin() + static_cast<long>(k + len));
                    k += len;
                }
            }
        } else {
            for (const Element* p : prim->all("p")) polys.push_back(integers(p->text));
        }
        const int pos_count = static_cast<int>(pos_in->src.values.size() / static_cast<size_t>(std::max(1, pos_in->src.stride)));
        for (const std::vector<int>& poly : polys) {
            const size_t corners = poly.size() / static_cast<size_t>(stride);
            for (size_t c = 2; c < corners; ++c) {
                std::array<int, 3> P{-1, -1, -1}, U{-1, -1, -1}, N{-1, -1, -1};
                const size_t corner[3] = {0, c - 1, c};
                bool ok = true;
                for (int q = 0; q < 3; ++q) {
                    const int vpos = poly[corner[q] * static_cast<size_t>(stride) + static_cast<size_t>(pos_offset)];
                    for (const Input& x : inputs) {
                        const int v = poly[corner[q] * static_cast<size_t>(stride) + static_cast<size_t>(x.offset)];
                        const int st = std::max(1, x.src.stride);
                        const int count = static_cast<int>(x.src.values.size() / static_cast<size_t>(st));
                        if (v < 0 || v >= count) {
                            if (x.semantic == "POSITION") ok = false;
                            continue;
                        }
                        const int at = static_cast<int>(x.base) + v;
                        if (x.semantic == "POSITION") {
                            P[q] = at;
                        } else if (x.semantic == "NORMAL") {
                            if (!skin) {
                                N[q] = at;
                            } else if (vpos >= 0 && vpos < pos_count) {
                                const auto key = std::make_pair(vpos, v);
                                const auto f = skinned_normal.find(key);
                                if (f != skinned_normal.end()) {
                                    N[q] = f->second;
                                } else {
                                    const M44& sm = static_cast<size_t>(vpos) < skin->size() ? (*skin)[static_cast<size_t>(vpos)] : in.m;
                                    Vec3 d = sm.dir(raw_normals[static_cast<size_t>(v)]);
                                    const double l = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
                                    if (l > 0) d.x /= l, d.y /= l, d.z /= l;
                                    N[q] = static_cast<int>(out.normals.size());
                                    out.normals.push_back(d);
                                    skinned_normal[key] = N[q];
                                }
                            }
                        } else {
                            U[q] = at;
                        }
                    }
                }
                if (!ok) continue;
                part.pos.push_back(P);
                part.uv.push_back(U);
                part.nrm.push_back(N);
            }
        }
        if (!part.pos.empty()) out.parts.push_back(std::move(part));
    }
}

// The matrix per corner of a skinned shape (<skin>): the joints' matrices as the scene places them, times
// their inverse bind matrices, times the bind shape matrix, blended by the corner's weights; and the joint
// that weighs most. Joints are found by sid (as <Name_array> names them), else by name or id, first under
// the instance's <skeleton> nodes.
bool skin_matrices(const Ids& ids, const Element* skin, const Instance& in, const M44& up, const std::vector<const Element*>& nodes,
                   const std::map<const Element*, M44>& world, Mesh& out, std::vector<M44>& per_vertex, std::vector<int>& joint_of) {
    M44 bsm;
    if (const Element* b = skin->child("bind_shape_matrix")) {
        const std::vector<double> v = numbers(b->text);
        if (v.size() >= 16) bsm = matrix16(v, 0);
    }
    const Element* joints = skin->child("joints");
    const Element* weights = skin->child("vertex_weights");
    if (!joints || !weights) return false;
    std::vector<std::string> names;
    std::vector<double> inv_bind;
    for (const Element* ie : joints->all("input")) {
        if (ie->attr("semantic") == "JOINT") names = names_of(ids, ie->attr("source"));
        if (ie->attr("semantic") == "INV_BIND_MATRIX") inv_bind = source_of(ids, ie->attr("source")).values;
    }
    // Each joint's matrix from the bind pose to the scene's pose (with Y up).
    auto under = [&](const Element* n, const Element* root) {
        for (const Element* p = n; p; p = p->parent)
            if (p == root) return true;
        return false;
    };
    std::vector<const Element*> roots;
    for (const std::string& s : in.skeletons) {
        const auto it = ids.find(url_id(s));
        if (it != ids.end()) roots.push_back(it->second);
    }
    auto find_joint = [&](const std::string& name) -> const Element* {
        for (int pass = 0; pass < 2; ++pass)
            for (const char* key : {"sid", "name", "id"})
                for (const Element* n : nodes) {
                    if (n->attr(key) != name) continue;
                    if (pass == 0 && !roots.empty() && !std::any_of(roots.begin(), roots.end(), [&](const Element* r) { return under(n, r); })) continue;
                    return n;
                }
        return nullptr;
    };
    const M44 rest = up * bsm;  // a corner bound to nothing, or a joint not found: as bound
    std::vector<M44> joint_m(names.size(), rest);
    std::vector<int> global(names.size(), -1);
    for (size_t j = 0; j < names.size(); ++j) {
        const auto f = std::find(out.joints.begin(), out.joints.end(), names[j]);
        global[j] = static_cast<int>(f - out.joints.begin());
        if (f == out.joints.end()) out.joints.push_back(names[j]);
        const Element* node = find_joint(names[j]);
        const auto w = node ? world.find(node) : world.end();
        if (w == world.end() || inv_bind.size() < (j + 1) * 16) continue;
        joint_m[j] = w->second * matrix16(inv_bind, j * 16) * bsm;
    }
    int joint_offset = -1, weight_offset = -1, stride = 0;
    std::vector<double> wv;
    for (const Element* ie : weights->all("input")) {
        const int off = std::atoi(ie->attr("offset").c_str());
        stride = std::max(stride, off + 1);
        if (ie->attr("semantic") == "JOINT") joint_offset = off;
        if (ie->attr("semantic") == "WEIGHT") weight_offset = off, wv = source_of(ids, ie->attr("source")).values;
    }
    const Element* vc = weights->child("vcount");
    const Element* vv = weights->child("v");
    if (!vc || !vv || joint_offset < 0 || weight_offset < 0) return false;
    const std::vector<int> counts = integers(vc->text), v = integers(vv->text);
    per_vertex.assign(counts.size(), rest);
    joint_of.assign(counts.size(), -1);
    size_t at = 0;
    for (size_t k = 0; k < counts.size(); ++k) {
        M44 sum;
        for (auto& row : sum.m)
            for (double& e : row) e = 0;
        double total = 0, best = 0;
        for (int i = 0; i < counts[k]; ++i, at += static_cast<size_t>(stride)) {
            if (at + static_cast<size_t>(stride) > v.size()) break;
            const int j = v[at + static_cast<size_t>(joint_offset)], wi = v[at + static_cast<size_t>(weight_offset)];
            const double w = wi >= 0 && static_cast<size_t>(wi) < wv.size() ? wv[static_cast<size_t>(wi)] : 0;
            if (w <= 0) continue;
            const bool known = j >= 0 && static_cast<size_t>(j) < joint_m.size();
            sum = weighted_sum(sum, 1, known ? joint_m[static_cast<size_t>(j)] : rest, w);
            total += w;
            if (known && w > best) best = w, joint_of[k] = global[static_cast<size_t>(j)];
        }
        if (total > 0) per_vertex[k] = weighted_sum(sum, 1 / total, sum, 0);
    }
    return true;
}

}  // namespace

bool parse_dae(const std::string& text, Mesh& out, std::string& error) {
    out = Mesh{};
    const std::unique_ptr<Element> doc = parse_xml(text, error);
    if (!doc) return false;
    const Element* collada = find_first(doc.get(), "COLLADA");
    if (!collada) {
        error = toollang::tr("not a COLLADA file", "keine COLLADA-Datei");
        return false;
    }
    // The ids of everything (sources, vertices, geometries, materials, nodes).
    Ids ids;
    std::vector<const Element*> stack = {collada};
    while (!stack.empty()) {
        const Element* e = stack.back();
        stack.pop_back();
        const std::string id = e->attr("id");
        if (!id.empty()) ids[id] = e;
        for (const auto& c : e->children) stack.push_back(c.get());
    }
    M44 up;
    if (const Element* a = find_first(collada, "up_axis")) {
        const std::string ax = trimmed(a->text);
        if (ax.rfind("Z_UP", 0) == 0) up.m[1][1] = 0, up.m[1][2] = 1, up.m[2][1] = -1, up.m[2][2] = 0;  // (x, z, -y)
        else if (ax.rfind("X_UP", 0) == 0) up.m[0][0] = 0, up.m[0][1] = -1, up.m[1][0] = 1, up.m[1][1] = 0;  // (-y, x, z)
    }
    // Every instanced geometry and skin, with the transforms of the nodes above it; every node's place.
    std::vector<Instance> instances;
    std::vector<const Element*> nodes;
    std::map<const Element*, M44> world;
    auto bind_materials = [&](const Element* inst, Instance& in) {
        std::vector<const Element*> bound;
        find_all(inst, "instance_material", bound);
        for (const Element* b : bound) in.materials[b->attr("symbol")] = url_id(b->attr("target"));
    };
    std::function<void(const Element*, const M44&, int)> walk = [&](const Element* node, const M44& parent, int depth) {
        if (depth > 64) return;
        const M44 m = parent * node_matrix(node);
        nodes.push_back(node);
        world[node] = m;
        std::string node_name = node->attr("name");
        if (node_name.empty()) node_name = node->attr("id");
        for (const auto& c : node->children) {
            if (c->name == "node") walk(c.get(), m, depth + 1);
            if (c->name == "instance_node") {
                const auto it = ids.find(url_id(c->attr("url")));
                if (it != ids.end()) walk(it->second, m, depth + 1);
            }
            if (c->name == "instance_geometry") {
                const auto it = ids.find(url_id(c->attr("url")));
                if (it == ids.end()) continue;
                Instance in;
                in.geometry = it->second;
                in.m = m;
                in.name = !node_name.empty() ? node_name : it->second->attr("name");
                bind_materials(c.get(), in);
                instances.push_back(std::move(in));
            }
            if (c->name == "instance_controller") {
                const auto it = ids.find(url_id(c->attr("url")));
                if (it == ids.end()) continue;
                Instance in;
                in.controller = it->second;
                in.m = m;
                in.name = node_name;
                for (const Element* s : c->all("skeleton")) in.skeletons.push_back(trimmed(s->text));
                bind_materials(c.get(), in);
                instances.push_back(std::move(in));
            }
        }
    };
    std::vector<const Element*> scenes;
    find_all(collada, "visual_scene", scenes);
    for (const Element* sc : scenes)
        for (const Element* n : sc->all("node")) walk(n, up, 0);
    if (instances.empty()) {  // no scene: every geometry as it is
        std::vector<const Element*> geos;
        find_all(collada, "geometry", geos);
        for (const Element* g : geos) {
            Instance in;
            in.geometry = g;
            in.m = up;
            in.name = g->attr("name");
            instances.push_back(std::move(in));
        }
    }
    std::map<std::string, MaterialInfo> infos;
    for (Instance& in : instances) {
        if (!in.controller) {
            add_geometry(out, ids, in, nullptr, nullptr, infos);
            continue;
        }
        const Element* skin = in.controller->child("skin");
        if (!skin) continue;  // a morph or something else: not read
        const auto g = ids.find(url_id(skin->attr("source")));
        if (g == ids.end() || g->second->name != "geometry") continue;
        in.geometry = g->second;
        if (in.name.empty()) in.name = g->second->attr("name");
        std::vector<M44> per_vertex;
        std::vector<int> joint_of;
        if (skin_matrices(ids, skin, in, up, nodes, world, out, per_vertex, joint_of)) {
            add_geometry(out, ids, in, &per_vertex, &joint_of, infos);
        } else {  // weights unreadable: as bound
            M44 bsm;
            if (const Element* b = skin->child("bind_shape_matrix")) {
                const std::vector<double> v = numbers(b->text);
                if (v.size() >= 16) bsm = matrix16(v, 0);
            }
            in.m = up * bsm;
            add_geometry(out, ids, in, nullptr, nullptr, infos);
        }
    }
    if (out.parts.empty()) {
        error = toollang::tr("no triangles in the file", "keine Dreiecke in der Datei");
        return false;
    }
    return true;
}

namespace {

// The materials of OBJ's mtllib files: map_Kd (the picture; options before the file name skipped) and Kd.
struct ObjMaterial {
    std::string image;
    bool has_color = false;
    double color[3] = {1, 1, 1};
};

void read_mtl(const std::string& text, std::map<std::string, ObjMaterial>& out) {
    std::istringstream in(text);
    std::string line;
    ObjMaterial* cur = nullptr;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::istringstream ls(line);
        std::string tag;
        ls >> tag;
        if (tag == "newmtl") {
            std::string name;
            std::getline(ls >> std::ws, name);
            cur = &out[name];
        } else if (cur && tag == "Kd") {
            double c[3] = {1, 1, 1};
            if (ls >> c[0] >> c[1] >> c[2]) {
                cur->has_color = true;
                for (int k = 0; k < 3; ++k) cur->color[k] = std::clamp(c[k], 0.0, 1.0);
            }
        } else if (cur && tag == "map_Kd") {
            std::string rest;
            std::getline(ls >> std::ws, rest);
            // Options ("-s 1 1 1", "-bm 0.5", "-clamp on") come first; the file name is what follows them.
            static const std::map<std::string, int> kArgs = {{"-blendu", 1}, {"-blendv", 1}, {"-bm", 1}, {"-boost", 1}, {"-cc", 1},
                                                             {"-clamp", 1}, {"-imfchan", 1}, {"-mm", 2}, {"-o", 3}, {"-s", 3},
                                                             {"-t", 3}, {"-texres", 1}};
            for (;;) {
                std::istringstream rs(rest);
                std::string first;
                rs >> first;
                const auto a = kArgs.find(first);
                if (a == kArgs.end()) break;
                std::string skip;
                for (int k = 0; k < a->second; ++k) rs >> skip;
                std::getline(rs >> std::ws, rest);
            }
            cur->image = trimmed(rest);
        }
    }
}

}  // namespace

bool parse_obj(const std::string& text, Mesh& out, std::string& error, const std::function<std::string(const std::string&)>& read) {
    out = Mesh{};
    std::istringstream in(text);
    std::string line, material = "default", object;
    std::map<std::string, ObjMaterial> materials;
    std::map<std::pair<std::string, std::string>, size_t> part_of;
    auto part = [&]() -> MeshPart& {
        const auto it = part_of.find({object, material});
        if (it != part_of.end()) return out.parts[it->second];
        part_of[{object, material}] = out.parts.size();
        MeshPart p;
        p.material = material;
        p.name = object;
        const auto m = materials.find(material);
        if (m != materials.end()) {
            if (!m->second.image.empty()) {
                const auto f = std::find(out.images.begin(), out.images.end(), m->second.image);
                p.image = static_cast<int>(f - out.images.begin());
                if (f == out.images.end()) out.images.push_back(m->second.image);
            }
            p.has_color = m->second.has_color;
            for (int k = 0; k < 3; ++k) p.color[k] = m->second.color[k];
        }
        out.parts.push_back(std::move(p));
        return out.parts.back();
    };
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::istringstream ls(line);
        std::string tag;
        ls >> tag;
        if (tag == "v") {
            Vec3 p;
            ls >> p.x >> p.y >> p.z;
            out.positions.push_back(p);
        } else if (tag == "vt") {
            std::array<double, 2> t{0, 0};
            ls >> t[0] >> t[1];
            out.uvs.push_back(t);
        } else if (tag == "vn") {
            Vec3 n;
            ls >> n.x >> n.y >> n.z;
            const double l = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
            if (l > 0) n.x /= l, n.y /= l, n.z /= l;
            out.normals.push_back(n);
        } else if (tag == "usemtl") {
            std::getline(ls >> std::ws, material);
            if (material.empty()) material = "default";
        } else if (tag == "o" || tag == "g") {
            std::getline(ls >> std::ws, object);
        } else if (tag == "mtllib" && read) {
            std::string name;
            std::getline(ls >> std::ws, name);
            read_mtl(read(trimmed(name)), materials);
        } else if (tag == "f") {
            std::vector<std::array<int, 3>> corners;
            std::string c;
            while (ls >> c) {
                std::array<int, 3> idx{-1, -1, -1};
                const size_t counts[3] = {out.positions.size(), out.uvs.size(), out.normals.size()};
                size_t start = 0;
                for (int k = 0; k < 3 && start <= c.size(); ++k) {
                    const size_t slash = c.find('/', start);
                    const std::string field = c.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
                    if (!field.empty()) {
                        const long v = std::strtol(field.c_str(), nullptr, 10);
                        const long i = v < 0 ? static_cast<long>(counts[k]) + v : v - 1;
                        if (i >= 0 && static_cast<size_t>(i) < counts[k]) idx[static_cast<size_t>(k)] = static_cast<int>(i);
                    }
                    if (slash == std::string::npos) break;
                    start = slash + 1;
                }
                if (idx[0] >= 0) corners.push_back(idx);
            }
            MeshPart& p = part();
            for (size_t k = 2; k < corners.size(); ++k) {
                p.pos.push_back({corners[0][0], corners[k - 1][0], corners[k][0]});
                p.uv.push_back({corners[0][1], corners[k - 1][1], corners[k][1]});
                p.nrm.push_back({corners[0][2], corners[k - 1][2], corners[k][2]});
            }
        }
    }
    std::vector<MeshPart> kept;
    for (MeshPart& p : out.parts)
        if (!p.pos.empty()) kept.push_back(std::move(p));
    out.parts = std::move(kept);
    out.joint.assign(out.positions.size(), -1);
    if (out.parts.empty()) {
        error = toollang::tr("no faces in the file", "keine Flächen in der Datei");
        return false;
    }
    return true;
}

bool load_mesh(const fs::path& file, Mesh& out, std::string& error) {
    std::ifstream f(file, std::ios::binary);
    if (!f) {
        error = toollang::tr("cannot be read", "lässt sich nicht lesen");
        return false;
    }
    const std::string text{std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
    std::string ext = file.extension().string();
    for (char& ch : ext) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (ext == ".dae") return parse_dae(text, out, error);
    if (ext == ".obj")
        return parse_obj(text, out, error, [&](const std::string& name) {
            std::ifstream m(file.parent_path() / fs::path(std::u8string(name.begin(), name.end())), std::ios::binary);
            return m ? std::string{std::istreambuf_iterator<char>(m), std::istreambuf_iterator<char>()} : std::string();
        });
    error = toollang::tr("unknown format (only .dae and .obj)", "unbekanntes Format (nur .dae und .obj)");
    return false;
}

int drop_repeated_parts(Mesh& m) {
    std::set<std::vector<double>> seen;
    std::vector<MeshPart> kept;
    int dropped = 0;
    for (MeshPart& p : m.parts) {
        std::vector<double> key;
        key.reserve(p.pos.size() * 9);
        for (const auto& t : p.pos)
            for (const int i : t) {
                const Vec3& v = m.positions[static_cast<size_t>(i)];
                key.push_back(v.x), key.push_back(v.y), key.push_back(v.z);
            }
        if (!seen.insert(key).second) {
            ++dropped;
            continue;
        }
        kept.push_back(std::move(p));
    }
    m.parts = std::move(kept);
    return dropped;
}

std::vector<std::string> drop_variant_parts(Mesh& m) {
    // Per object: its box, and the key its name gives with every run of digits as '#'.
    struct Object {
        std::string name, key;
        std::vector<long> numbers;
        Vec3 lo{1e300, 1e300, 1e300}, hi{-1e300, -1e300, -1e300};
        bool dropped = false;
    };
    std::vector<Object> objects;
    std::map<std::string, size_t> index;
    for (const MeshPart& p : m.parts) {
        auto [it, fresh] = index.emplace(p.name, objects.size());
        if (fresh) {
            Object o;
            o.name = p.name;
            std::string base = p.name;
            // Blender's endings for copies (".001") say nothing about the object.
            if (base.size() > 4 && base[base.size() - 4] == '.' && std::isdigit(static_cast<unsigned char>(base[base.size() - 3])) &&
                std::isdigit(static_cast<unsigned char>(base[base.size() - 2])) && std::isdigit(static_cast<unsigned char>(base.back())))
                base.resize(base.size() - 4);
            for (size_t i = 0; i < base.size();) {
                if (std::isdigit(static_cast<unsigned char>(base[i]))) {
                    size_t j = i;
                    while (j < base.size() && std::isdigit(static_cast<unsigned char>(base[j]))) ++j;
                    o.numbers.push_back(std::strtol(base.substr(i, std::min<size_t>(j - i, 9)).c_str(), nullptr, 10));
                    o.key += '#';
                    i = j;
                } else {
                    o.key += base[i++];
                }
            }
            objects.push_back(std::move(o));
        }
        Object& o = objects[it->second];
        for (const auto& t : p.pos)
            for (const int i : t) {
                const Vec3& v = m.positions[static_cast<size_t>(i)];
                o.lo.x = std::min(o.lo.x, v.x), o.lo.y = std::min(o.lo.y, v.y), o.lo.z = std::min(o.lo.z, v.z);
                o.hi.x = std::max(o.hi.x, v.x), o.hi.y = std::max(o.hi.y, v.y), o.hi.z = std::max(o.hi.z, v.z);
            }
    }
    auto volume = [](const Vec3& lo, const Vec3& hi) {
        return std::max(0.0, hi.x - lo.x) * std::max(0.0, hi.y - lo.y) * std::max(0.0, hi.z - lo.z);
    };
    // Flat objects (a mouth as one plane) get a little thickness, so that their boxes have a volume.
    for (Object& o : objects) {
        if (o.lo.x > o.hi.x) continue;
        const double pad = std::max({o.hi.x - o.lo.x, o.hi.y - o.lo.y, o.hi.z - o.lo.z, 1e-3}) * 1e-6;
        o.lo = Vec3{o.lo.x - pad, o.lo.y - pad, o.lo.z - pad};
        o.hi = Vec3{o.hi.x + pad, o.hi.y + pad, o.hi.z + pad};
    }
    // Same key, numbers in the name, and the boxes mostly the same (shared volume at least 60 % of
    // either): the higher numbers are variants of the lowest.
    std::vector<size_t> order(objects.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return objects[a].numbers < objects[b].numbers; });
    std::vector<std::string> gone;
    for (size_t oi = 0; oi < order.size(); ++oi) {
        Object& o = objects[order[oi]];
        if (o.numbers.empty() || o.dropped) continue;
        for (size_t pi = 0; pi < oi; ++pi) {
            const Object& k = objects[order[pi]];
            if (k.dropped || k.key != o.key || k.numbers.empty()) continue;
            const Vec3 lo{std::max(o.lo.x, k.lo.x), std::max(o.lo.y, k.lo.y), std::max(o.lo.z, k.lo.z)};
            const Vec3 hi{std::min(o.hi.x, k.hi.x), std::min(o.hi.y, k.hi.y), std::min(o.hi.z, k.hi.z)};
            const double shared = volume(lo, hi), a = volume(o.lo, o.hi), b = volume(k.lo, k.hi);
            if (a > 0 && b > 0 && shared >= 0.6 * a && shared >= 0.6 * b) {
                o.dropped = true;
                gone.push_back(o.name);
                break;
            }
        }
    }
    if (gone.empty()) return gone;
    std::vector<MeshPart> kept;
    for (MeshPart& p : m.parts)
        if (!objects[index[p.name]].dropped) kept.push_back(std::move(p));
    m.parts = std::move(kept);
    return gone;
}

fs::path find_image(const fs::path& model_file, const std::string& written) {
    std::string s = trimmed(written);
    if (s.rfind("file://", 0) == 0) {
        s.erase(0, 7);
        if (s.size() > 2 && s[0] == '/' && s[2] == ':') s.erase(0, 1);  // file:///C:/...
    }
    std::string d;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && std::isxdigit(static_cast<unsigned char>(s[i + 1])) && std::isxdigit(static_cast<unsigned char>(s[i + 2]))) {
            d += static_cast<char>(std::strtol(s.substr(i + 1, 2).c_str(), nullptr, 16));
            i += 2;
        } else {
            d += s[i] == '\\' ? '/' : s[i];
        }
    }
    if (d.empty()) return {};
    const fs::path given(std::u8string(d.begin(), d.end()));
    std::error_code ec;
    const fs::path dir = model_file.parent_path();
    const fs::path here = given.is_absolute() ? given : dir / given;
    if (fs::is_regular_file(here, ec)) return here;
    const fs::path alone = dir / given.filename();
    if (!given.filename().empty() && fs::is_regular_file(alone, ec)) return alone;
    return {};
}

void mesh_bounds(const Mesh& m, Vec3& lo, Vec3& hi) {
    lo = {1e300, 1e300, 1e300};
    hi = {-1e300, -1e300, -1e300};
    for (const MeshPart& p : m.parts)
        for (const auto& t : p.pos)
            for (const int i : t) {
                const Vec3& v = m.positions[static_cast<size_t>(i)];
                lo.x = std::min(lo.x, v.x), lo.y = std::min(lo.y, v.y), lo.z = std::min(lo.z, v.z);
                hi.x = std::max(hi.x, v.x), hi.y = std::max(hi.y, v.y), hi.z = std::max(hi.z, v.z);
            }
}

double mesh_volume(const Mesh& m) {
    double v = 0;
    for (const MeshPart& p : m.parts)
        for (const auto& t : p.pos) {
            const Vec3& a = m.positions[static_cast<size_t>(t[0])];
            const Vec3& b = m.positions[static_cast<size_t>(t[1])];
            const Vec3& c = m.positions[static_cast<size_t>(t[2])];
            v += a.x * (b.y * c.z - b.z * c.y) - a.y * (b.x * c.z - b.z * c.x) + a.z * (b.x * c.y - b.y * c.x);
        }
    return v / 6;
}

void smooth_normals(Mesh& m) {
    const double sign = mesh_volume(m) < 0 ? -1.0 : 1.0;
    std::vector<Vec3> sum(m.positions.size());
    for (const MeshPart& p : m.parts)
        for (const auto& t : p.pos) {
            const Vec3& a = m.positions[static_cast<size_t>(t[0])];
            const Vec3& b = m.positions[static_cast<size_t>(t[1])];
            const Vec3& c = m.positions[static_cast<size_t>(t[2])];
            const Vec3 u{b.x - a.x, b.y - a.y, b.z - a.z}, w{c.x - a.x, c.y - a.y, c.z - a.z};
            const Vec3 n{u.y * w.z - u.z * w.y, u.z * w.x - u.x * w.z, u.x * w.y - u.y * w.x};  // length: twice the area
            for (const int i : t) {
                Vec3& s = sum[static_cast<size_t>(i)];
                s.x += n.x, s.y += n.y, s.z += n.z;
            }
        }
    const size_t base = m.normals.size();
    for (Vec3 s : sum) {
        const double l = std::sqrt(s.x * s.x + s.y * s.y + s.z * s.z);
        if (l > 0) s.x *= sign / l, s.y *= sign / l, s.z *= sign / l;
        else s = {0, 1, 0};
        m.normals.push_back(s);
    }
    for (MeshPart& p : m.parts)
        for (size_t k = 0; k < p.pos.size(); ++k) {
            const bool have = p.nrm[k][0] >= 0 && p.nrm[k][1] >= 0 && p.nrm[k][2] >= 0;
            if (have) continue;
            for (int q = 0; q < 3; ++q) p.nrm[k][static_cast<size_t>(q)] = static_cast<int>(base) + p.pos[k][static_cast<size_t>(q)];
        }
}

}  // namespace assets
