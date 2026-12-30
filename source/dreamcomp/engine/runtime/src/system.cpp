#include "dream/runtime/system.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <iterator>
#include <utility>
#include <vector>

#include "dream/runtime/fenv.h"
#include "dream/runtime/hle/bios.h"
#include "dream/runtime/sh4/ops.h"
#ifdef DREAM_DEV_INTERPRETER
#include "dream/runtime/devinterp/interpreter.h"
#endif

namespace dream {

System::System() : tmu(sched, intc), holly(intc), spg(sched, holly) {
    memory.map_p4(sh4::Intc::kBase, sh4::Intc::kBase + 0x10, &intc);
    memory.map_p4(sh4::Tmu::kBase, sh4::Tmu::kEnd, &tmu);
    memory.map_mmio(holly::Intc::kBase, holly::Intc::kEnd, &holly);
    memory.map_mmio(pvr::Spg::kRegLo, pvr::Spg::kRegHi, &spg);
    memory.map_mmio(pvr::Spg::kStatus, pvr::Spg::kStatus + 4, &spg);
    reset();
}

System::~System() {
    if (sh4::hooks() == this)
        sh4::set_hooks(nullptr);
}

void System::reset() {
    ctx = sh4::Ctx{};
    ctx.sr = 0x700000F0u;
    sh4::write_fpscr(ctx, 0x00040001u);
    ctx.next_event = 0;
    tmu.reset();
    holly.reset();
    spg.reset();
    interrupts_delivered = traps_taken = 0;
    nesting = max_nesting = 0;
}

void System::install() {
    sh4::set_hooks(this);
    // Devices live in the present: bring the scheduler up to the guest clock before any register
    // access, so timers and drive status reflect the cycles emitted code has accumulated since the
    // last interrupt poll. Guarded because an event run here may itself touch a device.
    memory.on_device_access = [this] {
        if (advancing_for_device)
            return;
        if (cpu_speed_x16 != 16) {
            sync_cpu_clock(ctx);
            arm_next_poll(ctx);  // the poll was placed from the last sync's clock
        }
        if (sched.now() >= ctx.cycles)
            return;
        advancing_for_device = true;
        sched.advance_to(ctx.cycles);
        advancing_for_device = false;
    };
}

void System::sync_cpu_clock(sh4::Ctx& c) noexcept {
    if (cpu_speed_x16 != 16 && cpu_speed_x16 != 0 && c.cycles > cpu_sync)
        c.cycles = cpu_sync + (c.cycles - cpu_sync) * 16 / cpu_speed_x16;
    if (c.cycles < sched.now())
        c.cycles = sched.now();  // never behind the devices (a sync that missed the scaling)
    cpu_sync = c.cycles;
}

void System::arm_next_poll(sh4::Ctx& c) noexcept {
    // Poll again when the next event is due, or immediately if something is already deliverable.
    c.next_event = intc.select(sh4::read_sr(c)) ? c.cycles : sched.next_deadline();
    // A faster CPU reaches the event after proportionally more of its own cycles.
    if (cpu_speed_x16 > 16 && c.next_event > c.cycles && c.next_event != sched::kNever) {
        const std::uint64_t d = c.next_event - c.cycles;
        c.next_event = d > (std::uint64_t{1} << 40) ? sched::kNever : c.cycles + d * cpu_speed_x16 / 16;
    }
}

namespace {
// DREAM_CHECK_IRQ_REGS=1 (testing): remember the interrupted context's R0-R15 at each exception
// entry and compare them at the RTE that returns to the same SPC and R15, after SR is restored,
// so a register lost across a task switch inside the handler is caught at the RTE that returns
// to the context (rather than thousands of instructions later as a jump to address 1).
struct IrqRegs {
    std::uint32_t spc, sp, r[16];
};
std::vector<IrqRegs>& irq_regs() {
    static std::vector<IrqRegs> v;
    return v;
}
bool check_irq_regs() {
    static const bool on = std::getenv("DREAM_CHECK_IRQ_REGS") != nullptr;
    return on;
}
}  // namespace

// SH-4 exception entry (SH7750 manual 5.x; Flycast Do_Interrupt): SSR/SPC/SGR saved, BL, MD and
// RB set (bank swap), then the handler at VBR + offset runs as a nested guest call until its RTE.
void System::enter_exception(sh4::Ctx& c, ::dream::Memory& m, std::uint32_t vector_offset) {
    c.ssr = sh4::read_sr(c);
    c.spc = c.pc;
    c.sgr = c.r[15];
    if (check_irq_regs()) {
        IrqRegs e{c.pc, c.r[15], {}};
        for (int i = 0; i < 16; ++i) e.r[i] = c.r[i];
        auto& v = irq_regs();
        if (v.size() > 64) v.erase(v.begin());
        v.push_back(e);
    }
    sh4::write_sr(c, c.ssr | sh4::SR_BL | sh4::SR_MD | sh4::SR_RB);
    const std::uint32_t handler = c.vbr + vector_offset;
    c.pc = handler;
    ++nesting;
    max_nesting = std::max(max_nesting, nesting);
    frame_pcs.push_back(c.spc);
    frame_sps.push_back(c.sgr);
    // A non-local return inside the handler unwinds through here: keep the frame books straight.
    struct Frame {
        System& s;
        ~Frame() {
            s.frame_pcs.pop_back();
            s.frame_sps.pop_back();
            --s.nesting;
            if (std::uncaught_exceptions() > 0)
                ++s.dropped_frames;
        }
    } frame{*this};
    static const bool trace = std::getenv("DREAM_TRACE_NONLOCAL") != nullptr;
    const std::uint32_t pr_before = c.pr, sp_before = c.r[15];
    if (trace)
        std::fprintf(stderr, "irq: vector 0x%03x at pc 0x%08x pr 0x%08x r15 0x%08x nesting %u\n",
                     vector_offset, c.spc, c.pr, c.r[15], nesting);
    struct Report {
        const bool on;
        sh4::Ctx& c;
        std::uint32_t pr, sp;
        ~Report() {
            if (on)
                std::fprintf(stderr, "irq done: pr 0x%08x -> 0x%08x, r15 0x%08x -> 0x%08x\n", pr,
                             c.pr, sp, c.r[15]);
        }
    } report{trace, c, pr_before, sp_before};
#ifdef DREAM_DEV_INTERPRETER
    if (interpret_all) {
        devinterp::Options iopt;
        iopt.call_translated = false;
        iopt.native_lo = hle::Bios::kHookSystem;
        iopt.native_hi = hle::Bios::kHookGd2 + 2;
        devinterp::run(c, m, 0, iopt, nullptr);  // the handler's RTE ends the run
    } else
#endif
        sh4::call_indirect(c, m, handler);  // returns after the handler's RTE
}

unsigned System::deliver_pending(sh4::Ctx& c, ::dream::Memory& m) {
    unsigned delivered = 0;
    const std::uint32_t gone = sh4::g_tail_return.frames_gone;
    while (auto sel = intc.select(sh4::read_sr(c))) {
        memory.intevt = sel->intevt;
        ++interrupts_delivered;
        ++delivered;
        enter_exception(c, m, 0x600);
        if (gone != sh4::g_tail_return.frames_gone)
            break;  // on_poll begins again
        if (delivered > 64)  // a handler that never clears its source would loop forever
            break;
    }
    return delivered;
}

namespace {
std::uint32_t side_interpreted = 0;  // in the side run that is on, or the last one
}

System::SideRun System::run_aside(const sh4::Ctx& from, std::uint64_t max_cycles,
                                  const std::function<void(sh4::Ctx&)>& body) {
    SideRun r;
    if (sh4::side_running) {
        r.why = "a side run is on already";
        return r;
    }
    const struct KeptReturns {  // the run's own notes are not the guest's
        const sh4::TailReturn was = sh4::g_tail_return;
        ~KeptReturns() { sh4::g_tail_return = was; }
    } returns;
    sh4::g_tail_return.interpreting = 0;
    sh4::Ctx c = from;
    side_limit_ = c.cycles + max_cycles;
    c.next_event = on_side_tick ? std::min(side_limit_, c.cycles + kSideTick) : side_limit_;
    // DREAM_SIDE_CHECK=1 (testing): all memory is compared with what it was before.
    static const bool check = std::getenv("DREAM_SIDE_CHECK") != nullptr;
    static std::vector<std::uint8_t> was;
    const std::pair<std::uint8_t*, std::size_t> areas[] = {{memory.ram(), mem::DcMemory::kRamSize},
                                                           {memory.vram(), mem::DcMemory::kVramSize},
                                                           {memory.aram(), mem::DcMemory::kAramSize},
                                                           {memory.flash(), mem::DcMemory::kFlashSize}};
    if (check) {
        was.clear();
        for (const auto& [p, n] : areas) was.insert(was.end(), p, p + n);
    }
    side_interpreted = 0;
    const sh4::OpenExitsAside exits;
    sh4::side_running = true;
    memory.side_begin();
    try {
        body(c);
        r.done = true;
    } catch (const sh4::SideStop& s) {
        r.why = s.why;
        r.where = s.where;
    } catch (const sh4::NonLocalReturn& n) {
        r.why = "it left by a non-local return";
        r.where = n.pc;
    } catch (const std::exception&) {
        r.why = "a fault in guest code";
        r.where = c.pc;
    }
    r.cycles = c.cycles - from.cycles;
    r.pages = memory.side_end();
    r.interpreted = side_interpreted;
    sh4::side_running = false;
    fenv::apply(fenv::from_fpscr(from.fpscr));  // the host's rounding mode follows FPSCR
    if (check) {
        static std::uint64_t runs = 0, bad = 0;
        ++runs;
        std::size_t at = 0;
        for (std::size_t area = 0; area < std::size(areas); ++area) {
            const auto [p, n] = areas[area];
            if (std::memcmp(p, was.data() + at, n) != 0) {
                std::size_t i = 0, words = 0;
                for (std::size_t k = 0; k < n; k += 4)
                    if (std::memcmp(p + k, was.data() + at + k, 4) != 0) {
                        if (!words) i = k;
                        ++words;
                    }
                if (++bad <= 200)
                    std::fprintf(stderr, "side check: run %llu left %zu words changed in memory %d (0 main, 1 video, 2 sound, 3 flash), first at %06zx\n",
                                 static_cast<unsigned long long>(runs), words, static_cast<int>(area), i);
            }
            at += n;
        }
        if (runs % 1000 == 0)
            std::fprintf(stderr, "side check: %llu side runs, %llu left something behind\n",
                         static_cast<unsigned long long>(runs), static_cast<unsigned long long>(bad));
    }
    return r;
}

void System::on_poll(sh4::Ctx& c, ::dream::Memory& m) {
    if (sh4::side_running) [[unlikely]] {  // the clock stands still; only the run's length is watched
        if (c.cycles >= side_limit_)
            throw sh4::SideStop{"it took too long", c.pc};
        c.next_event = side_limit_;  // a write to SR asks for a poll by setting it to 0
        if (on_side_tick) {
            on_side_tick();
            c.next_event = std::min(side_limit_, c.cycles + kSideTick);
        }
        return;
    }
    // DREAM_POLL_LOG=FILE, DREAM_POLL_LOG_CYCLES=FROM:TO (dreamcomp, testing): every look for interrupts between two cycle counts,
    // to find the first place where two ways of running the same code part. DREAM_POLL_LOG_ALL=1: every place where the code could
    // look is such a look, due or not.
    struct PollLog {
        std::FILE* f = nullptr;
        std::uint64_t from = 0, to = ~std::uint64_t{0};
        const bool all = std::getenv("DREAM_POLL_LOG_ALL") != nullptr;
        PollLog() {
            if (const char* p = std::getenv("DREAM_POLL_LOG"); p && *p)
                f = std::fopen(p, "w");
            if (const char* r = std::getenv("DREAM_POLL_LOG_CYCLES")) {
                char* e = nullptr;
                from = std::strtoull(r, &e, 0);
                if (e && *e == ':')
                    to = std::strtoull(e + 1, nullptr, 0);
            }
        }
    };
    static PollLog poll_log;
    // A handler in which the host frames would once have been thrown away (abi.h, TailReturn) came back through resume_at, whose entry
    // looked for interrupts at the interrupted place when one was due there: so does this.
    for (;;) {
        const std::uint32_t gone = sh4::g_tail_return.frames_gone;
        if (poll_log.f && c.cycles >= poll_log.from && c.cycles <= poll_log.to)
            std::fprintf(poll_log.f, "%llu %08x pr %08x r15 %08x due %llu clock %llu irqs %llu\n", static_cast<unsigned long long>(c.cycles), c.pc,
                         c.pr, c.r[15], static_cast<unsigned long long>(c.next_event), static_cast<unsigned long long>(sched.now()),
                         static_cast<unsigned long long>(interrupts_delivered));
        sync_cpu_clock(c);
        if (c.cycles > sched.now())
            sched.advance_to(c.cycles);  // devices raise their interrupts here
        deliver_pending(c, m);
        if (gone == sh4::g_tail_return.frames_gone)
            break;
        if (c.cycles < c.next_event)
            return;
    }
    arm_next_poll(c);
    if (poll_log.f && poll_log.all && c.cycles >= poll_log.from && c.cycles <= poll_log.to)
        c.next_event = 0;
}

void System::on_trapa(sh4::Ctx& c, ::dream::Memory& m, std::uint32_t imm) {
    if (sh4::side_running)
        throw sh4::SideStop{"a trap", c.pc};
    memory.tra = (imm & 0xFFu) << 2;
    memory.expevt = 0x160;
    ++traps_taken;
    const std::uint32_t gone = sh4::g_tail_return.frames_gone;
    enter_exception(c, m, 0x100);
    if (gone != sh4::g_tail_return.frames_gone) {  // as in on_poll
        if (c.cycles >= c.next_event)
            on_poll(c, m);
        return;
    }
    arm_next_poll(c);
}

void System::on_rte(sh4::Ctx& c, ::dream::Memory& m) {
    if (sh4::side_running)
        throw sh4::SideStop{"a return from an exception", c.pc};
    const bool switched =
        !frame_pcs.empty() && (c.spc != frame_pcs.back() || c.r[15] != frame_sps.back());
    sh4::write_sr(c, c.ssr);
    c.pc = c.spc;
    if (check_irq_regs()) {
        auto& v = irq_regs();
        if (frame_pcs.empty()) {
            std::fprintf(stderr, "irq-regs: rte with no frame open to 0x%08x r15 0x%08x; r0-r7", c.spc,
                         c.r[15]);
            for (int i = 0; i < 8; ++i) std::fprintf(stderr, " %08x", c.r[i]);
            std::fprintf(stderr, "; open entries:");
            for (const IrqRegs& e : v) std::fprintf(stderr, " %08x/%08x", e.spc, e.sp);
            std::fprintf(stderr, "\n");
        }
        for (std::size_t k = v.size(); k-- > 0;) {
            if (v[k].spc != c.spc || v[k].sp != c.r[15]) continue;
            int bad = 0;
            for (int i = 0; i < 16; ++i) bad += v[k].r[i] != c.r[i];
            if (bad || switched) {
                std::fprintf(stderr, "irq-regs: rte to 0x%08x r15 0x%08x (%s, %zu frames open):",
                             c.spc, c.r[15], switched ? "switched" : "same frame", frame_pcs.size());
                for (int i = 0; i < 16; ++i)
                    if (v[k].r[i] != c.r[i])
                        std::fprintf(stderr, " r%d %08x->%08x", i, v[k].r[i], c.r[i]);
                std::fprintf(stderr, bad ? "\n" : " all equal\n");
            }
            v.erase(v.begin() + static_cast<std::ptrdiff_t>(k));
            break;
        }
    }
    // An RTE with no frame open, after a task switch dropped an exception frame: the guest kernel
    // is returning into a context it suspended in an interrupt (Shenmue's VBlank scheduler
    // restores the task's registers and RTEs to the SPC it saved). Before this the code that
    // performed the RTE (an interpreted stub) went on interpreting the resumed task from SPC,
    // through translated functions' middles; Shenmue at 60 fps then lost R1/R2 inside
    // fn_0c08e1c8 (which keeps its return address in R2 across a loop) and jumped to 0x1, 0x9 or
    // the stack. Re-enter translated code at SPC instead, as for a switch inside the handler.
    // DREAM_RTE_INTERPRET_RESUMED=1 restores the old behaviour (A/B testing).
    static const bool old_resumed = std::getenv("DREAM_RTE_INTERPRET_RESUMED") != nullptr;
    if (!switched && frame_pcs.empty() && dropped_frames > 0 && !old_resumed) {
        --dropped_frames;
        ++dropped_frame_rtes;
        sh4::nonlocal_return(c, m, c.spc);
    }
    if (switched) {
        // The handler resumes a different context (Katana's scheduler ran inside the VBlank
        // handler): the interrupted host frames belong to the suspended task. Drop them and let
        // run_guest re-enter the resumed task at its SPC (docs/emitter-design.md, "Non-local
        // returns"). The delivery frame's bookkeeping unwinds through enter_exception.
        ++task_switch_rtes;
        if (first_switches.size() < 8)
            first_switches.push_back({frame_pcs.back(), frame_sps.back(), c.spc, c.r[15]});
        sh4::nonlocal_return(c, m, c.spc);
    }
    // The emitted `return` after rte() unwinds to enter_exception's call site; the frames on the way are not returning to PR (look_back).
    sh4::g_tail_return.looked = c.cycles;
}

void System::on_untranslated(sh4::Ctx& c, ::dream::Memory& m, std::uint32_t target) {
    if (sh4::side_running) {
#ifdef DREAM_DEV_INTERPRETER
        // As below, but nothing is noted: the interpreter writes through the same memory, so it leaves no trace either.
        ++side_interpreted;
        c.pc = target;
        devinterp::run(c, m, c.pr, {}, nullptr);
        return;
#else
        throw sh4::SideStop{"code without a translation", target};
#endif
    }
    // Recorded either way: the log is what the next translate pass reads (ADR 2).
    untranslated.record(target, 4, false);
    if (untranslated_sites.size() < 32)
        untranslated_sites.emplace_back(target, c.pc);
#ifdef DREAM_DEV_INTERPRETER
    // Run the untranslated code from memory until it returns to the caller's PR (or RTEs, for an
    // exception handler), calling translated functions natively on the way.
    const std::uint32_t return_to = c.pr;
    c.pc = target;
    devinterp::Stats st;
    devinterp::run(c, m, return_to, {}, &st);
    interpreter_runs += st.runs;
    interpreted_instructions += st.instructions;
    interpreter_native_calls += st.native_calls;
#else
    (void)m;
    char buf[96];
    std::snprintf(buf, sizeof buf, "untranslated call target 0x%08x from pc 0x%08x", target, c.pc);
    throw UntranslatedCall(target, c.pc, buf);
#endif
}

void System::on_resume(sh4::Ctx& c, ::dream::Memory& m, std::uint32_t pc) {
    if (sh4::side_running) {
#ifdef DREAM_DEV_INTERPRETER
        ++side_interpreted;
        c.pc = pc;
        devinterp::run(c, m, 0xFFFFFFFFu, {}, nullptr);
        return;
#else
        throw sh4::SideStop{"no way to go on at an address", pc};
#endif
    }
    untranslated.record(pc, 4, false);
    if (untranslated_sites.size() < 32)
        untranslated_sites.emplace_back(pc, c.pc);
#ifdef DREAM_DEV_INTERPRETER
    // No return address to stop at: interpret until the run ends or the next non-local return
    // (which propagates to sh4::run_guest).
    c.pc = pc;
    devinterp::Stats st;
    devinterp::run(c, m, 0xFFFFFFFFu, {}, &st);
    interpreter_runs += st.runs;
    interpreted_instructions += st.instructions;
    interpreter_native_calls += st.native_calls;
#else
    (void)m;
    char buf[96];
    std::snprintf(buf, sizeof buf, "cannot resume at 0x%08x (non-local return from pc 0x%08x)", pc,
                  c.pc);
    throw UntranslatedCall(pc, c.pc, buf);
#endif
}

}  // namespace dream
