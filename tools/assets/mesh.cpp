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
    std::map<std::string, const Element*> ids;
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
        std::string ax = a->text;
        ax.erase(0, ax.find_first_not_of(" \t\r\n"));
        if (ax.rfind("Z_UP", 0) == 0) up.m[1][1] = 0, up.m[1][2] = 1, up.m[2][1] = -1, up.m[2][2] = 0;  // (x, z, -y)
        else if (ax.rfind("X_UP", 0) == 0) up.m[0][0] = 0, up.m[0][1] = -1, up.m[1][0] = 1, up.m[1][1] = 0;  // (-y, x, z)
    }
    // Every instanced geometry, with the transforms of the nodes above it.
    struct Instance {
        const Element* geometry;
        M44 m;
        std::map<std::string, std::string> materials;  // symbol -> material name
    };
    std::vector<Instance> instances;
    std::function<void(const Element*, const M44&)> walk = [&](const Element* node, const M44& parent) {
        const M44 m = parent * node_matrix(node);
        for (const auto& c : node->children) {
            if (c->name == "node") walk(c.get(), m);
            if (c->name == "instance_node") {
                const auto it = ids.find(url_id(c->attr("url")));
                if (it != ids.end()) walk(it->second, m);
            }
            if (c->name != "instance_geometry") continue;
            const auto it = ids.find(url_id(c->attr("url")));
            if (it == ids.end()) continue;
            Instance in{it->second, m, {}};
            std::vector<const Element*> bound;
            find_all(c.get(), "instance_material", bound);
            for (const Element* b : bound) {
                const auto mt = ids.find(url_id(b->attr("target")));
                std::string name = mt != ids.end() ? mt->second->attr("name") : "";
                if (name.empty()) name = url_id(b->attr("target"));
                in.materials[b->attr("symbol")] = name;
            }
            instances.push_back(std::move(in));
        }
    };
    std::vector<const Element*> scenes;
    find_all(collada, "visual_scene", scenes);
    for (const Element* sc : scenes)
        for (const Element* n : sc->all("node")) walk(n, up);
    if (instances.empty()) {  // no scene: every geometry as it is
        std::vector<const Element*> geos;
        find_all(collada, "geometry", geos);
        for (const Element* g : geos) instances.push_back({g, up, {}});
    }
    for (const Instance& in : instances) {
        const Element* mesh = in.geometry->child("mesh");
        if (!mesh) continue;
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
            // The values into the mesh (positions and normals through the node's transform).
            for (Input& x : inputs) {
                const int st = std::max(1, x.src.stride);
                const size_t count = x.src.values.size() / static_cast<size_t>(st);
                if (x.semantic == "POSITION") {
                    x.base = out.positions.size();
                    for (size_t k = 0; k < count; ++k) {
                        const Vec3 p{x.src.values[k * st], st > 1 ? x.src.values[k * st + 1] : 0, st > 2 ? x.src.values[k * st + 2] : 0};
                        out.positions.push_back(in.m.point(p));
                    }
                } else if (x.semantic == "NORMAL") {
                    x.base = out.normals.size();
                    for (size_t k = 0; k < count; ++k) {
                        Vec3 d = in.m.dir({x.src.values[k * st], st > 1 ? x.src.values[k * st + 1] : 0, st > 2 ? x.src.values[k * st + 2] : 0});
                        const double l = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
                        if (l > 0) d.x /= l, d.y /= l, d.z /= l;
                        out.normals.push_back(d);
                    }
                } else {
                    x.base = out.uvs.size();
                    for (size_t k = 0; k < count; ++k) out.uvs.push_back({x.src.values[k * st], st > 1 ? x.src.values[k * st + 1] : 0});
                }
            }
            MeshPart part;
            const std::string symbol = prim->attr("material");
            const auto mt = in.materials.find(symbol);
            part.material = mt != in.materials.end() ? mt->second : symbol;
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
            for (const std::vector<int>& poly : polys) {
                const size_t corners = poly.size() / static_cast<size_t>(stride);
                for (size_t c = 2; c < corners; ++c) {
                    std::array<int, 3> P{-1, -1, -1}, U{-1, -1, -1}, N{-1, -1, -1};
                    const size_t corner[3] = {0, c - 1, c};
                    bool ok = true;
                    for (int q = 0; q < 3; ++q)
                        for (const Input& x : inputs) {
                            const int v = poly[corner[q] * static_cast<size_t>(stride) + static_cast<size_t>(x.offset)];
                            const int st = std::max(1, x.src.stride);
                            const int count = static_cast<int>(x.src.values.size() / static_cast<size_t>(st));
                            if (v < 0 || v >= count) {
                                if (x.semantic == "POSITION") ok = false;
                                continue;
                            }
                            const int at = static_cast<int>(x.base) + v;
                            if (x.semantic == "POSITION") P[q] = at;
                            else if (x.semantic == "NORMAL") N[q] = at;
                            else U[q] = at;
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
    if (out.parts.empty()) {
        error = toollang::tr("no triangles in the file", "keine Dreiecke in der Datei");
        return false;
    }
    return true;
}

bool parse_obj(const std::string& text, Mesh& out, std::string& error) {
    out = Mesh{};
    std::istringstream in(text);
    std::string line, material = "default";
    std::map<std::string, size_t> part_of;
    auto part = [&]() -> MeshPart& {
        const auto it = part_of.find(material);
        if (it != part_of.end()) return out.parts[it->second];
        part_of[material] = out.parts.size();
        out.parts.push_back({material, {}, {}, {}});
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
    if (ext == ".obj") return parse_obj(text, out, error);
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
