#include "config.hpp"

#include <fstream>
#include <sstream>

namespace rc {

namespace {

uint32_t parse_number(const std::string& s, const std::string& context) {
    try {
        size_t used = 0;
        const unsigned long v = std::stoul(s, &used, 0);
        if (used != s.size() || v > 0xFFFFFFFFul) throw std::invalid_argument(s);
        return static_cast<uint32_t>(v);
    } catch (const std::exception&) {
        throw std::runtime_error("bad number '" + s + "' in " + context);
    }
}

}  // namespace

std::vector<Function> read_dsd_functions(const std::string& path, const std::string& module) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("cannot open " + path);

    std::vector<Function> out;
    std::string line;
    int line_no = 0;
    while (std::getline(in, line)) {
        ++line_no;
        std::istringstream tokens(line);
        std::string name, tok, kind, addr;
        if (!(tokens >> name)) continue;
        while (tokens >> tok) {
            if (tok.rfind("kind:", 0) == 0) kind = tok.substr(5);
            else if (tok.rfind("addr:", 0) == 0) addr = tok.substr(5);
        }
        if (kind.rfind("function(", 0) != 0) continue;

        const std::string context = path + ":" + std::to_string(line_no);
        if (kind.back() != ')' || addr.empty()) throw std::runtime_error("bad function line in " + context);

        Function f;
        f.name = name;
        f.module = module;
        f.addr = parse_number(addr, context);
        // Attributes: mode first, then key=value pairs or flags such as "unknown".
        std::istringstream attrs(kind.substr(9, kind.size() - 10));
        std::string attr;
        bool have_mode = false, have_size = false;
        while (std::getline(attrs, attr, ',')) {
            if (attr == "arm" || attr == "thumb") {
                f.thumb = attr == "thumb";
                have_mode = true;
            } else if (attr.rfind("size=", 0) == 0) {
                f.size = parse_number(attr.substr(5), context);
                have_size = true;
            }
        }
        if (!have_mode || !have_size) throw std::runtime_error("function without mode or size in " + context);
        f.cname = function_cname(module, f.addr);
        out.push_back(std::move(f));
    }
    return out;
}

std::vector<uint8_t> read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("cannot open " + path);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

}  // namespace rc
