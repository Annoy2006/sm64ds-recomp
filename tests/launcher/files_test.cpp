// place_copy (tools/launcher/files.hpp): a new file, the same bytes (left alone), other bytes (replaced, also
// when the target is newer than the source), a target that cannot be replaced, a source that is missing.
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>

#include "files.hpp"

namespace fs = std::filesystem;
using launcher::Placed;
using launcher::place_copy;

namespace {

int failures = 0;

void check(bool good, const char* what) {
    if (!good) {
        std::printf("FEHLER: %s\n", what);
        ++failures;
    }
}

void put(const fs::path& p, const std::string& s) { std::ofstream(p, std::ios::binary) << s; }

std::string get(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), {});
}

}  // namespace

int main(int argc, char** argv) {
    const fs::path dir = argc > 1 ? fs::path(argv[1]) : fs::temp_directory_path() / "launcher-files-test";
    fs::remove_all(dir);
    fs::create_directories(dir / "sdl3" / "bin");
    fs::create_directories(dir / "build");
    const fs::path from = dir / "sdl3" / "bin" / "SDL3.dll", to = dir / "build" / "SDL3.dll";
    put(from, std::string("MZ\0new library", 15));

    check(place_copy(from, to) == Placed::Written, "a new file is written");
    check(get(to) == get(from), "the new file has the bytes");

    // The same bytes: left alone (its time stays).
    const auto before = fs::last_write_time(to) - std::chrono::hours(1);
    fs::last_write_time(to, before);
    check(place_copy(from, to) == Placed::Same, "the same bytes are left alone");
    check(fs::last_write_time(to) == before, "the file with the same bytes is not touched");

    // Other bytes, and the target newer than the source (update_existing would keep it): replaced.
    put(to, "an older library from another version");
    fs::last_write_time(from, fs::last_write_time(to) - std::chrono::hours(24));
    check(place_copy(from, to) == Placed::Written, "other bytes are replaced, even when newer");
    check(get(to) == get(from), "the replaced file has the bytes");
    check(!fs::exists(to.string() + ".new"), "no .new file stays behind");

    // A target that cannot be replaced (here a folder that is not empty): an error, no .new file left.
    const fs::path blocked = dir / "build" / "blocked.dll";
    fs::create_directories(blocked / "inside");
    bool threw = false;
    try {
        place_copy(from, blocked);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    check(threw, "a target that is a folder is an error");
    check(!fs::exists(blocked.string() + ".new"), "no .new file stays behind after an error");

    // A missing source: an error.
    threw = false;
    try {
        place_copy(dir / "missing.dll", dir / "build" / "x.dll");
    } catch (const std::runtime_error&) {
        threw = true;
    }
    check(threw, "a missing source is an error");

    fs::remove_all(dir);
    if (failures == 0) std::printf("files_test: ok\n");
    return failures == 0 ? 0 : 1;
}
