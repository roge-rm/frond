#ifndef _PATCH_DISPATCH_H_
#define _PATCH_DISPATCH_H_

#include <cstdint>

#include "CPU.h"

typedef bool (*HeadpatchF)(void* ctx, uint32_t syscall, uint32_t* registers);
typedef void (*TailpatchF)(void* ctx, uint32_t syscall, const uint32_t* registersAtinvocation,
                           uint32_t* registers);

struct PatchDispatch;
struct ArmCpu;

struct PatchDispatch* initPatchDispatch();

bool patchDispatchCanTrackTail(PatchDispatch* pd);
// Whether LDR R12, [R9, #-table] then LDR PC, [R12, #offset] reaches a patched syscall.
bool patchDispatchHasPatch(struct PatchDispatch* pd, uint32_t table, uint32_t offset);
// Whether no syscall has a patch, so the dispatch loads mean nothing here.
bool patchDispatchEmpty(const struct PatchDispatch* pd);

void destroyPatchDispatch(struct PatchDispatch* pd);
void patchDispatchReset(struct PatchDispatch* pd);

void patchDispatchOnLoadR12FromR9(struct PatchDispatch* pd, int32_t offset);
void patchDispatchOnLoadPcFromR12(struct PatchDispatch* pd, int32_t offset, uint32_t* registers);
void patchOnBeforeExecute(struct PatchDispatch* pd, uint32_t* registers);
// Whether patchOnBeforeExecute has tail patches to look for.
bool patchDispatchTailpatchPending(const struct PatchDispatch* pd);

void patchDispatchAddPatch(struct PatchDispatch* pd, uint32_t syscall, HeadpatchF headpatch,
                           TailpatchF tailpatch, void* ctx);

void patchDispatchSetCpu(struct PatchDispatch* pd, struct ArmCpu* cpu);

template <typename T>
void patchDispatchSave(struct PatchDispatch* pd, T& savestate);

template <typename T>
void patchDispatchLoad(struct PatchDispatch* pd, T& savestate);

#endif  // _PATCH_DISPATCH_H_
