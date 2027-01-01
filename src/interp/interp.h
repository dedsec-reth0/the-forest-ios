// x86-32 interpreter for guest code that has no recompiled C: above all the machine code Mono's JIT writes into guest
// memory, which stays plain data here (no executable pages, so iOS accepts it). It is the reference and the fallback;
// code translated ahead of time takes over function by function through InterpHost::external.
#pragma once
#include "runtime.h"

struct InterpHost {
    // True when `target` is served by the host (an import thunk or recompiled code). `call` then runs it: it pops the
    // guest return address into c->ret_target like every RecompFn.
    bool (*external)(Ctx* c, uint32_t target);
    void (*call)(Ctx* c, uint32_t target);
    bool (*entry)(Ctx* c, uint32_t target);  // the same question for the target of a ret
    // A guest CPU exception (Windows code) at `pc`; c holds the state before the instruction. Returns the pc to go on at.
    uint32_t (*fault)(Ctx* c, uint32_t pc, uint32_t code, uint32_t address);
    // Called at calls, returns and backward jumps while g_interp_poll is not zero (another thread wants this one stopped).
    void (*poll)(Ctx* c, uint32_t pc);
    void (*unsupported)(Ctx* c, uint32_t pc);
};
extern InterpHost g_interp_host;
extern volatile int g_interp_poll;

// Control left an activation other than by its own return: Mono restoring a context after a throw, or an SEH handler
// jumping into its function. Thrown through the host frames in between; the activation that owns the stack goes on.
struct InterpNonLocal {
    Ctx state;
    uint32_t pc;
};

// Runs guest code at `pc` until it returns to the address at [esp] (RecompFn convention).
extern "C" void InterpRun(Ctx* c, uint32_t pc);
// The same; `external`: pc is served by InterpHost::call.
void InterpEnter(Ctx* c, uint32_t pc, bool external);
// Executes one instruction and returns the next pc (tests).
uint32_t InterpStep(Ctx* c, uint32_t pc);
