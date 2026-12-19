// A small reader for the block-style YAML that dsd and ds-rom write: nested maps, lists ("- "), plain or
// quoted scalars, comments, and the empty flow collections [] and {}. Nothing else (no anchors, no
// multi-line strings, no flow collections with content).
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace rc {

struct YamlNode {
    enum class Kind { Null, Scalar, Map, List };
    Kind kind = Kind::Null;
    std::string key;                // for entries of a map
    std::string scalar;
    std::vector<YamlNode> map;      // entries in file order, each with its key
    std::vector<YamlNode> list;
    std::string context;  // file:line, for error messages

    const YamlNode* find(const std::string& key) const;
    const YamlNode& at(const std::string& key) const;  // throws if missing
    const std::string& str() const;                     // throws unless scalar
    uint32_t u32() const;                               // decimal or 0x hex
    bool boolean() const;
    bool is_null() const { return kind == Kind::Null; }
};

YamlNode parse_yaml(const std::string& text, const std::string& file);
YamlNode load_yaml(const std::filesystem::path& path);

}  // namespace rc
