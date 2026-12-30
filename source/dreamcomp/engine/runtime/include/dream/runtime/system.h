// The running Dreamcast (WP2.2 onward): memory, virtual clock, the SH-4 interrupt model and the
// devices, wired into the ABI hooks emitted code calls. Interrupts are cooperative (ADR 7): emitted
// code polls `cycles >= next_event` at function entries and back-edges; on_poll runs the scheduler
// up to the guest clock, and if an interrupt is deliverable it performs the SH-4 entry sequence and
// runs the handler at VBR+0x600 as a nested guest call. The handler's RTE restores SR and returns
// to the poll site, which is where hardware would have resumed.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "dream/runtime/holly/intc.h"
#include "dream/runtime/mem/dc_memory.h"
#include "dream/runtime/pvr/spg.h"
#include "dream/runtime/sched/scheduler.h"
#include "dream/runtime/sh4/abi.h"
#include "dream/runtime/sh4/ctx.h"
#include "dream/runtime/sh4/intc.h"
#include "dream/runtime/sh4/tmu.h"

namespace dream {

// Thrown by the release configuration (no dev interpreter) when emitted code transfers control to
// an address with no translation. The fault log holds every miss recorded before it (ADR 2).
struct UntranslatedCall : std::runtime_error {
    UntranslatedCall(std::uint32_t target_, std::uint32_t from_, const std::string& what)
        : std::runtime_error(what), target(target_), from(from_) {}
    std::uint32_t target, from;
};

class System final : public sh4::Hooks {
public:
    System();
    ~System() override;

    // Katana reset state: SR 0x700000F0, FPSCR 0x00040001, VBR 0, clock at zero.
    void reset();
    // Installs this system as the ABI hook target (one system at a time).
    void install();

    void on_poll(sh4::Ctx& c, ::dream::Memory& m) override;
    void on_trapa(sh4::Ctx& c, ::dream::Memory& m, std::uint32_t imm) override;
    void on_rte(sh4::Ctx& c, ::dream::Memory& m) override;
    void on_untranslated(sh4::Ctx& c, ::dream::Memory& m, std::uint32_t target) override;
    void on_resume(sh4::Ctx& c, ::dream::Memory& m, std::uint32_t pc) override;
    bool in_exception_frame() const noexcept override { return nesting > 0; }

    // Delivers every interrupt SR currently lets through, most urgent first, running handlers to
    // completion. Returns how many were delivered.
    unsigned deliver_pending(sh4::Ctx& c, ::dream::Memory& m);

    // A side run (dreamcomp, 2026-12-24): `body` gets a copy of the CPU's registers `from` and runs guest
    // code with it. Meanwhile the clock stands still, so no device moves and no interrupt comes; every
    // store is put back when it ends, no device is written (DcMemory::side_begin), and a BIOS call, a trap
    // or untranslated code ends it at once. Nothing of it stays: not in memory, not in the registers, not in
    // a device. It may be ended by the body returning (`done`), by SideStop, or by running longer than
    // `max_cycles` guest cycles (none of which pass). What the body made has to be taken out before it
    // returns. Not to be nested.
    struct SideRun {
        bool done = false;
        const char* why = "";      // what ended it, if not the body
        std::uint32_t where = 0;
        std::uint64_t cycles = 0;  // guest cycles it would have taken
        std::uint32_t pages = 0;   // 4 KB pages of memory put back
        std::uint32_t interpreted = 0;  // times the interpreter went on where there is no translation
    };
    SideRun run_aside(const sh4::Ctx& from, std::uint64_t max_cycles,
                      const std::function<void(sh4::Ctx&)>& body);
    // Called about every kSideTick guest cycles of a side run (some 50 us of the host's time): for what the host has to do at a set moment meanwhile. It must leave the guest alone.
    static constexpr std::uint64_t kSideTick = 20'000;
    std::function<void()> on_side_tick;

    mem::DcMemory memory;
    sched::Scheduler sched;
    sh4::Intc intc;
    sh4::Tmu tmu;
    holly::Intc holly;
    pvr::Spg spg;
    sh4::Ctx ctx{};

    // Diagnostics
    std::uint64_t interrupts_delivered = 0, traps_taken = 0;
    unsigned nesting = 0, max_nesting = 0;
    // Diagnostics for exception frames: an RTE whose SPC is not the interrupted pc is a task
    // switch inside the handler (the guest kernel resumed a different context).
    std::uint64_t task_switch_rtes = 0;
    // Exception frames whose host frames a task switch unwound (the handler resumed another
    // context before its RTE). The RTE that later returns to such a context arrives with no
    // frame open; on_rte re-enters translated code there (dreamcomp, 2026-12-23).
    std::uint64_t dropped_frames = 0, dropped_frame_rtes = 0;
    // Dev builds: deliver exception handlers through the interpreter too (launcher --interpret).
    bool interpret_all = false;
    bool advancing_for_device = false;  // re-entrancy guard for the device-access clock advance
    // Guest CPU speed against device time, in sixteenths (dreamcomp, 2026-12-23): 16 is the real
    // console. A port that runs a 30 fps game at 60 may raise it so a busy frame still fits in one
    // vblank; the CPU then gets cpu_speed_x16/16 times as many cycles per unit of device time,
    // while timers, video, audio, the drive and the card keep their real timing. ctx.cycles stays
    // the device clock: the cycles emitted code adds since the last sync are scaled down at each
    // sync (sync_cpu_clock), and the next poll is placed that much further out.
    unsigned cpu_speed_x16 = 16;
    std::uint64_t cpu_sync = 0;  // ctx.cycles at the last sync
    void sync_cpu_clock(sh4::Ctx& c) noexcept;
    // Save states: the processor and what this class keeps beside the devices, which are handed over one by one (boot/save_state.h).
    // Only outside of an exception (nesting 0).
    void state(StateIo& s) { s(ctx, cpu_speed_x16, cpu_sync, interrupts_delivered, traps_taken, max_nesting, task_switch_rtes, dropped_frames, dropped_frame_rtes); }

    std::vector<std::uint32_t> frame_pcs, frame_sps;
    std::vector<std::array<std::uint32_t, 4>> first_switches;  // from pc, from r15, to pc, to r15
    // (target, call site) of the first untranslated calls, for the launcher report.
    std::vector<std::pair<std::uint32_t, std::uint32_t>> untranslated_sites;
    mem::FaultLog untranslated;  // call targets with no translation (size field = 4, write = 0)
    // Dev interpreter (DREAM_DEV_INTERPRETER only; zero otherwise)
    std::uint64_t interpreter_runs = 0, interpreted_instructions = 0, interpreter_native_calls = 0;

private:
    std::uint64_t side_limit_ = 0;  // a side run is over at this value of its own cycle count
    void enter_exception(sh4::Ctx& c, ::dream::Memory& m, std::uint32_t vector_offset);
    void arm_next_poll(sh4::Ctx& c) noexcept;
};

}  // namespace dream
