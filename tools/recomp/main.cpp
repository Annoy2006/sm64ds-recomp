// recomp: translates the ARM9 code of a DS game into C++.
//
//   recomp --project config/arm9/config.yaml [--rom-config extract/config.yaml] --out gen/
//       every module of a dsd project: main binary, ITCM, DTCM and all overlays, with relocations;
//       --rom-config replaces the config's rom_config path
//
//   recomp --module NAME --binary FILE --base ADDR --symbols FILE [--relocs FILE] --out DIR
//       a single module (used by the tests)
//
// Common options: --chunk N (functions per generated file, default 200), --overrides FILE (functions the
// runtime replaces, config/overrides.txt), --entries FILE (entry points learned at run time, see
// rc::LearnedEntry)

#include <cctype>
#include <filesystem>
#include <iostream>

#include "config.hpp"
#include "program.hpp"

namespace {

struct Options {
    std::string project, rom_config, overrides, entries;
    rc::ModuleSpec single;
    bool have_base = false;
    std::string out;
    size_t chunk = 200;
};

[[noreturn]] void usage(const std::string& error) {
    std::cerr << "recomp: " << error << "\n"
              << "usage: recomp --project CONFIG.yaml [--rom-config FILE] --out DIR [--chunk N]\n"
              << "       recomp --module NAME --binary FILE --base ADDR --symbols FILE [--relocs FILE] --out DIR\n";
    std::exit(2);
}

Options parse(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto value = [&]() -> std::string {
            if (i + 1 >= argc) usage("missing value for " + a);
            return argv[++i];
        };
        if (a == "--project") o.project = value();
        else if (a == "--rom-config") o.rom_config = value();
        else if (a == "--overrides") o.overrides = value();
        else if (a == "--entries") o.entries = value();
        else if (a == "--module") o.single.name = value();
        else if (a == "--binary") o.single.binary = value();
        else if (a == "--symbols") o.single.symbols = value();
        else if (a == "--relocs") o.single.relocs = value();
        else if (a == "--out") o.out = value();
        else if (a == "--base") {
            o.single.base = static_cast<uint32_t>(std::stoul(value(), nullptr, 0));
            o.have_base = true;
        } else if (a == "--chunk") o.chunk = std::max<size_t>(1, std::stoul(value()));
        else usage("unknown option " + a);
    }
    if (o.out.empty()) usage("--out is required");
    if (o.project.empty() == o.single.name.empty()) usage("give either --project or --module");
    if (!o.single.name.empty() && (o.single.binary.empty() || o.single.symbols.empty() || !o.have_base))
        usage("--module needs --binary, --base and --symbols");
    return o;
}

void check_name(const std::string& name) {
    bool ok = !name.empty() && !std::isdigit(static_cast<unsigned char>(name[0]));
    for (char c : name) ok &= std::isalnum(static_cast<unsigned char>(c)) || c == '_';
    if (!ok) throw std::runtime_error("module name '" + name + "' is not a valid C++ identifier");
}

}  // namespace

int main(int argc, char** argv) try {
    const Options opt = parse(argc, argv);

    const std::vector<rc::ModuleSpec> specs =
        opt.project.empty() ? std::vector<rc::ModuleSpec>{opt.single} : rc::read_dsd_project(opt.project, opt.rom_config);
    rc::Program program;
    for (const rc::ModuleSpec& spec : specs) {
        check_name(spec.name);
        program.modules.push_back(rc::load_module(spec));
    }

    if (!opt.overrides.empty())
        for (const std::string& m : rc::apply_overrides(program, rc::read_overrides(opt.overrides)))
            std::cerr << "recomp: override target not found: " << m << "\n";
    if (!opt.entries.empty())
        for (const std::string& p : rc::apply_learned_entries(program, rc::read_learned_entries(opt.entries)))
            std::cerr << "recomp: learned entry not used: " << p << "\n";
    const size_t extra = rc::find_extra_entries(program);

    std::vector<std::string> files;
    rc::EmitStats total;
    for (const rc::Module& m : program.modules) {
        const rc::EmitStats s = rc::emit_module(program, m, opt.out, opt.chunk, files);
        total.functions += s.functions;
        total.entries += s.entries;
        total.instructions += s.instructions;
        total.files += s.files;
        total.unresolved_tables += s.unresolved_tables;
        total.undefined += s.undefined;
        total.dynamic_calls += s.dynamic_calls;
        total.failed += s.failed;
        for (const std::string& e : s.errors) std::cerr << "  not translated: " << m.name << ": " << e << "\n";
        if (program.modules.size() > 1 && (s.unresolved_tables || s.undefined))
            std::cout << "  " << m.name << ": " << s.unresolved_tables << " unresolved computed jumps, " << s.undefined
                      << " untranslatable instructions\n";
    }
    rc::emit_program_files(program, opt.out, files);

    std::cout << program.modules.size() << (program.modules.size() == 1 ? " module, " : " modules, ")
              << total.functions << " functions, " << extra << " extra entries, " << total.instructions
              << " instructions, " << files.size() << " files";
    if (total.unresolved_tables) std::cout << ", " << total.unresolved_tables << " with unresolved computed jumps";
    if (total.undefined) std::cout << ", " << total.undefined << " untranslatable instructions";
    if (total.dynamic_calls) std::cout << ", " << total.dynamic_calls << " calls to unknown addresses";
    if (total.failed) std::cout << ", " << total.failed << " functions NOT translated";
    std::cout << "\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << "recomp: " << e.what() << "\n";
    return 1;
}
