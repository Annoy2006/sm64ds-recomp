// What the launcher needs from the operating system: a file dialog, running a program with its output
// going to a log file, and where the launcher itself lives. Windows: platform_win.cpp, others:
// platform_posix.cpp (used for the tests; there the file dialog asks on the console).
#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace launcher {

// Prepares the console (UTF-8 output on Windows).
void init_console();

// Command-line arguments as UTF-8.
std::vector<std::string> utf8_args(int argc, char** argv);

std::filesystem::path path_from_utf8(const std::string& s);

// Directory of the running executable.
std::filesystem::path executable_dir();

// Asks for a file. `filter_name` and `pattern` (e.g. "*.nds") describe the selectable files.
std::optional<std::filesystem::path> choose_file(const std::string& title, const std::string& filter_name,
                                                 const std::string& pattern);

// Runs `exe` with `args` and waits; stdout and stderr are appended to `log`. Returns the exit code, or
// -1 if the program could not be started.
int run_process(const std::filesystem::path& exe, const std::vector<std::filesystem::path>& args,
                const std::filesystem::path& log);

// Like run_process, with the output on the console (a download's progress bar).
int run_process_console(const std::filesystem::path& exe, const std::vector<std::filesystem::path>& args);

// A program of the system: on Windows from the system folder (curl.exe, tar.exe, PowerShell), elsewhere
// from PATH. Empty if there is none.
std::filesystem::path find_program(const std::string& name);

// Asks a yes/no question (a message box on Windows, the console elsewhere).
bool confirm(const std::string& title, const std::string& text);

// Opens a text file in the system's editor (Windows), or does nothing.
void open_text_file(const std::filesystem::path& path);

}  // namespace launcher
