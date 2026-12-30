// Where a save state can be taken or loaded (dreamcomp, 2026-12-26). After a non-local return (every task switch of the game is one) the
// program's own stack holds nothing of the game any more: the run loop goes on at an address, with everything in the registers and the
// console's memory. That is the moment. Apart from abi.h because the translated game includes that one.
#pragma once

#include <cstdint>

#include "dream/runtime/memory.h"
#include "dream/runtime/sh4/ctx.h"
#include "dream/runtime/state_io.h"

namespace dream::sh4 {

// Called at every clean point of the outermost run loop (not in a side run) with the address the game goes on at; gives back the address
// to go on at: another one after a state was loaded. nullptr: nobody.
using StatePoint = std::uint32_t (*)(Ctx& c, ::dream::Memory& m, std::uint32_t pc);
void set_state_point(StatePoint f) noexcept;

// What the calling rules keep beside the registers: calls that were open when their frames were thrown away and whose exit hook still has
// to run (by the hook's name), and when a return last looked for interrupts.
void abi_state(StateIo& s);

// The exit hooks by name, filled in by DC_HOOK_EXIT (include/dreamcomp/hook.h).
struct ExitHookName {
    using Fn = void (*)(Ctx& c, ::dream::Memory& m);
    ExitHookName(const char* name, Fn fn) noexcept;
    const char* name;
    Fn fn;
    const ExitHookName* next;
};

}  // namespace dream::sh4
