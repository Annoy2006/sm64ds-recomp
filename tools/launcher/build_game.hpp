// Building the game program on the user's machine: the C++ compiler (llvm-mingw on Windows, downloaded
// once and checked against a pinned SHA-256), then the runtime sources and the generated code compiled in
// parallel (unchanged files are reused) and linked; and a test run of the result.
#pragma once

#include <filesystem>
#include <functional>
#include <optional>
#include <string>

namespace launcher {

using Say = std::function<void(const std::string&)>;

struct Toolchain {
    std::filesystem::path cxx;  // compiler driver
    bool windows = false;       // targets Windows (static link, .exe)
};

// The pinned llvm-mingw release (github.com/mstorsjo/llvm-mingw).
struct ToolchainRelease {
    const char* name;
    const char* url;
    const char* sha256;
    unsigned long long size;
};
extern const ToolchainRelease kLlvmMingw;

// Downloads the llvm-mingw zip from `url` (normally kLlvmMingw.url), checks its size and SHA-256 and
// unpacks it to tools_dir/<name>, which it returns. Throws std::runtime_error on failure.
std::filesystem::path fetch_llvm_mingw(const Say& say, const std::filesystem::path& tools_dir, const std::string& url);

// `cxx_override`: use this compiler. Otherwise on Windows the llvm-mingw in `tools_dir` (downloaded and
// unpacked if missing, after asking unless `assume_yes`), elsewhere clang++ or c++ from PATH.
Toolchain ensure_toolchain(const Say& say, const std::filesystem::path& tools_dir, bool assume_yes,
                           const std::optional<std::filesystem::path>& cxx_override);

struct BuildResult {
    std::filesystem::path exe;
    size_t compiled = 0, reused = 0;
    bool linked = false;
};

// Compiles runtime_dir/src/*.cpp and gen_dir/*.cpp into build_dir/obj and links build_dir/SM64DS-Game.
// `sdl_dir`: SDL3 for the window (include/SDL3, lib with libSDL3.dll.a or libSDL3.so, bin/SDL3.dll, which
// is copied next to the game); empty or missing: a game without a window.
BuildResult build_game(const Say& say, const Toolchain& tc, const std::filesystem::path& runtime_dir,
                       const std::filesystem::path& gen_dir, const std::filesystem::path& build_dir,
                       const std::filesystem::path& logs, const std::filesystem::path& sdl_dir = {});

}  // namespace launcher
