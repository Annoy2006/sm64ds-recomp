#include "threads.hpp"

#include <algorithm>
#include <array>
#include <string>
#include <vector>

#include "coroutine.hpp"
#include "hw.hpp"
#include "log.hpp"
#include "recomp/dispatch.hpp"
#include "runtime.hpp"

namespace ds {

namespace {

constexpr uint32_t kTokenBase = 0xFFFE0000u;  // below the BIOS: never an address of game code
constexpr uint32_t kTokenStep = 16;
constexpr size_t kStackSize = size_t{4} << 20;

// NitroSDK OSContext (ARM9): cpsr, r0-r12, sp, lr, pc_plus4, sp_svc, then the divider/sqrt context.
constexpr uint32_t kCtxCpsr = 0x00, kCtxR0 = 0x04, kCtxSp = 0x38, kCtxLr = 0x3C, kCtxPcPlus4 = 0x40,
                   kCtxSpSvc = 0x44, kCtxCp = 0x48;

struct GameThread {
    Coroutine* coroutine;
    uint32_t start_pc = 0, sp = 0;
    uint64_t runs = 0;
    std::array<recomp::TraceEntry, 12> last{};
    uint32_t last_count = 0;
};

std::vector<GameThread> threads;
size_t current = 0;
recomp::Cpu* thread_cpu = nullptr;  // for the outgoing thread's stack pointer
std::string pending_fatal;  // an error in another coroutine, rethrown where the first thread continues

uint32_t token_of(size_t id) { return kTokenBase + static_cast<uint32_t>(id) * kTokenStep; }

void write64(recomp::Cpu& cpu, uint32_t addr, uint64_t v) {
    recomp::write32(cpu, addr, static_cast<uint32_t>(v));
    recomp::write32(cpu, addr + 4, static_cast<uint32_t>(v >> 32));
}
uint64_t read64(recomp::Cpu& cpu, uint32_t addr) {
    return recomp::read32(cpu, addr) | (uint64_t{recomp::read32(cpu, addr + 4)} << 32);
}

// CP_SaveContext / CP_RestoreContext: the divider and square root unit belong to the thread.
void save_cp(recomp::Cpu& cpu, uint32_t addr) {
    write64(cpu, addr, static_cast<uint64_t>(math.numer));
    write64(cpu, addr + 8, static_cast<uint64_t>(math.denom));
    write64(cpu, addr + 16, math.sqrt_param);
    recomp::write16(cpu, addr + 24, static_cast<uint16_t>(math.divcnt & 3));
    recomp::write16(cpu, addr + 26, static_cast<uint16_t>(math.sqrtcnt & 1));
}
void restore_cp(recomp::Cpu& cpu, uint32_t addr) {
    math.numer = static_cast<int64_t>(read64(cpu, addr));
    math.denom = static_cast<int64_t>(read64(cpu, addr + 8));
    math.sqrt_param = read64(cpu, addr + 16);
    math.divcnt = static_cast<uint16_t>((math.divcnt & 0x4000) | (recomp::read16(cpu, addr + 24) & 3));
    math.sqrtcnt = recomp::read16(cpu, addr + 26) & 1;
    math_divide();
    math_sqrt();
}

void switch_to(size_t id) {
    GameThread& out = threads[current];
    out.last_count = std::min<uint32_t>(recomp::trace_pos, static_cast<uint32_t>(out.last.size()));
    for (uint32_t i = 0; i < out.last_count; ++i)
        out.last[i] = recomp::trace_ring[(recomp::trace_pos - out.last_count + i) % recomp::kTraceSize];
    if (thread_cpu) out.sp = recomp::user_reg(*thread_cpu, 13);
    ++threads[id].runs;
    current = id;
    coroutine_switch(threads[id].coroutine);
    // This thread continues here when another switches back to it.
    if (!pending_fatal.empty() && current == 0) {
        const std::string message = pending_fatal;
        pending_fatal.clear();
        throw Fatal(message);
    }
}

}  // namespace

void threads_reset() {
    threads.clear();
    threads.push_back({coroutine_init()});
    threads[0].runs = 1;
    current = 0;
    thread_cpu = nullptr;
    pending_fatal.clear();
}

uint32_t current_thread_token() { return token_of(current); }

bool is_thread_token(uint32_t pc) {
    const uint32_t off = (pc & ~1u) - kTokenBase;
    return off < 0x10000 && off % kTokenStep == 0;
}

size_t thread_count() { return threads.size(); }

std::vector<ThreadInfo> thread_infos(recomp::Cpu& cpu) {
    std::vector<ThreadInfo> out;
    for (size_t i = 0; i < threads.size(); ++i) {
        const GameThread& t = threads[i];
        ThreadInfo info;
        info.token = token_of(i);
        info.start_pc = t.start_pc;
        info.runs = t.runs;
        info.running = i == current;
        info.sp = info.running ? recomp::user_reg(cpu, 13) : t.sp;
        if (!info.running) info.last.assign(t.last.begin(), t.last.begin() + t.last_count);
        out.push_back(std::move(info));
    }
    return out;
}

void continue_at(recomp::Cpu& cpu, uint32_t pc) {
    thread_cpu = &cpu;
    if (is_thread_token(pc)) {
        const size_t id = ((pc & ~1u) - kTokenBase) / kTokenStep;
        if (id >= threads.size()) throw Fatal("continue at an unknown thread token");
        if (id != current) switch_to(id);
        return;
    }
    // A thread that never ran: its code starts at `pc`; when its function returns it goes on to the LR it
    // was created with (OS_ExitThread).
    const uint32_t exit_lr = cpu.r[14];
    const size_t id = threads.size();
    Coroutine* co = coroutine_create(
        [&cpu, pc, exit_lr] {
            try {
                recomp::call(cpu, pc);
                cpu.r[14] = 0;
                recomp::call(cpu, exit_lr);
                throw Fatal("a game thread returned past its exit function");
            } catch (const std::exception& e) {
                pending_fatal = e.what();
                switch_to(0);
            }
        },
        kStackSize);
    threads.push_back({co});
    threads.back().start_pc = pc;
    switch_to(id);
}

}  // namespace ds

void hle_save_context(recomp::Cpu& cpu) {
    const uint32_t ctx = cpu.r[0];
    recomp::write32(cpu, ctx + ds::kCtxCpsr, recomp::read_cpsr(cpu));
    recomp::write32(cpu, ctx + ds::kCtxR0, 1);  // OS_SaveContext returns 1 when the thread continues
    for (int i = 1; i < 13; ++i) recomp::write32(cpu, ctx + ds::kCtxR0 + 4 * i, cpu.r[i]);
    recomp::write32(cpu, ctx + ds::kCtxSp, cpu.r[13]);
    recomp::write32(cpu, ctx + ds::kCtxLr, cpu.r[14]);
    recomp::write32(cpu, ctx + ds::kCtxPcPlus4, ds::current_thread_token() + 4);
    recomp::write32(cpu, ctx + ds::kCtxSpSvc, ds::irq.r13[3]);
    ds::save_cp(cpu, ctx + ds::kCtxCp);
    cpu.r[0] = 0;
}

void hle_load_context(recomp::Cpu& cpu) {
    const uint32_t ctx = cpu.r[0];
    ds::restore_cp(cpu, ctx + ds::kCtxCp);
    const uint32_t psr = recomp::read32(cpu, ctx + ds::kCtxCpsr);
    ds::irq.r13[3] = recomp::read32(cpu, ctx + ds::kCtxSpSvc);
    cpu.n = psr >> 31;
    cpu.z = (psr >> 30) & 1;
    cpu.c = (psr >> 29) & 1;
    cpu.v = (psr >> 28) & 1;
    cpu.q = (psr >> 27) & 1;
    ds::switch_mode(cpu, psr & 0x1F);
    cpu.cpsr_ctrl = psr & 0xFF;
    for (int i = 0; i < 13; ++i) cpu.r[i] = recomp::read32(cpu, ctx + ds::kCtxR0 + 4 * i);
    cpu.r[13] = recomp::read32(cpu, ctx + ds::kCtxSp);
    cpu.r[14] = recomp::read32(cpu, ctx + ds::kCtxLr);
    const uint32_t pc = recomp::read32(cpu, ctx + ds::kCtxPcPlus4) - 4;
    ds::continue_at(cpu, pc | ((psr >> 5) & 1));
}
