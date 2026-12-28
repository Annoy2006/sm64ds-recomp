#include "runtime.hpp"

#include "analog.hpp"
#include "camera_stick.hpp"
#include "arm7.hpp"
#include "card.hpp"
#include "gpu2d.hpp"
#include "gpu3d.hpp"
#include "io.hpp"
#include "memory.hpp"
#include "pxi.hpp"
#include "scene.hpp"
#include "threads.hpp"
#include "top_view.hpp"

namespace ds {

void runtime_reset(recomp::Cpu& cpu, ClockMode mode) {
    memory_reset();
    hw_reset(mode);
    io::reset();
    pxi_reset();
    card_reset();
    gpu2d_reset();
    gpu3d_reset();
    scene_reset();
    analog_reset();
    camera_reset();
    top_view_reset();
    cp15_reset();
    threads_reset();
    cpu = {};
    cpu.cpsr_ctrl = 0xDF;  // system mode, IRQs and FIQs off
    arm7_reset(cpu);
    if (mode == ClockMode::Virtual) request_poll(cpu);
}

}  // namespace ds
