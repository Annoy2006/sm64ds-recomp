#include "config.hpp"

#include <filesystem>
#include <cctype>
#include <fstream>
#include <sstream>

#include "yaml.hpp"

namespace fs = std::filesystem;

namespace rc {

namespace {

uint32_t parse_number(const std::string& s, const std::string& context) {
    try {
        size_t used = 0;
        const unsigned long long v = std::stoull(s, &used, 0);
        if (used != s.size() || v > 0xFFFFFFFFull) throw std::invalid_argument(s);
        return static_cast<uint32_t>(v);
    } catch (const std::exception&) {
        throw std::runtime_error("bad number '" + s + "' in " + context);
    }
}

std::string strip_line_comment(const std::string& line) {
    const size_t p = line.find("//");
    return p == std::string::npos ? line : line.substr(0, p);
}

// "function(arm,size=0x30)" -> ("function", {"arm", "size=0x30"})
bool split_kind(const std::string& kind, std::string& head, std::vector<std::string>& options) {
    const size_t open = kind.find('(');
    head = kind.substr(0, open);
    options.clear();
    if (open == std::string::npos) return true;
    if (kind.back() != ')') return false;
    std::istringstream in(kind.substr(open + 1, kind.size() - open - 2));
    std::string o;
    while (std::getline(in, o, ',')) options.push_back(o);
    return true;
}

fs::path path_join(const fs::path& dir, const std::string& rel) {
    return (dir / fs::path(std::u8string(rel.begin(), rel.end()))).lexically_normal();
}

}  // namespace

std::string vtable_class(const std::string& symbol) {
    if (symbol.rfind("_ZTV", 0) != 0) return {};
    size_t i = 4;
    const bool nested = i < symbol.size() && symbol[i] == 'N';
    if (nested) ++i;
    std::string out;
    while (i < symbol.size() && std::isdigit(static_cast<unsigned char>(symbol[i]))) {
        size_t len = 0;
        while (i < symbol.size() && std::isdigit(static_cast<unsigned char>(symbol[i]))) len = len * 10 + (symbol[i++] - '0');
        if (len == 0 || i + len > symbol.size()) return {};
        if (!out.empty()) out += "::";
        out += symbol.substr(i, len);
        i += len;
        if (!nested) break;
    }
    if (nested) {
        if (i >= symbol.size() || symbol[i] != 'E') return {};
        ++i;
    }
    return i == symbol.size() ? out : std::string{};
}

SymbolFile read_dsd_symbols(const fs::path& path, const std::string& module) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("cannot open " + path_text(path));

    SymbolFile out;
    std::string line;
    int line_no = 0;
    while (std::getline(in, line)) {
        ++line_no;
        std::istringstream tokens(strip_line_comment(line));
        std::string name, tok, kind, addr;
        if (!(tokens >> name)) continue;
        while (tokens >> tok) {
            if (tok.rfind("kind:", 0) == 0) kind = tok.substr(5);
            else if (tok.rfind("addr:", 0) == 0) addr = tok.substr(5);
        }
        const std::string context = path_text(path) + ":" + std::to_string(line_no);
        std::string head;
        std::vector<std::string> options;
        if (!split_kind(kind, head, options)) throw std::runtime_error("bad kind in " + context);
        if (head == "data") {
            if (const std::string cls = vtable_class(name); !cls.empty() && !addr.empty())
                out.vtables.emplace(parse_number(addr, context), cls);
            continue;
        }
        if (head != "function" && head != "label") continue;
        if (addr.empty()) throw std::runtime_error("symbol without address in " + context);

        bool thumb = false, have_mode = false, have_size = false;
        uint32_t size = 0;
        for (const std::string& o : options) {
            if (o == "arm" || o == "thumb") {
                thumb = o == "thumb";
                have_mode = true;
            } else if (o.rfind("size=", 0) == 0) {
                size = parse_number(o.substr(5), context);
                have_size = true;
            }
        }
        if (!have_mode) throw std::runtime_error("symbol without arm/thumb mode in " + context);
        if (head == "label") {
            out.labels.push_back({name, parse_number(addr, context), thumb});
            continue;
        }
        if (!have_size) throw std::runtime_error("function without size in " + context);
        Function f;
        f.name = name;
        f.module = module;
        f.addr = parse_number(addr, context);
        f.size = size;
        f.thumb = thumb;
        out.functions.push_back(std::move(f));
    }
    return out;
}

std::vector<Reloc> read_dsd_relocs(const fs::path& path) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("cannot open " + path_text(path));
    std::vector<Reloc> out;
    std::string line;
    int line_no = 0;
    while (std::getline(in, line)) {
        ++line_no;
        std::istringstream tokens(strip_line_comment(line));
        std::string tok, from, to, module;
        Reloc r;
        while (tokens >> tok) {
            if (tok.rfind("from:", 0) == 0) from = tok.substr(5);
            else if (tok.rfind("to:", 0) == 0) to = tok.substr(3);
            else if (tok.rfind("kind:", 0) == 0) r.kind = tok.substr(5);
            else if (tok.rfind("module:", 0) == 0) module = tok.substr(7);
        }
        if (from.empty() && to.empty() && module.empty()) continue;
        // A constant the linker fills in (e.g. link_time_const(ARM9_CTOR_START)): no target, not needed here.
        if (r.kind.rfind("link_time_const", 0) == 0) continue;
        const std::string context = path_text(path) + ":" + std::to_string(line_no);
        if (from.empty() || to.empty() || module.empty()) throw std::runtime_error("incomplete relocation in " + context);
        r.from = parse_number(from, context);
        r.to = parse_number(to, context);

        std::string head;
        std::vector<std::string> ids;
        if (!split_kind(module, head, ids)) throw std::runtime_error("bad module in " + context);
        if (head == "none") r.dest = Reloc::Dest::None;
        else if (head == "main") r.dest = Reloc::Dest::Main;
        else if (head == "itcm") r.dest = Reloc::Dest::Itcm;
        else if (head == "dtcm") r.dest = Reloc::Dest::Dtcm;
        else if (head == "overlay" || head == "overlays") {
            r.dest = head == "overlay" ? Reloc::Dest::Overlay : Reloc::Dest::Overlays;
            for (const std::string& id : ids) r.overlays.push_back(static_cast<int>(parse_number(id, context)));
            if (r.overlays.empty()) throw std::runtime_error("overlay relocation without id in " + context);
        } else {
            r.dest = Reloc::Dest::Other;  // e.g. autoload(N)
        }
        out.push_back(std::move(r));
    }
    return out;
}

std::vector<ModuleSpec> read_dsd_project(const fs::path& config_path, const fs::path& rom_config) {
    const fs::path config_dir = config_path.parent_path();
    const YamlNode config = load_yaml(config_path);

    // ROM layout (ds-rom): binaries and load addresses.
    const fs::path rom_config_path =
        rom_config.empty() ? path_join(config_dir, config.at("rom_config").str()) : rom_config;
    const fs::path rom_dir = rom_config_path.parent_path();
    const YamlNode rom = load_yaml(rom_config_path);

    auto spec_from = [&](const YamlNode& m, ModuleKind kind) {
        ModuleSpec s;
        s.name = m.at("name").str();
        s.kind = kind;
        s.symbols = path_join(config_dir, m.at("symbols").str());
        s.relocs = path_join(config_dir, m.at("relocations").str());
        return s;
    };

    std::vector<ModuleSpec> out;
    ModuleSpec main = spec_from(config.at("main_module"), ModuleKind::Main);
    main.binary = path_join(rom_dir, rom.at("arm9_bin").str());
    main.base = load_yaml(path_join(rom_dir, rom.at("arm9_config").str())).at("base_address").u32();
    out.push_back(main);

    if (const YamlNode* autoloads = config.find("autoloads"); autoloads && !autoloads->is_null()) {
        for (const YamlNode& a : autoloads->list) {
            const std::string kind = a.at("kind").str();
            if (kind != "Itcm" && kind != "Dtcm") continue;  // unknown autoloads: not supported yet
            ModuleSpec s = spec_from(a, kind == "Itcm" ? ModuleKind::Itcm : ModuleKind::Dtcm);
            const YamlNode& files = rom.at(kind == "Itcm" ? "itcm" : "dtcm");
            s.binary = path_join(rom_dir, files.at("bin").str());
            s.base = load_yaml(path_join(rom_dir, files.at("config").str())).at("base_address").u32();
            out.push_back(s);
        }
    }

    if (const YamlNode* overlays = config.find("overlays"); overlays && !overlays->is_null() && !overlays->list.empty()) {
        const fs::path table_path = path_join(rom_dir, rom.at("arm9_overlays").str());
        const fs::path table_dir = table_path.parent_path();
        const YamlNode table = load_yaml(table_path);
        for (const YamlNode& o : overlays->list) {
            ModuleSpec s = spec_from(o, ModuleKind::Overlay);
            s.overlay_id = static_cast<int>(o.at("id").u32());
            bool found = false;
            for (const YamlNode& t : table.at("overlays").list) {
                if (static_cast<int>(t.at("id").u32()) != s.overlay_id) continue;
                s.base = t.at("base_address").u32();
                s.binary = path_join(table_dir, t.at("file_name").str());
                found = true;
                break;
            }
            if (!found)
                throw std::runtime_error(path_text(table_path) + ": no overlay with id " + std::to_string(s.overlay_id));
            out.push_back(s);
        }
    }
    return out;
}

Module load_module(const ModuleSpec& spec) {
    Module m;
    m.name = spec.name;
    m.kind = spec.kind;
    m.overlay_id = spec.overlay_id;
    m.base = spec.base;
    m.bytes = read_file(spec.binary);
    SymbolFile symbols = read_dsd_symbols(spec.symbols, spec.name);
    for (Function& f : symbols.functions) {
        const uint32_t a = f.addr;
        m.functions.emplace(a, std::move(f));  // the first symbol at an address wins
    }
    for (const Label& l : symbols.labels)
        if (Function* f = m.function_containing(l.addr); f && l.addr != f->addr) f->extra_entries.insert(l.addr);
    for (const auto& [addr, cls] : symbols.vtables)
        if (m.contains(addr, 8)) m.vtables.emplace(addr, cls);
    if (!spec.relocs.empty() && fs::exists(spec.relocs))
        for (Reloc& r : read_dsd_relocs(spec.relocs)) {
            const uint32_t from = r.from;
            m.relocs.emplace(from, std::move(r));
        }
    return m;
}

std::vector<Override> read_overrides(const fs::path& path) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("cannot open " + path_text(path));
    std::vector<Override> out;
    std::string line;
    int line_no = 0;
    while (std::getline(in, line)) {
        ++line_no;
        if (const size_t hash = line.find('#'); hash != std::string::npos) line.erase(hash);
        std::istringstream tokens(line);
        std::string target, eq, replacement, extra;
        if (!(tokens >> target)) continue;
        const size_t colon = target.find(':');
        const std::string where = path_text(path) + ":" + std::to_string(line_no);
        if (!(tokens >> eq >> replacement) || eq != "=" || colon == std::string::npos)
            throw std::runtime_error(where + ": expected module:function = name");
        Override::Kind kind = Override::Kind::Replace;
        if (replacement == "hook" || replacement == "after") {
            kind = replacement == "hook" ? Override::Kind::Hook : Override::Kind::After;
            if (!(tokens >> replacement))
                throw std::runtime_error(where + ": expected module:function = " + (kind == Override::Kind::Hook ? "hook" : "after") +
                                         " name");
        }
        if (tokens >> extra) throw std::runtime_error(where + ": unexpected " + extra);
        out.push_back({target.substr(0, colon), target.substr(colon + 1), replacement, kind});
    }
    return out;
}

std::vector<std::string> apply_overrides(Program& program, const std::vector<Override>& overrides) {
    std::vector<std::string> missing;
    for (const Override& o : overrides) {
        bool found = false;
        for (Module& m : program.modules) {
            if (m.name != o.module) continue;
            for (auto& [addr, f] : m.functions) {
                const bool by_addr = o.function.rfind("0x", 0) == 0 && std::stoul(o.function, nullptr, 16) == addr;
                if (by_addr || f.name == o.function) {
                    (o.kind == Override::Kind::Hook ? f.hook_fn : o.kind == Override::Kind::After ? f.after_fn
                                                                                                    : f.override_fn) =
                        o.replacement;
                    found = true;
                }
            }
        }
        if (!found) missing.push_back(o.module + ":" + o.function);
    }
    return missing;
}

std::vector<LearnedEntry> read_learned_entries(const fs::path& path) {
    std::vector<LearnedEntry> out;
    std::ifstream in(path);
    if (!in) return out;
    std::string line;
    for (size_t number = 1; std::getline(in, line); ++number) {
        std::string note;
        if (const size_t hash = line.find('#'); hash != std::string::npos) {
            note = line.substr(hash + 1);
            line.resize(hash);
            const size_t start = note.find_first_not_of(' ');
            note = start == std::string::npos ? "" : note.substr(start);
        }
        std::istringstream words(line);
        LearnedEntry e;
        std::string addr, mode;
        if (!(words >> e.module)) continue;  // empty or comment
        if (!(words >> addr >> mode) || (mode != "arm" && mode != "thumb"))
            throw std::runtime_error(path_text(path) + ":" + std::to_string(number) + ": expected MODULE 0xADDR arm|thumb");
        e.addr = static_cast<uint32_t>(std::stoul(addr, nullptr, 16));
        e.thumb = mode == "thumb";
        e.note = note;
        out.push_back(e);
    }
    return out;
}

void write_learned_entries(const fs::path& path, const std::vector<LearnedEntry>& entries) {
    std::string text = "# Entry points the game program reported at run time (written by SM64DS-Recomp).\n";
    for (const LearnedEntry& e : entries)
        text += e.module + " 0x" + hex8(e.addr) + (e.thumb ? " thumb" : " arm") + (e.note.empty() ? "" : "  # " + e.note) + "\n";
    std::ofstream(path, std::ios::binary) << text;
}

std::vector<std::string> apply_learned_entries(Program& program, const std::vector<LearnedEntry>& entries) {
    std::vector<std::string> problems;
    for (const LearnedEntry& e : entries) {
        const std::string what = e.module + " 0x" + hex8(e.addr);
        Module* m = nullptr;
        for (Module& candidate : program.modules)
            if (candidate.name == e.module) m = &candidate;
        if (!m) {
            problems.push_back(what + ": no such module");
            continue;
        }
        if (!m->contains(e.addr, e.thumb ? 2 : 4) || (e.addr & (e.thumb ? 1u : 3u))) {
            problems.push_back(what + ": not an instruction address in the module");
            continue;
        }
        auto next = m->functions.upper_bound(e.addr);
        if (next != m->functions.begin()) {
            Function& f = std::prev(next)->second;
            if (f.contains(e.addr)) {
                if (f.thumb != e.thumb) problems.push_back(what + ": " + f.name + " is " + (f.thumb ? "Thumb" : "ARM") + " code");
                else if (e.addr != f.addr) f.extra_entries.insert(e.addr);
                continue;
            }
        }
        Function f;
        f.name = "func_" + hex8(e.addr);
        f.module = m->name;
        f.addr = e.addr;
        f.thumb = e.thumb;
        f.size = (next != m->functions.end() ? next->first : m->base + static_cast<uint32_t>(m->bytes.size())) - e.addr;
        m->functions.emplace(e.addr, f);
    }
    return problems;
}

std::vector<uint8_t> read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("cannot open " + path_text(path));
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

}  // namespace rc
