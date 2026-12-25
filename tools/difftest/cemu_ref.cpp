#include "Cafe/HW/Espresso/PPCState.h"
#include "difftest_state.h"

void PPCInterpreterSlim_executeInstruction(PPCInterpreter_t* hCPU);

extern "C" void ref_step(DtState* s) {
    static PPCInterpreter_t cpu;
    static PPCInterpreterGlobal_t glob;
    memset(&cpu, 0, sizeof(cpu));
    cpu.global = &glob;
    for (int i = 0; i < 32; i++) {
        cpu.gpr[i] = s->r[i];
        cpu.fpr[i].fp0int = s->f0[i];
        cpu.fpr[i].fp1int = s->f1[i];
        cpu.cr[i] = s->cr[i];
    }
    cpu.xer_ca = s->ca; cpu.xer_so = s->so; cpu.xer_ov = s->ov;
    cpu.spr.LR = s->lr; cpu.spr.CTR = s->ctr;
    for (int i = 0; i < 8; i++) cpu.spr.UGQR[i] = s->gqr[i];
    cpu.fpscr = s->fpscr;
    cpu.sprExtended.msr = 0x2000 | 0x8000;
    cpu.LSQE = 1; cpu.PSE = 1;
    cpu.instructionPointer = s->ip;
    PPCInterpreterSlim_executeInstruction(&cpu);
    for (int i = 0; i < 32; i++) {
        s->r[i] = cpu.gpr[i];
        s->f0[i] = cpu.fpr[i].fp0int;
        s->f1[i] = cpu.fpr[i].fp1int;
        s->cr[i] = cpu.cr[i];
    }
    s->ca = cpu.xer_ca; s->so = cpu.xer_so; s->ov = cpu.xer_ov;
    s->lr = cpu.spr.LR; s->ctr = cpu.spr.CTR;
    s->fpscr = cpu.fpscr;
}

#include "Cafe/HW/Espresso/Debugger/GDBStub.h"
void PPCInterpreter_virtualHLE(PPCInterpreter_t*, unsigned int) {}
void debugger_enterTW(PPCInterpreter_t*, bool) {}
void GDBServer::HandleTrapInstruction(PPCInterpreter_t*) {}
uint8* memory_base = nullptr;
uint8* memory_getPointerFromVirtualOffset(uint32 v) { return memory_base + v; }
uint8* memory_getPointerFromVirtualOffsetAllowNull(uint32 v) { return v ? memory_base + v : nullptr; }
uint8* memory_getPointerFromPhysicalOffset(uint32 p) { return memory_base + p; }
uint32 memory_getVirtualOffsetFromPointer(void* ptr) { return (uint32)((uint8*)ptr - memory_base); }
bool PPCRecompiler_attemptEnter(PPCInterpreter_t*, uint32) { return false; }
uint64 PPCTimer_getFromRDTSC() { return 0; }
namespace coreinit { void codeGenHandleICBI(uint32) {} }
void LatteBufferCache_notifyDCFlush(uint32, uint32) {}
uint32 RPLLoader_MakePPCCallable(void (*)(PPCInterpreter_t*)) { return 0; }
bool cemuLog_log(LogType, std::string_view) { return false; }
