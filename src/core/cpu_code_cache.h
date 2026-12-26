#ifndef SWANSTATION_CORE_CPU_CODE_CACHE_H
#define SWANSTATION_CORE_CPU_CODE_CACHE_H

#include <retro_common_api.h>

#include "c_types.h"

RETRO_BEGIN_DECLS

void cpu_code_cache_initialize(void);
void cpu_code_cache_shutdown(void);
/* After the execution mode or the settings for memory accesses were changed. */
void cpu_code_cache_reinitialize(void);
void cpu_code_cache_flush(void);
/* Blocks are checked against RAM before they run again. */
void cpu_code_cache_invalidate_all(void);
/* Marks the code compiled from a page of RAM as stale. */
void cpu_code_cache_invalidate_page(uint32_t page_index);
/* Marks the code compiled from word_count words at address as stale. */
void cpu_code_cache_invalidate_code_pages(PhysicalMemoryAddress address, uint32_t word_count);

/* Until the frame is done, by interpreting blocks. */
void cpu_code_cache_execute(void);
#ifdef WITH_RECOMPILER
/* The same with blocks that were compiled. */
void cpu_code_cache_execute_recompiler(void);
#endif

RETRO_END_DECLS

#ifdef __cplusplus
#include "bus.h"
#include "common/bitfield.h"
#include "common/jit_code_buffer.h"
#include "common/page_fault_handler.h"
#include "cpu_types.h"
#include <array>
#include <map>
#include <memory>
#include <unordered_map>
#include <vector>

#ifdef WITH_RECOMPILER
#include "cpu_recompiler_types.h"
#endif

namespace CPU {

union CodeBlockKey
{
  uint32_t bits;

  BitField<uint32_t, bool, 0, 1> user_mode;
  BitField<uint32_t, uint32_t, 2, 30> aligned_pc;

  ALWAYS_INLINE uint32_t GetPC() const { return aligned_pc << 2; }
  ALWAYS_INLINE void SetPC(uint32_t pc) { aligned_pc = pc >> 2; }

  ALWAYS_INLINE uint32_t GetPCPhysicalAddress() const { return (aligned_pc << 2) & CPU_PHYSICAL_MEMORY_ADDRESS_MASK; }

  ALWAYS_INLINE CodeBlockKey() = default;
  ALWAYS_INLINE CodeBlockKey(const CodeBlockKey&) = default;

  ALWAYS_INLINE CodeBlockKey& operator=(const CodeBlockKey& rhs)
  {
    bits = rhs.bits;
    return *this;
  }
};

struct CodeBlock
{
  using HostCodePointer = void (*)();

  struct LinkInfo
  {
    CodeBlock* block;
    void* host_pc;
    void* host_resolve_pc;
    uint32_t host_pc_size;
  };

  CodeBlock(const CodeBlockKey key_) : key(key_) {}

  CodeBlockKey key;
  uint32_t host_code_size = 0;
  HostCodePointer host_code = nullptr;

  std::vector<CodeBlockInstruction> instructions;
  std::vector<LinkInfo> link_predecessors;
  std::vector<LinkInfo> link_successors;

  TickCount uncached_fetch_ticks = 0;
  uint32_t icache_line_count = 0;

#ifdef WITH_RECOMPILER
  std::vector<Recompiler::LoadStoreBackpatchInfo> loadstore_backpatch_info;
#endif

  bool contains_loadstore_instructions = false;
  bool invalidated = false;
  bool can_link = true;

  uint32_t recompile_frame_number = 0;
  uint32_t recompile_count = 0;
  uint32_t invalidate_frame_number = 0;

  uint32_t GetPC() const { return key.GetPC(); }
  uint32_t GetSizeInBytes() const { return static_cast<uint32_t>(instructions.size()) * sizeof(Instruction); }
  uint32_t GetStartPageIndex() const { return (key.GetPCPhysicalAddress() / HOST_PAGE_SIZE); }
  /* The page of the last instruction. */
  uint32_t GetEndPageIndex() const { return ((key.GetPCPhysicalAddress() + GetSizeInBytes() - 1u) / HOST_PAGE_SIZE); }
  bool IsInRAM() const
  {
    // TODO: Constant
    return key.GetPCPhysicalAddress() < 0x200000;
  }
};

namespace CodeCache {

inline constexpr uint32_t FAST_MAP_TABLE_COUNT = 0x10000,
                     FAST_MAP_TABLE_SIZE = 0x10000 / 4, // 16384
  FAST_MAP_TABLE_SHIFT = 16;

using FastMapTable = CodeBlock::HostCodePointer*;

#ifdef WITH_RECOMPILER
using DispatcherFunction = void (*)();
using SingleBlockDispatcherFunction = void(*)(const CodeBlock::HostCodePointer);

FastMapTable* GetFastMapPointer();
#endif

} // namespace CodeCache

} // namespace CPU
#endif

#endif
