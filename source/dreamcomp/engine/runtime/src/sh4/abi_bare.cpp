// Harness implementation of the emitted-code ABI: a function table, direct calls, and hard
// failures for anything that needs the real runtime (exceptions, interrupts, untranslated code).
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "dream/runtime/sh4/state_point.h"
#include "dream/runtime/sh4/abi.h"
#ifdef DREAM_DEV_INTERPRETER
#include "dream/runtime/devinterp/replay.h"
#endif
#include <exception>

#include "dream/runtime/sh4/ops.h"

namespace dream::sh4 {
namespace {

std::vector<FunctionEntry>& table() {
    static std::vector<FunctionEntry> t;
    return t;
}

std::string hex(std::uint32_t v) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "0x%08x", v);
    return buf;
}

}  // namespace

namespace {
// A direct-mapped cache in front of find_function. The guest calls through registers relentlessly
// -- 5.9 million times a guest second on Crazy Taxi, one every 34 guest cycles -- and each one was
// a binary search over a few thousand entries followed by a short scan.
//
// Only unambiguous addresses go in, and that is what makes it safe. find_function is not a pure
// function of the address: where a title installs an overlay, several entries share one address and
// the right one is chosen by reading a signature out of guest memory, so the answer there changes
// during the run. register_functions sorts signed entries *before* the unsigned one at the same
// address, so an address whose first entry is unsigned has no overlay at all and its answer is a
// property of the table alone. Those are cached; everything else takes the slow path every time,
// exactly as before.
constexpr std::size_t kFnCacheSize = 1u << 12;
struct FnCacheEntry {
    std::uint32_t phys;
    GuestFn fn;  // null means the slot is empty; only hits are cached
};
FnCacheEntry g_fn_cache[kFnCacheSize]{};

inline std::size_t fn_cache_slot(std::uint32_t phys) noexcept {
    return (phys >> 1) & (kFnCacheSize - 1);  // guest instructions are two-byte aligned
}

// Anything that can change what find_function would answer has to empty this, or a run would keep
// using a translation that is no longer the right one.
void flush_fn_cache() noexcept {
    for (auto& e : g_fn_cache) {
        e.phys = 0;
        e.fn = nullptr;
    }
}

// Which addresses of main memory lie inside any registered function, one bit per halfword. The
// interpreter asks for the function around its address at every jump (its hand-over to translated
// code), and "none" was the slowest answer of all: up to 1,024 entries were walked back for it. In
// Shenmue's Hang On that alone took 62 % of the time (2026-12-24).
constexpr std::uint32_t kRamBase = 0x0C000000u, kRamHalfwords = 0x00800000u;
std::vector<std::uint64_t> g_covered;

void cover(std::uint32_t first, std::uint32_t end) {
    if (g_covered.empty())
        g_covered.resize(kRamHalfwords / 64);
    for (std::uint32_t a = first & ~1u; a < end; a += 2)
        if (const std::uint32_t i = (a - kRamBase) >> 1; a >= kRamBase && i < kRamHalfwords)
            g_covered[i >> 6] |= std::uint64_t{1} << (i & 63u);
}

// True only when no registered function contains `phys`; an address outside main memory is not judged.
bool in_no_function(std::uint32_t phys) noexcept {
    const std::uint32_t i = (phys - kRamBase) >> 1;
    return phys >= kRamBase && i < kRamHalfwords && !g_covered.empty() &&
           !((g_covered[i >> 6] >> (i & 63u)) & 1u);
}

}  // namespace

void register_functions(const FunctionEntry* entries, std::size_t count) noexcept {
    flush_fn_cache();
    // Keyed by physical address so every RAM alias (P0/P1/P2/P3) of an entry resolves in O(log n).
    auto& t = table();
    for (std::size_t i = 0; i < count; ++i)
        t.push_back(FunctionEntry{entries[i].address & 0x1FFFFFFFu, entries[i].fn,
                                  entries[i].signature, entries[i].signature_words,
                                  entries[i].end ? entries[i].end & 0x1FFFFFFFu : 0u,
                                  entries[i].resume});
    for (std::size_t i = 0; i < count; ++i)
        if (entries[i].end)
            cover(entries[i].address & 0x1FFFFFFFu, entries[i].end & 0x1FFFFFFFu);
    // Signed (overlay) entries sort before the unconditional one at the same address.
    std::sort(t.begin(), t.end(), [](const FunctionEntry& a, const FunctionEntry& b) {
        if (a.address != b.address)
            return a.address < b.address;
        return (a.signature != nullptr) > (b.signature != nullptr);
    });
}

namespace {
std::uint32_t g_interp_lo = 0, g_interp_hi = 0;
// Individually hidden functions, in addition to the range. A contiguous range can say "somewhere
// between here and there", which is enough to find a neighbourhood and no more; isolating a bug to
// the function that holds it needs to hide an arbitrary subset, so that a set can be shrunk until
// removing any one member brings the fault back.
std::vector<std::pair<std::uint32_t, std::uint32_t>> g_interp_set;

bool interpreted(std::uint32_t phys) noexcept {
    if (g_interp_lo != g_interp_hi && phys >= g_interp_lo && phys < g_interp_hi)
        return true;
    // Each entry is a whole function, not just its first address: a range hides everything inside
    // a function, including the resume points a non-local return lands on, and a set has to mean
    // the same thing or the two do not answer the same question.
    auto it =
        std::upper_bound(g_interp_set.begin(), g_interp_set.end(), phys,
                         [](std::uint32_t a, const std::pair<std::uint32_t, std::uint32_t>& e) {
                             return a < e.first;
                         });
    if (it == g_interp_set.begin())
        return false;
    --it;
    return phys < it->second;
}
}  // namespace

ReplayScope::ReplayScope(std::uint32_t fn_address, std::uint32_t assumed_mode) noexcept
    : fn_(fn_address), assumed_(assumed_mode), uncaught_(std::uncaught_exceptions()) {
#ifdef DREAM_DEV_INTERPRETER
    if (auto* r = ::dream::devinterp::replay())
        r->enter(fn_, assumed_);
#endif
}

ReplayScope::~ReplayScope() {
#ifdef DREAM_DEV_INTERPRETER
    // A non-local return unwinds through here. Running the interpreter while an exception is in
    // flight would be a second control transfer on top of the first, so the call is abandoned.
    if (std::uncaught_exceptions() != uncaught_)
        return;
    if (auto* r = ::dream::devinterp::replay())
        r->exit(fn_);
#endif
}

void set_interpret_range(std::uint32_t lo, std::uint32_t hi) noexcept {
    g_interp_lo = lo & 0x1FFFFFFFu;
    g_interp_hi = hi & 0x1FFFFFFFu;
    flush_fn_cache();  // hiding a function changes what find_function answers for it
}

void set_interpret_functions(const std::vector<std::pair<std::uint32_t, std::uint32_t>>& fns) {
    g_interp_set.clear();
    g_interp_set.reserve(fns.size());
    for (const auto& [lo, hi] : fns)
        if (hi > lo)
            g_interp_set.push_back({lo & 0x1FFFFFFFu, hi & 0x1FFFFFFFu});
    std::sort(g_interp_set.begin(), g_interp_set.end());
    flush_fn_cache();  // same reason as the range above
}

GuestFn find_function(std::uint32_t address, ::dream::Memory* m) noexcept {
    const std::uint32_t phys = address & 0x1FFFFFFFu;
    FnCacheEntry& slot = g_fn_cache[fn_cache_slot(phys)];
    if (slot.fn != nullptr && slot.phys == phys)
        return slot.fn;
    const auto& t = table();
    if (interpreted(phys))
        return nullptr;
    auto it =
        std::lower_bound(t.begin(), t.end(), phys,
                         [](const FunctionEntry& e, std::uint32_t a) { return e.address < a; });
    for (; it != t.end() && it->address == phys; ++it) {
        if (!it->signature) {
            // Reached only when no signed entry precedes it at this address, so this answer cannot
            // change while the table and the interpret set stand.
            slot.phys = phys;
            slot.fn = it->fn;
            return it->fn;
        }
        if (!m)
            continue;
        bool same = true;
        for (std::uint32_t i = 0; same && i < it->signature_words; ++i)
            same = m->read16(address + 2 * i) == it->signature[i];
        if (same)
            return it->fn;
    }
    return nullptr;
}

namespace {
Hooks* g_hooks = nullptr;
}

void set_hooks(Hooks* h) noexcept {
    g_hooks = h;
}
Hooks* hooks() noexcept {
    return g_hooks;
}

namespace {
// The registered function whose range contains `address` and whose signature (if any) matches
// memory. Ranges can overlap (discovery keeps shared tails as their own functions), so the scan
// walks back from the first entry above the address.
const FunctionEntry* find_containing(std::uint32_t address, ::dream::Memory* m) noexcept {
    const std::uint32_t phys = address & 0x1FFFFFFFu;
    if (in_no_function(phys))
        return nullptr;
    const auto& t = table();
    auto it =
        std::upper_bound(t.begin(), t.end(), phys,
                         [](std::uint32_t a, const FunctionEntry& e) { return a < e.address; });
    for (int n = 0; it != t.begin() && n < 1024; ++n) {
        --it;
        if (!it->end || phys < it->address || phys >= it->end)
            continue;
        if (!it->signature)
            return &*it;
        if (!m)
            continue;
        bool same = true;
        for (std::uint32_t i = 0; same && i < it->signature_words; ++i)
            same = m->read16(it->address + 2 * i) == it->signature[i];
        if (same)
            return &*it;
    }
    return nullptr;
}

// A function that contains `address` strictly inside it (not at its entry) and can be resumed
// there. Discovery can make a loop head inside one function the entry of another (Shenmue's
// fn_0c08e220 is the loop of fn_0c08e1c8), so an interrupt taken at that loop edge saves an SPC
// that is also a function entry. Resumed as a call into the inner function it returned to the
// PR of the interrupted loop (a call-return address inside the loop) and re-ran the loop's end:
// fn_0c08e1c8 then jumped through R2 = 1 (Shenmue at 60 fps, 2026-12-23). Resuming the enclosing
// function at that address runs the same instructions without assuming a call.
// DREAM_RESUME_PREFER_ENTRY=1 restores the old choice (A/B testing).
const FunctionEntry* find_enclosing(std::uint32_t address, ::dream::Memory* m) noexcept {
    static const bool off = std::getenv("DREAM_RESUME_PREFER_ENTRY") != nullptr;
    if (off)
        return nullptr;
    const std::uint32_t phys = address & 0x1FFFFFFFu;
    if (in_no_function(phys))
        return nullptr;
    const auto& t = table();
    auto it =
        std::upper_bound(t.begin(), t.end(), phys,
                         [](std::uint32_t a, const FunctionEntry& e) { return a < e.address; });
    for (int n = 0; it != t.begin() && n < 1024; ++n) {
        --it;
        if (!it->end || !it->resume || phys <= it->address || phys >= it->end)
            continue;
        if (!it->signature)
            return &*it;
        if (!m)
            continue;
        bool same = true;
        for (std::uint32_t i = 0; same && i < it->signature_words; ++i)
            same = m->read16(it->address + 2 * i) == it->signature[i];
        if (same)
            return &*it;
    }
    return nullptr;
}
}  // namespace

namespace {
bool trace_nonlocal() {
    static const bool on = std::getenv("DREAM_TRACE_NONLOCAL") != nullptr;
    return on;
}
}  // namespace

namespace {
std::uint64_t g_nonlocal = 0;
bool g_nonlocal_by_target = false;
std::unordered_map<std::uint32_t, std::uint64_t> g_nonlocal_targets;
}  // namespace
std::uint64_t nonlocal_returns() noexcept { return g_nonlocal; }

TailReturn g_tail_return = [] {
    TailReturn t;
    const char* e = std::getenv("DREAM_TAIL_RETURNS");
    if (e && *e == '0')
        t.on = 0;
    return t;
}();

bool tail_return_fits(const Ctx& c, std::uint32_t tail_to, std::uint32_t pc) noexcept {
    if (!tail_to || c.pr != pc)  // a delay slot that changed PR: nobody after this would know where to go
        return false;
    if (tail_to == kAnyReturn)
        return true;
    if (tail_to != pc || g_tail_return.interpreting)
        return false;
    // Pieces of a guest loop that go round by tail calls lay their host frames on top of each other; the exceptions used to clear them away.
    // In guest time both ways are the same, so one is made whenever the stack has become deep.
    constexpr std::uintptr_t kDeep = 256 * 1024;
    const char here = 0;
    const auto at = reinterpret_cast<std::uintptr_t>(&here);
    if (g_tail_return.host_stack > at && g_tail_return.host_stack - at > kDeep) {
        ++g_tail_return.deep;
        return false;
    }
    ++g_tail_return.frames_gone;
    ++g_tail_return.plain;
    // DREAM_TRACE_TAILS=FROM:TO (testing): these returns in a range of cycles.
    static const auto range = [] {
        unsigned long long from = 1, to = 0;
        if (const char* e = std::getenv("DREAM_TRACE_TAILS"))
            std::sscanf(e, "%llu:%llu", &from, &to);
        return std::pair{from, to};
    }();
    if (c.cycles >= range.first && c.cycles <= range.second)
        std::fprintf(stderr, "tail return: from 0x%08x to 0x%08x (r15 0x%08x, cycles %llu)\n", c.pc, pc, c.r[15],
                     static_cast<unsigned long long>(c.cycles));
    return true;
}

void look_back(Ctx& c, ::dream::Memory& m, std::uint32_t tail_to, std::uint32_t pc) {
    if (tail_to == kAnyReturn || pc == g_tail_return.stop || c.cycles < c.next_event || g_tail_return.looked == c.cycles)
        return;
    c.pc = pc;
    deliver_irq(c, m);
    g_tail_return.looked = c.cycles;
}
void count_nonlocal_targets(bool on) noexcept { g_nonlocal_by_target = on; }
std::vector<std::pair<std::uint32_t, std::uint64_t>> nonlocal_targets() {
    std::vector<std::pair<std::uint32_t, std::uint64_t>> v(g_nonlocal_targets.begin(), g_nonlocal_targets.end());
    std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    return v;
}

void nonlocal_return(Ctx& c, ::dream::Memory&, std::uint32_t pc) {
    ++g_nonlocal;
    if (g_nonlocal_by_target)
        ++g_nonlocal_targets[pc & 0x1FFFFFFFu];
    if (trace_nonlocal())
        std::fprintf(stderr, "nonlocal: rts from pc 0x%08x to 0x%08x (r15 0x%08x)\n", c.pc, pc,
                     c.r[15]);
    c.pc = pc;
    throw NonLocalReturn{pc};
}

namespace {
// Set while resume_at tries the enclosing function for an address that is also an inner
// function's entry. If the enclosing function has no resume point there, it never branches there,
// so the interrupt was taken at the inner function's entry poll: run that function as the call it
// was (dreamcomp, 2026-12-23), rather than handing the address to the interpreter.
thread_local const FunctionEntry* t_inner_entry = nullptr;
thread_local bool t_resumed_as_call = false;
}  // namespace

void resume_miss(Ctx& c, ::dream::Memory& m, std::uint32_t pc) {
    if (t_inner_entry && (pc & 0x1FFFFFFFu) == t_inner_entry->address) {
        const FunctionEntry* f = t_inner_entry;
        t_inner_entry = nullptr;
        t_resumed_as_call = true;
        if (trace_nonlocal())
            std::fprintf(stderr, "resume: 0x%08x has no resume point in the enclosing function: "
                                 "calling its entry\n", pc);
        f->fn(c, m);
        return;
    }
    if (g_hooks) {
        g_hooks->on_resume(c, m, pc);
        return;
    }
    throw std::runtime_error("cannot resume translated code at " + hex(pc));
}

namespace {
ResumeObserver g_resume_observer = nullptr;
// Calls with an exit hook whose host frame is gone, in the order the frames went: the innermost first.
struct OpenExit {
    const char* name;
    ExitHook::Fn fn;
    std::uint32_t pr, r15;
};
thread_local std::vector<OpenExit> t_open_exits;
thread_local std::uint64_t t_late_exits = 0;
constexpr std::size_t kMostOpenExits = 256;  // a guest that never returns from a call leaves its note behind
bool exit_log() {
    static const bool on = std::getenv("DREAM_EXIT_LOG") != nullptr;
    return on;
}
// The guest is at `pc`: did it return from a noted call?
void run_open_exits(Ctx& c, ::dream::Memory& m, std::uint32_t pc) {
    for (;;) {
        const auto at = std::find_if(t_open_exits.begin(), t_open_exits.end(), [&](const OpenExit& e) {
            return ((e.pr ^ pc) & 0x1FFFFFFFu) == 0 && e.r15 == c.r[15];
        });
        if (at == t_open_exits.end())
            return;
        const OpenExit e = *at;
        t_open_exits.erase(at);
        ++t_late_exits;
        if (exit_log())
            std::fprintf(stderr, "exit hook: cycle %llu: %s, its call had been thrown away, runs at the return to 0x%08x (r15 0x%08x)%s\n",
                         static_cast<unsigned long long>(c.cycles), e.name, pc, e.r15, side_running ? ", in a side run" : "");
        e.fn(c, m);
    }
}
}  // namespace
void set_resume_observer(ResumeObserver observer) noexcept { g_resume_observer = observer; }

ExitHook::ExitHook(const Ctx& c, const char* name, Fn fn) noexcept : name_(name), fn_(fn), pr_(c.pr), r15_(c.r[15]) {
    if (t_open_exits.empty())
        return;
    std::erase_if(t_open_exits, [&](const OpenExit& e) {
        if (e.fn != fn || e.pr != pr_ || e.r15 != r15_)
            return false;
        if (exit_log())
            std::fprintf(stderr, "exit hook: cycle %llu: %s begins once more (return to 0x%08x, r15 0x%08x)\n",
                         static_cast<unsigned long long>(c.cycles), name, pr_, r15_);
        return true;
    });
}
ExitHook::~ExitHook() {
    if (!fn_)
        return;
    if (t_open_exits.size() >= kMostOpenExits)
        t_open_exits.erase(t_open_exits.begin());
    t_open_exits.push_back({name_, fn_, pr_, r15_});
}
OpenExitsAside::OpenExitsAside() : kept_(new std::vector<OpenExit>(std::move(t_open_exits))) { t_open_exits.clear(); }
OpenExitsAside::~OpenExitsAside() {
    auto* kept = static_cast<std::vector<OpenExit>*>(kept_);
    t_open_exits = std::move(*kept);
    delete kept;
}
ExitHookCounts exit_hook_counts() noexcept { return {t_late_exits, t_open_exits.size()}; }

// Save states (state_point.h).
namespace {
StatePoint g_state_point = nullptr;
const ExitHookName* g_exit_names = nullptr;
}  // namespace
void set_state_point(StatePoint f) noexcept { g_state_point = f; }
ExitHookName::ExitHookName(const char* name_, Fn fn_) noexcept : name(name_), fn(fn_), next(g_exit_names) { g_exit_names = this; }
void abi_state(StateIo& s) {
    std::uint32_t n = static_cast<std::uint32_t>(t_open_exits.size());
    s(n, t_late_exits, g_tail_return.looked);
    if (s.loading()) {
        t_open_exits.clear();
        g_inside_call = {};
        g_tail_return.target = ~0u;
        t_inner_entry = nullptr;
        t_resumed_as_call = false;
    }
    for (std::uint32_t i = 0; i < n && s.ok(); ++i) {
        OpenExit e{};
        if (!s.loading())
            e = t_open_exits[i];
        std::string name = e.name ? e.name : "";
        s.text(name);
        s(e.pr, e.r15);
        if (!s.loading() || !s.ok())
            continue;
        const ExitHookName* h = g_exit_names;
        while (h && name != h->name) h = h->next;
        if (!h) {
            s.error = "an exit hook of the state is not known in this version: " + name;
            return;
        }
        t_open_exits.push_back({h->name, h->fn, e.pr, e.r15});
    }
}

void resume_at(Ctx& c, ::dream::Memory& m, std::uint32_t pc) {
    if (!t_open_exits.empty())
        run_open_exits(c, m, pc);
    if (g_resume_observer)
        g_resume_observer(c, m, pc);
    if (trace_nonlocal()) {
        const FunctionEntry* e = find_containing(pc, &m);
        std::fprintf(stderr, "resume: 0x%08x -> %s 0x%08x (pr 0x%08x r15 0x%08x)\n", pc,
                     e ? (e->address == (pc & 0x1FFFFFFFu) ? "entry" : "inside") : "untranslated",
                     e ? e->address : 0u, c.pr, c.r[15]);
    }
    c.pc = pc;
    const std::uint32_t phys = pc & 0x1FFFFFFFu;
    if (!interpreted(phys)) {
        if (const FunctionEntry* e = find_containing(pc, &m)) {
            if (e->address == phys) {
                if (const FunctionEntry* g = find_enclosing(pc, &m)) {
                    if (trace_nonlocal())
                        std::fprintf(stderr, "resume: 0x%08x is an entry and inside 0x%08x: resuming there\n",
                                     pc, g->address);
                    struct Clear {
                        ~Clear() { t_inner_entry = nullptr; }
                    } clear;
                    t_inner_entry = e;
                    g->resume(c, m, pc);
                    return;
                }
                e->fn(c, m);
                return;
            }
            if (e->resume) {
                e->resume(c, m, pc);
                return;
            }
        }
    }
    resume_miss(c, m, pc);
}

namespace {
template <typename Start>
void run_guest_impl(Ctx& c, ::dream::Memory& m, Start start, const std::uint32_t stop_pr,
                    std::uint32_t pc = 0, bool resumed = false) {
    const OwnFrames frames(stop_pr);
    for (;;) {
        try {
            if (!resumed) {
                start();
                return;  // the entry function returned through PR, as translated code does
            }
            // After a non-local return the host stack no longer mirrors the guest's: every return
            // comes back here and continues at PR.
            // Resumed at a translated function's entry (a task switch taken at its entry poll),
            // the function runs as a call and returns to the PR it was entered with. PR afterwards
            // is not always that: code that keeps its return address in a register and returns
            // through it leaves PR at its last call's return address (Shenmue's 0x0C08EF5C,
            // reached from 0x0C0B2856, left PR = 0x0C08EDB2; continuing there re-ran a function
            // tail and jumped to 0x80000000). The interpreter's hand-over makes the same choice.
            const std::uint32_t pr_in = c.pr;
            const std::uint32_t phys = pc & 0x1FFFFFFFu;
            const FunctionEntry* e = interpreted(phys) ? nullptr : find_containing(pc, &m);
            const bool plain_entry = e && e->address == phys && !find_enclosing(pc, &m);
            t_resumed_as_call = false;
            resume_at(c, m, pc);
            const bool at_entry = plain_entry || t_resumed_as_call;
            t_resumed_as_call = false;
            const std::uint32_t next = at_entry ? pr_in : c.pr;
            if (next == stop_pr) {
                run_open_exits(c, m, next);
                return;
            }
            if (trace_nonlocal())
                std::fprintf(
                    stderr,
                    "run_guest: resumed code returned (pc 0x%08x), continuing at %s 0x%08x\n", c.pc,
                    at_entry ? "entry pr" : "pr", next);
            pc = next;
        } catch (const NonLocalReturn& n) {
            if (n.pc == stop_pr) {
                run_open_exits(c, m, n.pc);
                return;
            }
            pc = n.pc;
            resumed = true;
            if (g_state_point && !side_running)
                pc = g_state_point(c, m, pc);  // may throw what ends the run
        }
    }
}
}  // namespace

void run_guest(Ctx& c, ::dream::Memory& m, std::uint32_t entry) {
    run_guest_impl(c, m, [&] { call_indirect(c, m, entry); }, c.pr);
}

void run_guest(Ctx& c, ::dream::Memory& m, GuestFn entry) {
    run_guest_impl(c, m, [&] { entry(c, m); }, c.pr);
}

void resume_guest(Ctx& c, ::dream::Memory& m, std::uint32_t pc, std::uint32_t stop_pr) {
    // Called from inside a run: what that run has noted about its own resume is put back however this ends.
    struct Kept {
        const FunctionEntry* inner = t_inner_entry;
        bool as_call = t_resumed_as_call;
        ~Kept() {
            t_inner_entry = inner;
            t_resumed_as_call = as_call;
        }
    } kept;
    t_inner_entry = nullptr;
    run_guest_impl(c, m, [] {}, stop_pr, pc, true);
}

const FunctionEntry* find_translated_containing(std::uint32_t address, ::dream::Memory* m) noexcept {
    if (interpreted(address & 0x1FFFFFFFu))
        return nullptr;
    return find_containing(address, m);
}

InsideCall g_inside_call;

void call_miss(Ctx& c, ::dream::Memory& m, std::uint32_t pc) {
    if (!g_hooks)
        throw std::runtime_error("untranslated call target " + hex(pc) + " inside a translated function");
    set_inside_call(pc);  // the function's entry has looked for interrupts already, or did not have to
    g_hooks->on_untranslated(c, m, pc);
}

void call_indirect(Ctx& c, ::dream::Memory& m, std::uint32_t target) {
    if (GuestFn fn = find_function(target, &m)) {
        fn(c, m);
        return;
    }
    // A call or jump through a register that lands *inside* an already-translated function. That
    // is an ordinary thing for SH-4 code to do and it is not a missing translation: the block is
    // compiled, it simply is not a function entry and so has no row of its own in the table. The
    // function's resume entry can start at any of its block starts, which is the same door a
    // non-local return comes through.
    //
    // Without this, the only way to reach such a block was to name it in the game's TOML as an
    // extra discovery seed -- which gives it top rank, makes the enclosing function's branch to it
    // "foreign" (translator/src/analysis/discover.cpp), and truncates that function. Crazy Taxi's
    // display-list builder was split that way and produced corrupt texture control words: 152
    // texture decode failures against none. Reaching the block is the runtime's job, not the
    // config's.
    const std::uint32_t phys = target & 0x1FFFFFFFu;
    if (!interpreted(phys)) {
        if (const FunctionEntry* e = find_containing(target, &m); e && e->resume) {
            c.pc = target;
            g_inside_call.middle = phys;
            // resume() dispatches on its own block starts and calls resume_miss for anything else,
            // so a target that is inside the range but not a block start still faults honestly
            // rather than running from the wrong place.
            e->resume(c, m, target);
            return;
        }
    }
    if (g_hooks) {
        g_hooks->on_untranslated(c, m, target);
        return;
    }
    throw std::runtime_error("untranslated call target " + hex(target) + " from pc " + hex(c.pc));
}

void deliver_irq(Ctx& c, ::dream::Memory& m) {
    if (g_hooks) {
        g_hooks->on_poll(c, m);
        return;
    }
    c.next_event = ~std::uint64_t{0};  // the bare harness never raises interrupts
}

void trapa(Ctx& c, ::dream::Memory& m, std::uint32_t imm) {
    if (g_hooks) {
        g_hooks->on_trapa(c, m, imm);
        return;
    }
    throw std::runtime_error("TRAPA #" + std::to_string(imm) + " at " + hex(c.pc) +
                             " (no exception model in the bare harness)");
}

bool rte(Ctx& c, ::dream::Memory& m) {
    if (g_hooks) {
        const bool unwind = g_hooks->in_exception_frame();
        g_hooks->on_rte(c, m);
        return unwind;
    }
    // The bare harness delivers no exceptions, so an RTE can only be a jump.
    write_sr(c, c.ssr);
    c.pc = c.spc;
    return false;
}

void unimplemented(Ctx& c, std::uint32_t raw, std::uint32_t pc) {
    // The registers too (dreamcomp): a jump to a non-code address arrives here, and pr/r15 and
    // the register that held the target are the only trace of where it came from.
    char buf[320];
    std::snprintf(buf, sizeof buf,
                  "unimplemented instruction 0x%04x at 0x%08x (pr %08x r15 %08x; r0-r7 %08x %08x "
                  "%08x %08x %08x %08x %08x %08x; r8-r14 %08x %08x %08x %08x %08x %08x %08x)",
                  raw, pc, c.pr, c.r[15], c.r[0], c.r[1], c.r[2], c.r[3], c.r[4], c.r[5], c.r[6],
                  c.r[7], c.r[8], c.r[9], c.r[10], c.r[11], c.r[12], c.r[13], c.r[14]);
    c.pc = pc;
    throw std::runtime_error(buf);
}

// DREAM_TRACE_RETURNS=path: one line per guest return with the rts address and the register
// state, from translated code built with --trace and from the dev interpreter alike, so the two
// runs of a title can be diffed to the first divergent return (docs/runtime-devinterp.md).
void trace_return(Ctx& c, ::dream::Memory&, std::uint32_t rts_pc) {
    static FILE* out = [] {
        const char* path = std::getenv("DREAM_TRACE_RETURNS");
        // "-" writes to stderr, interleaved with DREAM_TRACE_NONLOCAL's task-switch lines.
        if (path && path[0] == '-' && !path[1])
            return stderr;
        return path ? std::fopen(path, "w") : nullptr;
    }();
    // DREAM_TRACE_RETURNS_FROM=cycles: write nothing before that guest cycle count, so a fault
    // thousands of frames in can be diffed without tens of gigabytes of trace before it.
    static const std::uint64_t from = [] {
        const char* v = std::getenv("DREAM_TRACE_RETURNS_FROM");
        return v ? static_cast<std::uint64_t>(std::strtoull(v, nullptr, 0)) : std::uint64_t{0};
    }();
    if (!out || c.cycles < from)
        return;
    std::fprintf(out, "%08x", rts_pc);
    for (int i = 0; i < 16; ++i) std::fprintf(out, " %08x", c.r[i]);
    std::fprintf(out, " %08x %08x\n", c.pr, read_sr(c));
}

}  // namespace dream::sh4
