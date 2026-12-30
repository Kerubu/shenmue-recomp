// Functions emitted code calls into the runtime (docs/emitter-design.md). The full runtime and
// the bare harness each provide an implementation; emitted translation units only see this header.
#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "dream/runtime/memory.h"
#include "dream/runtime/sh4/ctx.h"

namespace dream::sh4 {

using GuestFn = void (*)(Ctx&, ::dream::Memory&);
// Resume entry: enters the function at a block start or call-return address inside it.
using ResumeFn = void (*)(Ctx&, ::dream::Memory&, std::uint32_t pc);

struct FunctionEntry {
    std::uint32_t address;
    GuestFn fn;
    // Overlay units (docs/game-config.md): the instruction words the function was translated
    // from. The entry only resolves while guest memory at `address` still holds them, so several
    // translations of code the program copies to the same RAM address over time can coexist.
    const std::uint16_t* signature = nullptr;
    std::uint32_t signature_words = 0;
    std::uint32_t end = 0;      // one past the last instruction (0: no range, e.g. HLE hooks)
    ResumeFn resume = nullptr;  // non-local returns re-enter the function here
};

// A guest `rts` whose PR is not the address the function was called from: a setjmp/longjmp or a
// cooperative task switch (Katana's context restore). The host frames between the throw and
// run_guest belong to the abandoned guest context and are dropped; run_guest continues at `pc`.
struct NonLocalReturn {
    std::uint32_t pc;
};

// Registers a translation unit's function table; called from a static initialiser the emitter
// generates. Tables from several units are merged.
void register_functions(const FunctionEntry* entries, std::size_t count) noexcept;

// The translated function whose range holds `address` (dreamcomp: declared for the interpreter's
// hand-over to translated loops; defined in abi_bare.cpp).
const FunctionEntry* find_translated_containing(std::uint32_t address, ::dream::Memory* m) noexcept;

// Looks the guest address up in the merged table. Returns nullptr when untranslated. Entries with
// a signature are only returned when `m` is given and the words match memory at `address`.
GuestFn find_function(std::uint32_t address, ::dream::Memory* m = nullptr) noexcept;
// Development aid: translations whose entry lies in [lo, hi) are hidden from find_function, so
// calls to them take the miss handler (the dev interpreter). Used to bisect a translated-code bug
// by address range; an empty range (the default) hides nothing.
void set_interpret_range(std::uint32_t lo, std::uint32_t hi) noexcept;
// Hides these function entries as well, whether or not they fall in the range above. A range says
// "somewhere between here and there"; isolating a bug to one function needs an arbitrary subset,
// so that it can be shrunk until putting any member back brings the fault return.
void set_interpret_functions(const std::vector<std::pair<std::uint32_t, std::uint32_t>>& fns);

// Control transfers whose target is only known at run time.
void call_indirect(Ctx& c, ::dream::Memory& m, std::uint32_t target);

// Where interrupts are taken in code translated with EmitOptions::interpreter_polls (dreamcomp, 2026-12-24). The note says which
// address the last call or forward jump made by such code, or by the interpreter, goes to; the entry of a function of that kind
// takes it back, and one that was called from there does not look for interrupts, as an interpreted function called by interpreted
// code does not. A quiet return is one through a forward `jmp`: the caller does not look for interrupts after it.
struct InsideCall {
    std::uint32_t target = 0;
    std::uint32_t middle = 0;  // the last address inside a translated function that call_indirect entered by its resume entry
    bool quiet = false;
};
extern InsideCall g_inside_call;
inline void set_inside_call(std::uint32_t target) noexcept { g_inside_call.target = target & 0x1FFFFFFFu; }
inline bool take_inside_call(std::uint32_t at) noexcept {
    const bool inside = g_inside_call.target == (at & 0x1FFFFFFFu);
    g_inside_call = {};
    return inside;
}
inline bool entered_by_call(std::uint32_t at) noexcept { return g_inside_call.middle == (at & 0x1FFFFFFFu); }
// The resume entry of such a function has no label for the address it was called at: the call goes to the miss handler.
void call_miss(Ctx& c, ::dream::Memory& m, std::uint32_t pc);
inline void set_quiet_return() noexcept { g_inside_call.quiet = true; }
inline bool take_quiet_return() noexcept {
    const bool quiet = g_inside_call.quiet;
    g_inside_call.quiet = false;
    return quiet;
}

// Returns through a tail call (dreamcomp, 2026-12-24). The translator makes functions of their own out of pieces of a guest function; such a
// piece is entered by a tail call, with whatever PR the last call left, and its `rts` goes to where the body before it was called from. That is
// not its entry PR, so it was taken for a non-local return: a C++ exception that threw away every host frame, although the frames fit (Shenmue: 80
// to 140 a vblank in play, 8,000 while it waits for a file, 1 to 3 microseconds each). Now a tail call hands on where its own body has to return
// to, and a return to there is a plain one.
// Guest time stays what it was. After the exception every frame that had been on the host stack was gone, so each return of those guest functions
// came back through run_guest and looked for interrupts at the return address. `frames_gone` counts the returns that would have thrown; a body
// that finds it changed since it began looks at its return as well (look_back).
struct TailReturn {
    std::uint32_t target = ~0u;  // the function the last tail call went to
    std::uint32_t to = 0;        // where it may return to
    std::uint32_t frames_gone = 0;
    std::uint32_t on = ~0u;      // DREAM_TAIL_RETURNS=0 (testing): 0, every such return is an exception again
    std::uint64_t looked = ~std::uint64_t{0};  // Ctx::cycles after the last look at a return: a chain of tail calls looks once
    std::uintptr_t host_stack = 0;             // where the innermost run loop's frame is
    std::uint32_t stop = ~0u;                  // and the address that it ends at
    // Interpreter runs on the host stack above that loop. While there is one, such a return is an exception as before: an interpreter that was
    // started without an address to stop at (Hooks::on_resume) goes on into translated code, and only the next exception ends it.
    std::uint32_t interpreting = 0;
    std::uint64_t plain = 0;                   // how many returns fitted
    std::uint64_t deep = 0;                    // and how many were made by exception to clear the host stack
};
extern TailReturn g_tail_return;
inline constexpr std::uint32_t kAnyReturn = 1;  // the body was entered by run_guest, which goes on at PR wherever that is
// First thing in a body: where may it return to besides its entry PR (0: nowhere else)?
inline std::uint32_t take_tail_return(std::uint32_t entry, std::uint32_t resume_pc) noexcept {
    const std::uint32_t at = (resume_pc ? resume_pc : entry) & 0x1FFFFFFFu;
    const std::uint32_t to = g_tail_return.target == at ? g_tail_return.to : 0;
    g_tail_return.target = ~0u;
    if (!resume_pc)
        return to;
    const bool call = g_inside_call.middle == at;  // entered in its middle by a call: its own return is not checked, as ever
    g_inside_call.middle = 0;
    return call ? to : kAnyReturn;
}
// Right before a tail call.
inline void set_tail_return(std::uint32_t target, std::uint32_t tail_to, std::uint32_t entry_pr) noexcept {
    g_tail_return.target = target & 0x1FFFFFFFu;
    g_tail_return.to = (tail_to ? tail_to : entry_pr) & g_tail_return.on;
}
// The function was not entered after all (a hook replaced it).
inline void drop_tail_return() noexcept { g_tail_return.target = ~0u; }
// A return to `pc`, which is not the entry PR: does it fit the tail call?
bool tail_return_fits(const Ctx& c, std::uint32_t tail_to, std::uint32_t pc) noexcept;
// The return of a body during which `frames_gone` changed.
void look_back(Ctx& c, ::dream::Memory& m, std::uint32_t tail_to, std::uint32_t pc);
// What a run loop catches is what an exception could have thrown away: frames outside it are not gone.
class OwnFrames {
public:
    explicit OwnFrames(std::uint32_t stop = ~0u) noexcept
        : gone_(g_tail_return.frames_gone), stop_(g_tail_return.stop), interpreting_(g_tail_return.interpreting), stack_(g_tail_return.host_stack) {
        g_tail_return.host_stack = reinterpret_cast<std::uintptr_t>(this);
        g_tail_return.stop = stop;
        g_tail_return.interpreting = 0;
    }
    ~OwnFrames() {
        g_tail_return.frames_gone = gone_;
        g_tail_return.host_stack = stack_;
        g_tail_return.stop = stop_;
        g_tail_return.interpreting = interpreting_;
    }
    OwnFrames(const OwnFrames&) = delete;
    OwnFrames& operator=(const OwnFrames&) = delete;

private:
    std::uint32_t gone_, stop_, interpreting_;
    std::uintptr_t stack_;
};
struct Interpreting {
    Interpreting() noexcept { ++g_tail_return.interpreting; }
    ~Interpreting() { --g_tail_return.interpreting; }
    Interpreting(const Interpreting&) = delete;
    Interpreting& operator=(const Interpreting&) = delete;
};

// Non-local returns (docs/emitter-design.md, "Non-local returns"). Emitted code calls
// nonlocal_return from an `rts` whose target is not its entry PR; it throws NonLocalReturn.
// resume_at enters the translated function containing `pc` at that address (its entry when `pc`
// is one); with no such translation it hands the address to the hooks' miss handler.
// resume_miss is what a resume entry calls for an address it has no label for.
// run_guest runs the program from `entry` until control returns to the PR it was started with,
// re-entering translated code through resume_at after every non-local return.
[[noreturn]] void nonlocal_return(Ctx& c, ::dream::Memory& m, std::uint32_t pc);
// How many there were, and with count_nonlocal_targets(true) how many to each address (dreamcomp, testing).
std::uint64_t nonlocal_returns() noexcept;
void count_nonlocal_targets(bool on) noexcept;
std::vector<std::pair<std::uint32_t, std::uint64_t>> nonlocal_targets();
void resume_at(Ctx& c, ::dream::Memory& m, std::uint32_t pc);
void resume_miss(Ctx& c, ::dream::Memory& m, std::uint32_t pc);
void run_guest(Ctx& c, ::dream::Memory& m, std::uint32_t entry);
// Same, starting from a function pointer (the test harness links many programs at one base).
void run_guest(Ctx& c, ::dream::Memory& m, GuestFn entry);
// Goes on with guest code at `pc`, the way run_guest does after a non-local return, until control
// returns to `stop_pr` or something is thrown (dreamcomp).
void resume_guest(Ctx& c, ::dream::Memory& m, std::uint32_t pc, std::uint32_t stop_pr);

// A side run (dreamcomp; System::run_aside): guest code is run once on the side, with the clock
// standing still, and all it did is put back. While one is on, `side_running` is set, and what it may
// not do (a BIOS call, a trap, untranslated code, reading a device whose reading has effects) throws
// SideStop: `why` is a static text, `where` the guest address it is about.
inline bool side_running = false;
struct SideStop {
    const char* why;
    std::uint32_t where;
};

// The exit hook of one call ([hooks], dreamcomp); the wrapper the translator writes holds it while the
// call is open. A non-local return, such as a task switch in the VBlank handler, throws away the host
// frames of every call open at that moment, although the guest later returns from them: it comes back
// through resume_at at the call's return address with the call's R15. A call that ends that way is
// noted, and its hook runs there. A call taken up at its entry poll runs as a new call: its note goes.
// DREAM_EXIT_LOG=1 lists every such call on stderr.
class ExitHook {
public:
    using Fn = void (*)(Ctx& c, ::dream::Memory& m);
    ExitHook(const Ctx& c, const char* name, Fn fn) noexcept;
    ~ExitHook();
    ExitHook(const ExitHook&) = delete;
    ExitHook& operator=(const ExitHook&) = delete;
    void run(Ctx& c, ::dream::Memory& m) {
        const Fn f = fn_;
        fn_ = nullptr;
        f(c, m);
    }

private:
    const char* name_;
    Fn fn_;
    std::uint32_t pr_, r15_;
};
// While this exists the calls noted so far are out of sight, and what is noted meanwhile is forgotten at its
// end (a side run: its calls are not the run's).
class OpenExitsAside {
public:
    OpenExitsAside();
    ~OpenExitsAside();
    OpenExitsAside(const OpenExitsAside&) = delete;
    OpenExitsAside& operator=(const OpenExitsAside&) = delete;

private:
    void* kept_;
};
// How many exit hooks ran late, and how many calls are noted now.
struct ExitHookCounts {
    std::uint64_t late = 0;
    std::size_t open = 0;
};
ExitHookCounts exit_hook_counts() noexcept;

// Called with the address each time guest code is re-entered through resume_at (nullptr: nobody),
// after the exit hooks of a call that ends there.
using ResumeObserver = void (*)(Ctx& c, ::dream::Memory& m, std::uint32_t pc);
void set_resume_observer(ResumeObserver observer) noexcept;

// Exceptions and interrupts. Emitted code calls deliver_irq when `c.cycles >= c.next_event`.
void deliver_irq(Ctx& c, ::dream::Memory& m);
void trapa(Ctx& c, ::dream::Memory& m, std::uint32_t imm);
// Returns true when the RTE closes a delivered exception and resumes the interrupted context (the
// emitted `return` then unwinds to the delivery point) and false when it is a jump: SR and PC are
// restored from SSR/SPC and emitted code continues through nonlocal_return(c.pc) (Katana's
// startup enters the first task this way). An RTE that closes the exception but resumes a
// different context (a task switch inside the handler) does not return: the runtime throws
// NonLocalReturn to SPC from inside.
bool rte(Ctx& c, ::dream::Memory& m);

// The full runtime plugs its scheduler and exception model in here (runtime/system.h). Without
// hooks the bare harness behaviour applies: no interrupts, TRAPA/RTE and untranslated targets
// throw.
class Hooks {
public:
    virtual ~Hooks() = default;
    virtual void on_poll(Ctx& c, ::dream::Memory& m) = 0;
    virtual void on_trapa(Ctx& c, ::dream::Memory& m, std::uint32_t imm) = 0;
    virtual void on_rte(Ctx& c, ::dream::Memory& m) = 0;
    virtual void on_untranslated(Ctx& c, ::dream::Memory& m, std::uint32_t target) = 0;
    // A non-local return landed at `pc`, an address inside translated code with no resume label,
    // or inside untranslated code. Unlike on_untranslated there is no return address to stop at:
    // the runtime interprets from `pc` until the next non-local return or the run ends.
    virtual void on_resume(Ctx& c, ::dream::Memory& m, std::uint32_t pc) {
        on_untranslated(c, m, pc);
    }
    // True while an exception delivered by the runtime is on the C++ stack, so an RTE unwinds to
    // it. Otherwise RTE is a plain transfer to SPC with SR from SSR (Katana's startup enters the
    // program that way); the interpreter continues there instead of returning.
    virtual bool in_exception_frame() const noexcept { return true; }
};
void set_hooks(Hooks* hooks) noexcept;
Hooks* hooks() noexcept;

// An instruction the emitter does not lower yet (FPU before WP1.3, SH-4A only, illegal).
[[noreturn]] void unimplemented(Ctx& c, std::uint32_t raw, std::uint32_t pc);

// Optional trace hook, emitted under DREAM_TRACE at every function return; the harness uses it
// to compare against the interpreter.
void trace_return(Ctx& c, ::dream::Memory& m, std::uint32_t fn_address);

// Brackets one guest function call so it can be compared against the interpreter
// (devinterp/replay.h). Emitted around the plain entry point under --replay-hooks, never around the
// resume entry, because a resume is the middle of a call and not the start of one. Does nothing
// when no comparison harness is installed, which is always in a release build.
struct ReplayScope {
    // `assumed_mode` carries what the emitter compiled this function for: bit 0 set when PR was
    // known and bit 1 its value, bit 2 set when SZ was known and bit 3 its value. A bit the
    // emitter left unknown already gets a runtime branch and is not worth checking.
    ReplayScope(std::uint32_t fn_address, std::uint32_t assumed_mode) noexcept;
    ~ReplayScope();
    ReplayScope(const ReplayScope&) = delete;
    ReplayScope& operator=(const ReplayScope&) = delete;

private:
    // Both are unused in a release build, where the body compiles away with the dev interpreter.
    [[maybe_unused]] std::uint32_t fn_;
    [[maybe_unused]] std::uint32_t assumed_;
    [[maybe_unused]] int uncaught_;
};

}  // namespace dream::sh4
