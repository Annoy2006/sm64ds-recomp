#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <iostream>

#include "platform.hpp"

namespace fs = std::filesystem;

namespace launcher {

void init_console() {}

std::vector<std::string> utf8_args(int argc, char** argv) { return std::vector<std::string>(argv, argv + argc); }

fs::path path_from_utf8(const std::string& s) { return fs::path(s); }

fs::path executable_dir() {
    std::error_code ec;
    const fs::path self = fs::read_symlink("/proc/self/exe", ec);
    return ec ? fs::current_path() : self.parent_path();
}

// No dialog outside Windows: ask on the console.
std::optional<fs::path> choose_file(const std::string& title, const std::string&, const std::string& pattern) {
    std::cout << title << " (" << pattern << "), Pfad eingeben: " << std::flush;
    std::string line;
    if (!std::getline(std::cin, line) || line.empty()) return std::nullopt;
    return fs::path(line);
}

int run_process(const fs::path& exe, const std::vector<fs::path>& args, const fs::path& log) {
    const int out = open(log.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (out < 0) return -1;
    const pid_t pid = fork();
    if (pid < 0) {
        close(out);
        return -1;
    }
    if (pid == 0) {
        const int in = open("/dev/null", O_RDONLY);
        if (in >= 0) dup2(in, 0);
        dup2(out, 1);
        dup2(out, 2);
        std::vector<std::string> storage{exe.string()};
        for (const fs::path& a : args) storage.push_back(a.string());
        std::vector<char*> argv;
        for (std::string& s : storage) argv.push_back(s.data());
        argv.push_back(nullptr);
        execv(exe.c_str(), argv.data());
        _exit(127);
    }
    close(out);
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) return -1;
    if (WIFEXITED(status)) return WEXITSTATUS(status) == 127 ? -1 : WEXITSTATUS(status);
    return -1;
}

int run_process_console(const fs::path& exe, const std::vector<fs::path>& args) {
    const pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        std::vector<std::string> storage{exe.string()};
        for (const fs::path& a : args) storage.push_back(a.string());
        std::vector<char*> argv;
        for (std::string& s : storage) argv.push_back(s.data());
        argv.push_back(nullptr);
        execv(exe.c_str(), argv.data());
        _exit(127);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) return -1;
    if (WIFEXITED(status)) return WEXITSTATUS(status) == 127 ? -1 : WEXITSTATUS(status);
    return -1;
}

fs::path find_program(const std::string& wanted) {
    // Windows names ("curl.exe") mean the same program here.
    std::string name = wanted;
    if (name.size() > 4 && name.compare(name.size() - 4, 4, ".exe") == 0) name.resize(name.size() - 4);
    if (name.find('/') != std::string::npos) return fs::exists(name) ? fs::path(name) : fs::path();
    const char* path = std::getenv("PATH");
    std::string dirs = path ? path : "/usr/bin:/bin";
    size_t start = 0;
    while (start <= dirs.size()) {
        const size_t end = std::min(dirs.find(':', start), dirs.size());
        const fs::path candidate = fs::path(dirs.substr(start, end - start)) / name;
        if (access(candidate.c_str(), X_OK) == 0) return candidate;
        start = end + 1;
    }
    return {};
}

bool confirm(const std::string& title, const std::string& text) {
    std::cout << title << "\n" << text << " [j/n] " << std::flush;
    std::string line;
    return std::getline(std::cin, line) && !line.empty() && (line[0] == 'j' || line[0] == 'J' || line[0] == 'y');
}

void open_text_file(const fs::path&) {}

}  // namespace launcher
