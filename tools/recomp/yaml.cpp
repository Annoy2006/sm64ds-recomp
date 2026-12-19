#include "yaml.hpp"

#include "common.hpp"

#include <fstream>
#include <sstream>
#include <stdexcept>

namespace rc {

namespace {

struct Line {
    int indent;
    std::string text;  // without indentation and comment
    int number;
};

std::string strip_comment(const std::string& s) {
    char quote = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (quote) {
            if (c == quote) quote = 0;
        } else if (c == '\'' || c == '"') {
            quote = c;
        } else if (c == '#' && (i == 0 || s[i - 1] == ' ' || s[i - 1] == '\t')) {
            return s.substr(0, i);
        }
    }
    return s;
}

std::string rtrim(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.pop_back();
    return s;
}

class Parser {
public:
    Parser(std::vector<Line> lines, std::string file) : lines_(std::move(lines)), file_(std::move(file)) {}

    YamlNode parse() {
        if (lines_.empty()) return {};
        YamlNode n = block(lines_[0].indent);
        if (pos_ != lines_.size()) fail(lines_[pos_], "unexpected indentation");
        return n;
    }

private:
    [[noreturn]] void fail(const Line& l, const std::string& what) const {
        throw std::runtime_error(file_ + ":" + std::to_string(l.number) + ": " + what);
    }
    std::string where(const Line& l) const { return file_ + ":" + std::to_string(l.number); }

    static bool is_item(const std::string& t) { return t == "-" || t.rfind("- ", 0) == 0; }

    // Splits "key: value" at the first ": " (or a trailing ':') outside quotes.
    static bool split_key(const std::string& t, std::string& key, std::string& rest) {
        char quote = 0;
        for (size_t i = 0; i < t.size(); ++i) {
            const char c = t[i];
            if (quote) {
                if (c == quote) quote = 0;
            } else if (c == '\'' || c == '"') {
                quote = c;
            } else if (c == ':' && (i + 1 == t.size() || t[i + 1] == ' ')) {
                key = unquote(rtrim(t.substr(0, i)));
                rest = i + 1 < t.size() ? t.substr(i + 2) : "";
                while (!rest.empty() && rest.front() == ' ') rest.erase(rest.begin());
                return true;
            }
        }
        return false;
    }

    static std::string unquote(const std::string& s) {
        if (s.size() >= 2 && s.front() == '\'' && s.back() == '\'') {
            std::string out;
            for (size_t i = 1; i + 1 < s.size(); ++i) {
                out += s[i];
                if (s[i] == '\'' && s[i + 1] == '\'') ++i;
            }
            return out;
        }
        if (s.size() >= 2 && s.front() == '"' && s.back() == '"') {
            std::string out;
            for (size_t i = 1; i + 1 < s.size(); ++i) {
                if (s[i] == '\\' && i + 2 < s.size()) {
                    const char e = s[++i];
                    out += e == 'n' ? '\n' : e == 't' ? '\t' : e;
                } else {
                    out += s[i];
                }
            }
            return out;
        }
        return s;
    }

    YamlNode scalar(const std::string& text, const Line& l) {
        YamlNode n;
        n.context = where(l);
        if (text == "[]") {
            n.kind = YamlNode::Kind::List;
        } else if (text == "{}") {
            n.kind = YamlNode::Kind::Map;
        } else if (text == "~" || text == "null") {
            n.kind = YamlNode::Kind::Null;
        } else {
            if (text.front() == '[' || text.front() == '{' || text.front() == '&' || text.front() == '*' ||
                text.front() == '|' || text.front() == '>')
                fail(l, "unsupported YAML construct: " + text);
            n.kind = YamlNode::Kind::Scalar;
            n.scalar = unquote(text);
        }
        return n;
    }

    // Value after "key:" with nothing on the same line: a nested block or null.
    YamlNode nested(int parent_indent) {
        if (pos_ >= lines_.size()) return {};
        const Line& next = lines_[pos_];
        if (next.indent > parent_indent || (next.indent == parent_indent && is_item(next.text)))
            return block(next.indent);
        return {};
    }

    YamlNode block(int indent) {
        const Line& first = lines_[pos_];
        YamlNode n;
        n.context = where(first);
        if (is_item(first.text)) {
            n.kind = YamlNode::Kind::List;
            while (pos_ < lines_.size() && lines_[pos_].indent == indent && is_item(lines_[pos_].text)) {
                Line& l = lines_[pos_];
                const std::string rest = l.text.size() > 2 ? l.text.substr(2) : "";
                if (rest.empty()) {
                    ++pos_;
                    n.list.push_back(nested(indent));
                    continue;
                }
                // "- key: value" starts a map whose keys are aligned with "key".
                const int item_indent = indent + 2 + static_cast<int>(rest.find_first_not_of(' '));
                std::string key, value;
                if (split_key(rest, key, value)) {
                    l.indent = item_indent;
                    l.text = rest.substr(rest.find_first_not_of(' '));
                    n.list.push_back(block(item_indent));
                } else {
                    ++pos_;
                    n.list.push_back(scalar(rest, l));
                }
            }
            return n;
        }

        n.kind = YamlNode::Kind::Map;
        while (pos_ < lines_.size() && lines_[pos_].indent == indent && !is_item(lines_[pos_].text)) {
            const Line& l = lines_[pos_];
            std::string key, rest;
            if (!split_key(l.text, key, rest)) fail(l, "expected 'key: value'");
            ++pos_;
            n.map.push_back(rest.empty() ? nested(indent) : scalar(rest, l));
            n.map.back().key = key;
            if (n.map.back().context.empty()) n.map.back().context = where(l);
        }
        if (pos_ < lines_.size() && lines_[pos_].indent > indent) fail(lines_[pos_], "unexpected indentation");
        return n;
    }

    std::vector<Line> lines_;
    std::string file_;
    size_t pos_ = 0;
};

}  // namespace

const YamlNode* YamlNode::find(const std::string& key) const {
    if (kind != Kind::Map) return nullptr;
    for (const YamlNode& v : map)
        if (v.key == key) return &v;
    return nullptr;
}

const YamlNode& YamlNode::at(const std::string& key) const {
    const YamlNode* n = find(key);
    if (!n) throw std::runtime_error(context + ": missing key '" + key + "'");
    return *n;
}

const std::string& YamlNode::str() const {
    if (kind != Kind::Scalar) throw std::runtime_error(context + ": expected a value");
    return scalar;
}

uint32_t YamlNode::u32() const {
    const std::string& s = str();
    try {
        size_t used = 0;
        const unsigned long long v = std::stoull(s, &used, 0);
        if (used == s.size() && v <= 0xFFFFFFFFull) return static_cast<uint32_t>(v);
    } catch (const std::exception&) {
    }
    throw std::runtime_error(context + ": expected a number, got '" + s + "'");
}

bool YamlNode::boolean() const {
    const std::string& s = str();
    if (s == "true") return true;
    if (s == "false") return false;
    throw std::runtime_error(context + ": expected true or false, got '" + s + "'");
}

YamlNode parse_yaml(const std::string& text, const std::string& file) {
    std::vector<Line> lines;
    std::istringstream in(text);
    std::string raw;
    int number = 0;
    while (std::getline(in, raw)) {
        ++number;
        if (raw.find('\t') != std::string::npos && raw.find_first_not_of(" \t") != std::string::npos &&
            raw.find('\t') < raw.find_first_not_of(" \t"))
            throw std::runtime_error(file + ":" + std::to_string(number) + ": tab in indentation");
        const std::string s = rtrim(strip_comment(raw));
        const size_t start = s.find_first_not_of(' ');
        if (start == std::string::npos || s == "---") continue;
        lines.push_back({static_cast<int>(start), s.substr(start), number});
    }
    return Parser(std::move(lines), file).parse();
}

YamlNode load_yaml(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("cannot open " + path_text(path));
    std::stringstream ss;
    ss << in.rdbuf();
    return parse_yaml(ss.str(), path_text(path));
}

}  // namespace rc
