#include "cpu_code_cache.h"
#include "bus.h"
#include "common/log.h"
#include "cpu_core.h"
#include "cpu_core_private.h"
#include "settings.h"
#include "system.h"
#include "timing_event.h"
#include <algorithm>
#include <cstring>
Log_SetChannel(CPU::CodeCache);

#ifdef WITH_RECOMPILER
#include "cpu_recompiler_code_generator.h"
#endif

namespace CPU::CodeCache {

static constexpr bool USE_BLOCK_LINKING = true;

// Fall blocks back to interpreter if we recompile more than 20 times within 100 frames.
static constexpr uint32_t RECOMPILE_FRAMES_TO_FALL_BACK_TO_INTERPRETER = 100;
static constexpr uint32_t RECOMPILE_COUNT_TO_FALL_BACK_TO_INTERPRETER = 20;
static constexpr uint32_t INVALIDATE_THRESHOLD_TO_DISABLE_LINKING = 10;

#ifdef WITH_RECOMPILER

// Currently remapping the code buffer doesn't work in macOS or Haiku.
// The Switch's system gives the memory.
#if !defined(__HAIKU__) && !defined(__APPLE__) && !defined(HOST_SWITCH)
#define USE_STATIC_CODE_BUFFER 1
#endif

#if defined(CPU_AARCH32) || defined(HOST_SWITCH)
// Use a smaller code buffer size on AArch32 to have a better chance of being in range.
// The Switch 2 needs all of it twice.
static constexpr uint32_t RECOMPILER_CODE_CACHE_SIZE = 16 * 1024 * 1024;
static constexpr uint32_t RECOMPILER_FAR_CODE_CACHE_SIZE = 8 * 1024 * 1024;
#else
static constexpr uint32_t RECOMPILER_CODE_CACHE_SIZE = 32 * 1024 * 1024;
static constexpr uint32_t RECOMPILER_FAR_CODE_CACHE_SIZE = 16 * 1024 * 1024;
#endif
#define CODE_WRITE_FAULT_THRESHOLD_FOR_SLOWMEM 10

#ifdef USE_STATIC_CODE_BUFFER
static constexpr uint32_t RECOMPILER_GUARD_SIZE = 4096;
alignas(Recompiler::CODE_STORAGE_ALIGNMENT) static uint8_t
  s_code_storage[RECOMPILER_CODE_CACHE_SIZE + RECOMPILER_FAR_CODE_CACHE_SIZE];
#endif

static jit_code_buffer_t s_code_buffer;
static FastMapTable s_fast_map[FAST_MAP_TABLE_COUNT];
static std::unique_ptr<CodeBlock::HostCodePointer[]> s_fast_map_pointers;

static DispatcherFunction s_asm_dispatcher;
static SingleBlockDispatcherFunction s_single_block_asm_dispatcher;

static FastMapTable DecodeFastMapPointer(uint32_t slot, FastMapTable ptr)
{
  if constexpr (sizeof(void*) == 8)
    return reinterpret_cast<FastMapTable>(reinterpret_cast<uint8_t*>(ptr) + (static_cast<uint64_t>(slot) << 17));
  return reinterpret_cast<FastMapTable>(reinterpret_cast<uint8_t*>(ptr) + (slot << 16));
}

static FastMapTable EncodeFastMapPointer(uint32_t slot, FastMapTable ptr)
{
  if constexpr (sizeof(void*) == 8)
    return reinterpret_cast<FastMapTable>(reinterpret_cast<uint8_t*>(ptr) - (static_cast<uint64_t>(slot) << 17));
  else
    return reinterpret_cast<FastMapTable>(reinterpret_cast<uint8_t*>(ptr) - (slot << 16));
}

static CodeBlock::HostCodePointer* OffsetFastMapPointer(FastMapTable fake_ptr, uint32_t pc)
{
  uint8_t* fake_byte_ptr = reinterpret_cast<uint8_t*>(fake_ptr);
  if constexpr (sizeof(void*) == 8)
    return reinterpret_cast<CodeBlock::HostCodePointer*>(fake_byte_ptr + (static_cast<uint64_t>(pc) << 1));
  else
    return reinterpret_cast<CodeBlock::HostCodePointer*>(fake_byte_ptr + pc);
}

static void CompileDispatcher();
static void FastCompileBlockFunction();
static void InvalidCodeFunction();

static constexpr uint32_t GetTableCount(uint32_t start, uint32_t end)
{
  return ((end >> FAST_MAP_TABLE_SHIFT) - (start >> FAST_MAP_TABLE_SHIFT)) + 1;
}

static void AllocateFastMapTables(uint32_t start, uint32_t end, FastMapTable& table_ptr)
{
  const uint32_t start_slot = start >> FAST_MAP_TABLE_SHIFT;
  const uint32_t count = GetTableCount(start, end);
  for (uint32_t i = 0; i < count; i++)
  {
    const uint32_t slot = start_slot + i;

    s_fast_map[slot] = EncodeFastMapPointer(slot, table_ptr);
    table_ptr += FAST_MAP_TABLE_SIZE;
  }
}

static void AllocateFastMap()
{
  static constexpr VirtualMemoryAddress ranges[][2] = {
    {0x00000000, 0x00800000}, // RAM
    {0x1F000000, 0x1F800000}, // EXP1
    {0x1FC00000, 0x1FC80000}, // BIOS

    {0x80000000, 0x80800000}, // RAM
    {0x9F000000, 0x9F800000}, // EXP1
    {0x9FC00000, 0x9FC80000}, // BIOS

    {0xA0000000, 0xA0800000}, // RAM
    {0xBF000000, 0xBF800000}, // EXP1
    {0xBFC00000, 0xBFC80000}  // BIOS
  };

  uint32_t num_tables = 1; // unreachable table
  for (uint32_t i = 0; i < countof(ranges); i++)
    num_tables += GetTableCount(ranges[i][0], ranges[i][1]);

  const uint32_t num_slots = FAST_MAP_TABLE_SIZE * num_tables;
  if (!s_fast_map_pointers)
    s_fast_map_pointers = std::make_unique<CodeBlock::HostCodePointer[]>(num_slots);

  FastMapTable table_ptr = s_fast_map_pointers.get();

  // Fill the first table with invalid/unreachable.
  for (uint32_t i = 0; i < FAST_MAP_TABLE_SIZE; i++)
    table_ptr[i] = InvalidCodeFunction;

  // And the remaining with block compile pointers.
  for (uint32_t i = FAST_MAP_TABLE_SIZE; i < num_slots; i++)
    table_ptr[i] = FastCompileBlockFunction;

  // Mark everything as unreachable to begin with.
  for (uint32_t i = 0; i < FAST_MAP_TABLE_COUNT; i++)
    s_fast_map[i] = EncodeFastMapPointer(i, table_ptr);
  table_ptr += FAST_MAP_TABLE_SIZE;

  // Allocate ranges.
  for (uint32_t i = 0; i < countof(ranges); i++)
    AllocateFastMapTables(ranges[i][0], ranges[i][1], table_ptr);
}

static void ResetFastMap()
{
  if (!s_fast_map_pointers)
    return;

  for (uint32_t i = 0; i < FAST_MAP_TABLE_COUNT; i++)
  {
    FastMapTable ptr = DecodeFastMapPointer(i, s_fast_map[i]);
    if (ptr == s_fast_map_pointers.get())
      continue;

    for (uint32_t j = 0; j < FAST_MAP_TABLE_SIZE; j++)
      ptr[j] = FastCompileBlockFunction;
  }
}

static void FreeFastMap()
{
  std::memset(s_fast_map, 0, sizeof(s_fast_map));
  s_fast_map_pointers.reset();
}

static void SetFastMap(uint32_t pc, CodeBlock::HostCodePointer function)
{
  if (!s_fast_map_pointers)
    return;

  const uint32_t slot = pc >> FAST_MAP_TABLE_SHIFT;
  FastMapTable encoded_ptr = s_fast_map[slot];

  CodeBlock::HostCodePointer* ptr = OffsetFastMapPointer(encoded_ptr, pc);
  *ptr = function;
}

#endif

using BlockMap = std::unordered_map<uint32_t, CodeBlock*>;
using HostCodeMap = std::map<CodeBlock::HostCodePointer, CodeBlock*>;

/// Returns the block key for the current execution state.
static CodeBlockKey GetNextBlockKey();

/// Looks up the block in the cache if it's already been compiled.
static CodeBlock* LookupBlock(CodeBlockKey key, bool allow_flush);

/// Can the current block execute? This will re-validate the block if necessary.
/// The block can also be flushed if recompilation failed, so ignore the pointer if false is returned.
static bool RevalidateBlock(CodeBlock* block, bool allow_flush);

static bool CompileBlock(CodeBlock* block, bool allow_flush);
static void RemoveReferencesToBlock(CodeBlock* block);
static void AddBlockToPageMap(CodeBlock* block);
static void RemoveBlockFromPageMap(CodeBlock* block);

/// Link block from to to. Returns the successor index.
static void LinkBlock(CodeBlock* from, CodeBlock* to, void* host_pc, void* host_resolve_pc, uint32_t host_pc_size);

/// Unlink all blocks which point to this block, and any that this block links to.
static void UnlinkBlock(CodeBlock* block);

static void ClearState();

static BlockMap s_blocks;
static std::array<std::vector<CodeBlock*>, RAM_MAX_NUM_PAGES> m_ram_block_map;

#ifdef WITH_RECOMPILER
static HostCodeMap s_host_code_map;

static void AddBlockToHostCodeMap(CodeBlock* block);
static void RemoveBlockFromHostCodeMap(CodeBlock* block);

static bool InitializeFastmem();
static void ShutdownFastmem();
static bool LUTPageFaultHandler(void* exception_pc, void* fault_address, bool is_write);
#ifdef WITH_MMAP_FASTMEM
static bool MMapPageFaultHandler(void* exception_pc, void* fault_address, bool is_write);
#endif
#endif // WITH_RECOMPILER

#ifdef WITH_RECOMPILER
// Without memory for code the cached interpreter runs, without page faults the recompiler goes without fastmem.
static void InitializeRecompiler()
{
  if (!SETTINGS_USING_RECOMPILER())
    return;

#ifdef USE_STATIC_CODE_BUFFER
  const bool has_buffer = jit_code_buffer_initialize(&s_code_buffer, s_code_storage, sizeof(s_code_storage),
                                                     RECOMPILER_FAR_CODE_CACHE_SIZE, RECOMPILER_GUARD_SIZE);
#else
  const bool has_buffer = false;
#endif
  if (!has_buffer &&
      !jit_code_buffer_allocate(&s_code_buffer, RECOMPILER_CODE_CACHE_SIZE, RECOMPILER_FAR_CODE_CACHE_SIZE))
  {
    Log_ErrorPrintf("No memory for the recompiler's code, using the cached interpreter");
    g_settings.cpu_execution_mode = CPU_EXECUTION_MODE_CACHED_INTERPRETER;
    return;
  }

  AllocateFastMap();

  if (SETTINGS_USING_FASTMEM() && !InitializeFastmem())
    g_settings.cpu_fastmem_mode = CPU_FASTMEM_MODE_DISABLED;

  CompileDispatcher();
  ResetFastMap();
}
#endif

void Initialize()
{
#ifdef WITH_RECOMPILER
  InitializeRecompiler();
#endif
}

void ClearState()
{
  bus_clear_ram_code_pages();
  for (auto& it : m_ram_block_map)
    it.clear();

  for (const auto& it : s_blocks)
    delete it.second;

  s_blocks.clear();
#ifdef WITH_RECOMPILER
  s_host_code_map.clear();
  jit_code_buffer_reset(&s_code_buffer);
  ResetFastMap();
#endif
}

void Shutdown()
{
  ClearState();
#ifdef WITH_RECOMPILER
  ShutdownFastmem();
  FreeFastMap();
  jit_code_buffer_destroy(&s_code_buffer);
#endif
}

template<PGXPMode pgxp_mode>
static void ExecuteImpl()
{
  CodeBlockKey next_block_key;

  g_using_interpreter = false;
  g_state.frame_done = false;

  while (!g_state.frame_done)
  {
    if (HasPendingInterrupt())
    {
      cpu_safe_read_instruction(g_state.regs.pc, &g_state.next_instruction.bits);
      DispatchInterrupt();
    }

    timing_events_update_cpu_downcount();

    next_block_key = GetNextBlockKey();
    while (g_state.pending_ticks < g_state.downcount)
    {
      CodeBlock* block = LookupBlock(next_block_key, true);
      if (!block)
      {
        InterpretUncachedBlock<pgxp_mode>();
        next_block_key = GetNextBlockKey();
        continue;
      }

    reexecute_block:
      if (g_settings.cpu_recompiler_icache)
        cpu_check_icache_tags(block->icache_line_count, block->uncached_fetch_ticks);

      InterpretCachedBlock<pgxp_mode>(*block);

      if (g_state.pending_ticks >= g_state.downcount)
        break;
      else if (!USE_BLOCK_LINKING)
        continue;

      next_block_key = GetNextBlockKey();
      if (next_block_key.bits == block->key.bits)
      {
        // we can jump straight to it if there's no pending interrupts
        // ensure it's not a self-modifying block
        if (!block->invalidated || RevalidateBlock(block, true))
          goto reexecute_block;
      }
      else if (!block->invalidated)
      {
        // Try to find an already-linked block.
        // TODO: Don't need to dereference the block, just store a pointer to the code.
        for (const CodeBlock::LinkInfo& li : block->link_successors)
        {
          CodeBlock* linked_block = li.block;
          if (linked_block->key.bits == next_block_key.bits)
          {
            if (linked_block->invalidated && !RevalidateBlock(linked_block, true))
            {
              // CanExecuteBlock can result in a block flush, so stop iterating here.
              break;
            }

            // Execute the linked block
            block = linked_block;
            goto reexecute_block;
          }
        }

        // No acceptable blocks found in the successor list, try a new one.
        CodeBlock* next_block = LookupBlock(next_block_key, false);
        if (next_block)
        {
          // Link the previous block to this new block if we find a new block.
          LinkBlock(block, next_block, nullptr, nullptr, 0);
          block = next_block;
          goto reexecute_block;
        }
      }
    }

    timing_events_run();
  }

  // in case we switch to interpreter...
  g_state.regs.npc = g_state.regs.pc;
}

void Execute()
{
  if (g_settings.gpu_pgxp_enable)
  {
    if (g_settings.gpu_pgxp_cpu)
      ExecuteImpl<PGXP_MODE_CPU>();
    else
      ExecuteImpl<PGXP_MODE_MEMORY>();
  }
  else
  {
    ExecuteImpl<PGXP_MODE_DISABLED>();
  }
}

#ifdef WITH_RECOMPILER

void CompileDispatcher()
{
  jit_code_buffer_write_protect(false);

  {
    Recompiler::CodeGenerator cg(&s_code_buffer);
    s_asm_dispatcher = cg.CompileDispatcher();
  }
  {
    Recompiler::CodeGenerator cg(&s_code_buffer);
    s_single_block_asm_dispatcher = cg.CompileSingleBlockDispatcher();
  }

  jit_code_buffer_write_protect(true);
}

FastMapTable* GetFastMapPointer()
{
  return s_fast_map;
}

void ExecuteRecompiler()
{
  g_using_interpreter = false;
  g_state.frame_done = false;

  s_asm_dispatcher();

  // in case we switch to interpreter...
  g_state.regs.npc = g_state.regs.pc;
}

#endif

void Reinitialize()
{
  ClearState();

#ifdef WITH_RECOMPILER

  ShutdownFastmem();
  jit_code_buffer_destroy(&s_code_buffer);

  InitializeRecompiler();
#endif
}

void Flush()
{
  ClearState();
#ifdef WITH_RECOMPILER
  if (SETTINGS_USING_RECOMPILER())
    CompileDispatcher();
#endif
}

CodeBlockKey GetNextBlockKey()
{
  CodeBlockKey key = {};
  key.SetPC(g_state.regs.pc);
  key.user_mode = InUserMode();
  return key;
}

// assumes it has already been unlinked
static void FallbackExistingBlockToInterpreter(CodeBlock* block)
{
  // Replace with null so we don't try to compile it again.
  s_blocks.emplace(block->key.bits, nullptr);
  delete block;
}

CodeBlock* LookupBlock(CodeBlockKey key, bool allow_flush)
{
  BlockMap::iterator iter = s_blocks.find(key.bits);
  if (iter != s_blocks.end())
  {
    // ensure it hasn't been invalidated
    CodeBlock* existing_block = iter->second;
    if (!existing_block || !existing_block->invalidated)
      return existing_block;

    // if compilation fails or we're forced back to the interpreter, bail out
    if (RevalidateBlock(existing_block, allow_flush))
      return existing_block;
    else
      return nullptr;
  }

  CodeBlock* block = new CodeBlock(key);
  block->recompile_frame_number = g_system.frame_number;

  if (CompileBlock(block, allow_flush))
  {
    // add it to the page map if it's in ram
    AddBlockToPageMap(block);

#ifdef WITH_RECOMPILER
    SetFastMap(block->GetPC(), block->host_code);
    AddBlockToHostCodeMap(block);
#endif
  }
  else
  {
    Log_ErrorPrintf("Failed to compile block at PC=0x%08X", key.GetPC());
    delete block;
    block = nullptr;
  }

  if (block || allow_flush)
    s_blocks.emplace(key.bits, block);

  return block;
}

bool RevalidateBlock(CodeBlock* block, bool allow_flush)
{
  for (const CodeBlockInstruction& cbi : block->instructions)
  {
    uint32_t new_code = 0;
    cpu_safe_read_instruction(cbi.pc, &new_code);
    if (cbi.instruction.bits != new_code)
      goto recompile;
  }

  // re-add it to the page map since it's still up-to-date
  block->invalidated = false;
  AddBlockToPageMap(block);
#ifdef WITH_RECOMPILER
  SetFastMap(block->GetPC(), block->host_code);
#endif
  return true;

recompile:
  // remove any references to the block from the lookup table.
  // this is an edge case where compiling causes a flush-all due to no space,
  // and we don't want to nuke the block we're compiling...
  RemoveReferencesToBlock(block);

#ifdef WITH_RECOMPILER
  RemoveBlockFromHostCodeMap(block);
#endif

  const uint32_t frame_number = g_system.frame_number;
  const uint32_t frame_diff = frame_number - block->recompile_frame_number;
  if (frame_diff <= RECOMPILE_FRAMES_TO_FALL_BACK_TO_INTERPRETER)
  {
    block->recompile_count++;

    if (block->recompile_count >= RECOMPILE_COUNT_TO_FALL_BACK_TO_INTERPRETER)
    {
      FallbackExistingBlockToInterpreter(block);
      return false;
    }
  }
  else
  {
    // It's been a while since this block was modified, so it's all good.
    block->recompile_frame_number = frame_number;
    block->recompile_count = 0;
  }

  block->instructions.clear();

  if (!CompileBlock(block, allow_flush))
  {
    FallbackExistingBlockToInterpreter(block);
    return false;
  }

  AddBlockToPageMap(block);

#ifdef WITH_RECOMPILER
  // re-add to page map again
  SetFastMap(block->GetPC(), block->host_code);
  AddBlockToHostCodeMap(block);
#endif

  // block is valid again
  block->invalidated = false;

  // re-insert into the block map since we removed it earlier.
  s_blocks.emplace(block->key.bits, block);
  return true;
}

static constexpr size_t MAX_BLOCK_INSTRUCTIONS = 1024;

bool CompileBlock(CodeBlock* block, bool allow_flush)
{
  uint32_t pc = block->GetPC();
  bool is_branch_delay_slot = false;

  block->icache_line_count = 0;
  block->uncached_fetch_ticks = 0;
  block->contains_double_branches = false;
  block->contains_loadstore_instructions = false;

  uint32_t last_cache_line = ICACHE_LINES;

  for (;;)
  {
    CodeBlockInstruction cbi = {};
    if (!cpu_safe_read_instruction(pc, &cbi.instruction.bits) || !IsInvalidInstruction(cbi.instruction))
      break;

    cbi.pc = pc;
    cbi.is_branch_delay_slot = is_branch_delay_slot;
    cbi.is_branch_instruction = IsBranchInstruction(cbi.instruction);
    cbi.is_direct_branch_instruction = IsDirectBranchInstruction(cbi.instruction);
    cbi.is_unconditional_branch_instruction = IsUnconditionalBranchInstruction(cbi.instruction);
    cbi.is_load_instruction = IsMemoryLoadInstruction(cbi.instruction);
    cbi.is_store_instruction = IsMemoryStoreInstruction(cbi.instruction);
    cbi.has_load_delay = InstructionHasLoadDelay(cbi.instruction);
    cbi.is_direct_branch_instruction = IsDirectBranchInstruction(cbi.instruction);

    if (g_settings.cpu_recompiler_icache)
    {
      const uint32_t icache_line = CPU_ICACHE_LINE(pc);
      if (icache_line != last_cache_line)
      {
        block->icache_line_count++;
        last_cache_line = icache_line;
      }
      block->uncached_fetch_ticks += cpu_instruction_read_ticks(pc);
    }

    block->contains_loadstore_instructions |= cbi.is_load_instruction;
    block->contains_loadstore_instructions |= cbi.is_store_instruction;

    pc += sizeof(cbi.instruction.bits);

    if (is_branch_delay_slot && cbi.is_branch_instruction)
    {
      const CodeBlockInstruction& prev_cbi = block->instructions.back();
      if (!prev_cbi.is_unconditional_branch_instruction || !prev_cbi.is_direct_branch_instruction)
      {
        Log_WarningPrintf("Conditional or indirect branch delay slot at %08X, skipping block", cbi.pc);
        return false;
      }
      if (!IsDirectBranchInstruction(cbi.instruction))
      {
        Log_WarningPrintf("Indirect branch in delay slot at %08X, skipping block", cbi.pc);
        return false;
      }

      // change the pc for the second branch's delay slot, it comes from the first branch
      pc = GetDirectBranchTarget(prev_cbi.instruction, prev_cbi.pc);
    }

    // instruction is decoded now
    block->instructions.push_back(cbi);

    // if we're in a branch delay slot, the block is now done
    // except if this is a branch in a branch delay slot, then we grab the one after that, and so on...
    if (is_branch_delay_slot && !cbi.is_branch_instruction)
      break;

    // if this is a branch, we grab the next instruction (delay slot), and then exit
    is_branch_delay_slot = cbi.is_branch_instruction;

    // is this a non-branchy exit? (e.g. syscall)
    if (IsExitBlockInstruction(cbi.instruction))
      break;

    /* Code without branches has to end somewhere: a jump into zero-filled RAM runs megabytes of NOPs,
     * more than the code buffer holds. The next block carries on from here. */
    if (!is_branch_delay_slot && block->instructions.size() >= MAX_BLOCK_INSTRUCTIONS)
      break;
  }

  if (block->instructions.empty())
    return false;

#ifdef WITH_RECOMPILER
  if (SETTINGS_USING_RECOMPILER())
  {
    // Ensure we're not going to run out of space while compiling this block.
    if (JIT_CODE_BUFFER_FREE_CODE_SPACE(&s_code_buffer) <
          (block->instructions.size() * Recompiler::MAX_NEAR_HOST_BYTES_PER_INSTRUCTION) ||
        JIT_CODE_BUFFER_FREE_FAR_CODE_SPACE(&s_code_buffer) <
          (block->instructions.size() * Recompiler::MAX_FAR_HOST_BYTES_PER_INSTRUCTION))
    {
      if (allow_flush)
      {
        Log_WarningPrintf("Out of code space, flushing all blocks.");
        Flush();
      }
      else
      {
        Log_ErrorPrintf("Out of code space and cannot flush while compiling %08X.", block->GetPC());
        return false;
      }
    }

    jit_code_buffer_write_protect(false);
    Recompiler::CodeGenerator codegen(&s_code_buffer);
    const bool compile_result = codegen.CompileBlock(block, &block->host_code, &block->host_code_size);
    jit_code_buffer_write_protect(true);

    if (!compile_result)
    {
      Log_ErrorPrintf("Failed to compile host code for block at 0x%08X", block->key.GetPC());
      return false;
    }
  }
#endif

  return true;
}

#ifdef WITH_RECOMPILER

void FastCompileBlockFunction()
{
  CodeBlock* block = LookupBlock(GetNextBlockKey(), true);
  if (block)
  {
    s_single_block_asm_dispatcher(block->host_code);
    return;
  }

  if (g_settings.gpu_pgxp_enable)
  {
    if (g_settings.gpu_pgxp_cpu)
      InterpretUncachedBlock<PGXP_MODE_CPU>();
    else
      InterpretUncachedBlock<PGXP_MODE_MEMORY>();
  }
  else
  {
    InterpretUncachedBlock<PGXP_MODE_DISABLED>();
  }
}

void InvalidCodeFunction()
{
  Log_ErrorPrintf("Trying to execute invalid code at 0x%08X", g_state.regs.pc);
  if (g_settings.gpu_pgxp_enable)
  {
    if (g_settings.gpu_pgxp_cpu)
      InterpretUncachedBlock<PGXP_MODE_CPU>();
    else
      InterpretUncachedBlock<PGXP_MODE_MEMORY>();
  }
  else
  {
    InterpretUncachedBlock<PGXP_MODE_DISABLED>();
  }
}

#endif

static void InvalidateBlock(CodeBlock* block, bool allow_frame_invalidation)
{
  // Invalidate forces the block to be checked again.
  block->invalidated = true;

  if (block->can_link)
  {
    const uint32_t frame_number = g_system.frame_number;
    if (allow_frame_invalidation)
    {
      const uint32_t frame_diff = frame_number - block->invalidate_frame_number;
      if (frame_diff <= INVALIDATE_THRESHOLD_TO_DISABLE_LINKING)
        block->can_link = false;
      else
      {
        // It's been a while since this block was modified, so it's all good.
        block->invalidate_frame_number = frame_number;
      }
    }
    else
    {
      // don't trigger frame number based invalidation for this block (e.g. memory save states)
      block->invalidate_frame_number = frame_number - INVALIDATE_THRESHOLD_TO_DISABLE_LINKING - 1;
    }
  }

  UnlinkBlock(block);

#ifdef WITH_RECOMPILER
  SetFastMap(block->GetPC(), FastCompileBlockFunction);
#endif
}

void InvalidateBlocksWithPageIndex(uint32_t page_index)
{
  auto& blocks = m_ram_block_map[page_index];
  for (CodeBlock* block : blocks)
    InvalidateBlock(block, true);

  // Block will be re-added next execution.
  blocks.clear();
  bus_clear_ram_code_page(page_index);
}

void InvalidateAll()
{
  for (auto& it : s_blocks)
  {
    CodeBlock* block = it.second;
    if (block && !block->invalidated)
      InvalidateBlock(block, false);
  }

  bus_clear_ram_code_pages();
  for (auto& it : m_ram_block_map)
    it.clear();
}

void RemoveReferencesToBlock(CodeBlock* block)
{
  BlockMap::iterator iter = s_blocks.find(block->key.GetPC());

#ifdef WITH_RECOMPILER
  SetFastMap(block->GetPC(), FastCompileBlockFunction);
#endif

  // if it's been invalidated it won't be in the page map
  if (!block->invalidated)
    RemoveBlockFromPageMap(block);

  UnlinkBlock(block);
#ifdef WITH_RECOMPILER
  if (!block->invalidated)
    RemoveBlockFromHostCodeMap(block);
#endif

  s_blocks.erase(iter);
}

void AddBlockToPageMap(CodeBlock* block)
{
  if (!block->IsInRAM())
    return;

  const uint32_t start_page = block->GetStartPageIndex();
  const uint32_t end_page = block->GetEndPageIndex();
  for (uint32_t page = start_page; page <= end_page; page++)
  {
    m_ram_block_map[page].push_back(block);
    bus_set_ram_code_page(page);
  }
}

void RemoveBlockFromPageMap(CodeBlock* block)
{
  if (!block->IsInRAM())
    return;

  const uint32_t start_page = block->GetStartPageIndex();
  const uint32_t end_page = block->GetEndPageIndex();
  for (uint32_t page = start_page; page <= end_page; page++)
  {
    auto& page_blocks = m_ram_block_map[page];
    auto page_block_iter = std::find(page_blocks.begin(), page_blocks.end(), block);
    page_blocks.erase(page_block_iter);
  }
}

void LinkBlock(CodeBlock* from, CodeBlock* to, void* host_pc, void* host_resolve_pc, uint32_t host_pc_size)
{
  CodeBlock::LinkInfo li;
  li.block = to;
  li.host_pc = host_pc;
  li.host_resolve_pc = host_resolve_pc;
  li.host_pc_size = host_pc_size;
  from->link_successors.push_back(li);

  li.block = from;
  to->link_predecessors.push_back(li);

#ifdef WITH_RECOMPILER
  // apply in code
  if (host_pc)
  {
    jit_code_buffer_write_protect(false);
    Recompiler::CodeGenerator::BackpatchBranch(host_pc, host_pc_size, reinterpret_cast<void*>(to->host_code));
    jit_code_buffer_write_protect(true);
  }
#endif
}

void UnlinkBlock(CodeBlock* block)
{
  if (block->link_predecessors.empty() && block->link_successors.empty())
    return;

#ifdef WITH_RECOMPILER
  if (SETTINGS_USING_RECOMPILER() && g_settings.cpu_recompiler_block_linking)
    jit_code_buffer_write_protect(false);
#endif

  for (CodeBlock::LinkInfo& li : block->link_predecessors)
  {
    auto iter = std::find_if(li.block->link_successors.begin(), li.block->link_successors.end(),
                             [block](const CodeBlock::LinkInfo& succ) { return succ.block == block; });

#ifdef WITH_RECOMPILER
    // Restore blocks linked to this block back to the resolver
    if (li.host_pc)
      Recompiler::CodeGenerator::BackpatchBranch(li.host_pc, li.host_pc_size, li.host_resolve_pc);
#endif

    li.block->link_successors.erase(iter);
  }
  block->link_predecessors.clear();

  for (CodeBlock::LinkInfo& li : block->link_successors)
  {
    auto iter = std::find_if(li.block->link_predecessors.begin(), li.block->link_predecessors.end(),
                             [block](const CodeBlock::LinkInfo& pred) { return pred.block == block; });

#ifdef WITH_RECOMPILER
    // Restore blocks we're linking to back to the resolver, since the successor won't be linked to us to backpatch if
    // it changes.
    if (li.host_pc)
      Recompiler::CodeGenerator::BackpatchBranch(li.host_pc, li.host_pc_size, li.host_resolve_pc);
#endif

    // Don't have to do anything special for successors - just let the successor know it's no longer linked.
    li.block->link_predecessors.erase(iter);
  }
  block->link_successors.clear();

#ifdef WITH_RECOMPILER
  if (SETTINGS_USING_RECOMPILER() && g_settings.cpu_recompiler_block_linking)
    jit_code_buffer_write_protect(true);
#endif
}

#ifdef WITH_RECOMPILER

void AddBlockToHostCodeMap(CodeBlock* block)
{
  if (!SETTINGS_USING_RECOMPILER())
    return;

  s_host_code_map.emplace(block->host_code, block);
}

void RemoveBlockFromHostCodeMap(CodeBlock* block)
{
  if (!SETTINGS_USING_RECOMPILER())
    return;

  HostCodeMap::iterator hc_iter = s_host_code_map.find(block->host_code);
  s_host_code_map.erase(hc_iter);
}

bool InitializeFastmem()
{
  const CPUFastmemMode mode = g_settings.cpu_fastmem_mode;

#ifdef WITH_MMAP_FASTMEM
  const page_fault_callback_t handler =
    (mode == CPU_FASTMEM_MODE_MMAP) ? MMapPageFaultHandler : LUTPageFaultHandler;
#else
  const page_fault_callback_t handler = LUTPageFaultHandler;
#endif

  if (!page_fault_handler_install(handler))
  {
    Log_ErrorPrintf("Failed to install page fault handler");
    return false;
  }

  bus_update_fastmem_views(mode);
  CPU::UpdateFastmemBase();
  return true;
}

void ShutdownFastmem()
{
  page_fault_handler_remove();
  bus_update_fastmem_views(CPU_FASTMEM_MODE_DISABLED);
  CPU::UpdateFastmemBase();
}

#ifdef WITH_MMAP_FASTMEM

bool MMapPageFaultHandler(void* exception_pc, void* fault_address, bool is_write)
{
  if (static_cast<uint8_t*>(fault_address) < g_state.fastmem_base ||
      (static_cast<uint8_t*>(fault_address) - g_state.fastmem_base) >= static_cast<ptrdiff_t>(FASTMEM_REGION_SIZE))
  {
    return false;
  }

  const PhysicalMemoryAddress fastmem_address =
    static_cast<PhysicalMemoryAddress>(static_cast<ptrdiff_t>(static_cast<uint8_t*>(fault_address) - g_state.fastmem_base));

  // use upper_bound to find the next block after the pc
  HostCodeMap::iterator upper_iter =
    s_host_code_map.upper_bound(reinterpret_cast<CodeBlock::HostCodePointer>(exception_pc));
  if (upper_iter == s_host_code_map.begin())
    return false;

  // then decrement it by one to (hopefully) get the block we want
  upper_iter--;

  // find the loadstore info in the code block
  CodeBlock* block = upper_iter->second;
  for (auto bpi_iter = block->loadstore_backpatch_info.begin(); bpi_iter != block->loadstore_backpatch_info.end();
       ++bpi_iter)
  {
    Recompiler::LoadStoreBackpatchInfo& lbi = *bpi_iter;
    if (lbi.host_pc == exception_pc)
    {
      if (is_write && !g_state.cop0_regs.sr.Isc && BUS_IS_RAM_ADDRESS(fastmem_address))
      {
        // this is probably a code page, since we aren't going to fault due to requiring fastmem on RAM.
        const uint32_t code_page_index = BUS_RAM_PAGE_INDEX(fastmem_address);
        if (g_ram_code_pages[code_page_index])
        {
          if (++lbi.fault_count < CODE_WRITE_FAULT_THRESHOLD_FOR_SLOWMEM)
          {
            InvalidateBlocksWithPageIndex(code_page_index);
            return true;
          }
        }
      }

      // found it, do fixup
      jit_code_buffer_write_protect(false);
      const bool backpatch_result = Recompiler::CodeGenerator::BackpatchLoadStore(lbi);
      jit_code_buffer_write_protect(true);
      if (backpatch_result)
      {
        // remove the backpatch entry since we won't be coming back to this one
        block->loadstore_backpatch_info.erase(bpi_iter);
        return true;
      }
      else
      {
        Log_ErrorPrintf("Failed to backpatch %p in block 0x%08X", exception_pc, block->GetPC());
        return false;
      }
    }
  }

  // we didn't find the pc in our list..
  Log_ErrorPrintf("Loadstore PC not found for %p in block 0x%08X", exception_pc, block->GetPC());
  return false;
}

#endif

bool LUTPageFaultHandler(void* exception_pc, void* fault_address, bool is_write)
{
  // use upper_bound to find the next block after the pc
  HostCodeMap::iterator upper_iter =
    s_host_code_map.upper_bound(reinterpret_cast<CodeBlock::HostCodePointer>(exception_pc));
  if (upper_iter == s_host_code_map.begin())
    return false;

  // then decrement it by one to (hopefully) get the block we want
  upper_iter--;

  // find the loadstore info in the code block
  CodeBlock* block = upper_iter->second;
  for (auto bpi_iter = block->loadstore_backpatch_info.begin(); bpi_iter != block->loadstore_backpatch_info.end();
       ++bpi_iter)
  {
    Recompiler::LoadStoreBackpatchInfo& lbi = *bpi_iter;
    if (lbi.host_pc == exception_pc)
    {
      // found it, do fixup
      jit_code_buffer_write_protect(false);
      const bool backpatch_result = Recompiler::CodeGenerator::BackpatchLoadStore(lbi);
      jit_code_buffer_write_protect(true);
      if (backpatch_result)
      {
        // remove the backpatch entry since we won't be coming back to this one
        block->loadstore_backpatch_info.erase(bpi_iter);
        return true;
      }
      else
      {
        Log_ErrorPrintf("Failed to backpatch %p in block 0x%08X", exception_pc, block->GetPC());
        return false;
      }
    }
  }

  // we didn't find the pc in our list..
  Log_ErrorPrintf("Loadstore PC not found for %p in block 0x%08X", exception_pc, block->GetPC());
  return false;
}

#endif // WITH_RECOMPILER

} // namespace CPU::CodeCache

#ifdef WITH_RECOMPILER

void CPU::Recompiler::Thunks::ResolveBranch(CodeBlock* block, void* host_pc, void* host_resolve_pc, uint32_t host_pc_size)
{
  using namespace CPU::CodeCache;

  CodeBlockKey key = GetNextBlockKey();
  CodeBlock* successor_block = LookupBlock(key, false);
  if (!successor_block || (successor_block->invalidated && !RevalidateBlock(successor_block, false)) ||
      !block->can_link || !successor_block->can_link)
  {
    // just turn it into a return to the dispatcher instead.
    jit_code_buffer_write_protect(false);
    CodeGenerator::BackpatchReturn(host_pc, host_pc_size);
    jit_code_buffer_write_protect(true);
  }
  else
  {
    // link blocks!
    LinkBlock(block, successor_block, host_pc, host_resolve_pc, host_pc_size);
  }
}

#endif // WITH_RECOMPILER
