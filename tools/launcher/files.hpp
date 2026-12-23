// File helpers of the launcher that std::filesystem gets wrong on Windows.
#pragma once

#include <filesystem>
#include <string>

namespace launcher {

// Puts a copy of `from` at `to`. Not std::filesystem::copy_file: with libc++ on Windows (llvm-mingw) it takes
// two different files for one if volume and file index look the same, and fails with "File exists"; with
// update_existing it also goes by the time of the file, not by its content.
// Nothing happens when `to` already holds the same bytes. Otherwise the bytes go to `to` + ".new", which then
// replaces `to`. If that fails (Windows: a game still running from `to`'s folder holds it) and `to` is a file,
// it stays as it is: the return value says so, for the user. Throws std::runtime_error when `from` cannot be
// read or `to` cannot be written at all.
enum class Placed { Same, Written, KeptOld };
Placed place_copy(const std::filesystem::path& from, const std::filesystem::path& to);

}  // namespace launcher
