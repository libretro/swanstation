#pragma once
#include "bus.h"
#include "cpu_code_cache.h"
#include "cpu_types.h"

namespace CPU {
struct CodeBlock;
struct CodeBlockInstruction;

namespace Recompiler::Thunks {

//////////////////////////////////////////////////////////////////////////
// Trampolines for calling back from the JIT
// Needed because we can't cast member functions to void*...
// TODO: Abuse carry flag or something else for exception
//////////////////////////////////////////////////////////////////////////
bool InterpretInstruction();
bool InterpretInstructionPGXP();

void ResolveBranch(CodeBlock* block, void* host_pc, void* host_resolve_pc, uint32_t host_pc_size);

} // namespace Recompiler::Thunks

} // namespace CPU
