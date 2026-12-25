#ifndef SWANSTATION_CORE_BUS_H
#define SWANSTATION_CORE_BUS_H

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "bios.h"
#include "c_types.h"
#include "common/state_wrapper.h"

RETRO_BEGIN_DECLS

#define RAM_2MB_SIZE     0x200000u
#define RAM_8MB_SIZE     0x800000u
#define RAM_MIRROR_END   0x800000u /* RAM repeats up to here. */
#define RAM_READ_TICKS   6
#define RAM_MAX_NUM_PAGES (RAM_8MB_SIZE / HOST_PAGE_SIZE)

#define BUS_IS_RAM_ADDRESS(physical_address)  ((physical_address) < RAM_MIRROR_END)
#define BUS_RAM_PAGE_INDEX(physical_address)  (((physical_address) & g_ram_mask) / HOST_PAGE_SIZE)

/* What the mapped fastmem region covers: every 32-bit address. */
#define FASTMEM_REGION_SIZE   ((uint64_t)1 << 32)
/* The lookup table has for each page of addresses how far from them RAM is, to
 * read there, then for each page the same to write. 0: not RAM, or for
 * writing, a page with code in it. */
#define FASTMEM_LUT_NUM_PAGES 0x100000u

extern uint8_t *g_ram; /* 2 to 8 MB */
extern uint32_t g_ram_size;
extern uint32_t g_ram_mask; /* the address bits in use */
extern uint8_t g_bios[BIOS_SIZE];
/* Pages of RAM that code was compiled from; writing there has to say so. */
extern uint8_t g_ram_code_pages[RAM_MAX_NUM_PAGES];

bool bus_initialize(void);
void bus_shutdown(void);
void bus_reset(void);
bool bus_do_state(state_wrapper_t *sw);
/* A ROM in the expansion slot. It is borrowed; NULL takes it out. */
void bus_set_expansion_rom(const uint8_t *data, size_t size);

/* What generated code finds RAM with, NULL without fastmem. While the cache is
 * isolated, that is none of it. */
uint8_t *bus_fastmem_base(bool cache_isolated);
void bus_update_fastmem_views(CPUFastmemMode mode);
bool bus_can_use_fastmem_for_address(VirtualMemoryAddress address);

void bus_set_ram_code_page(uint32_t index);
void bus_clear_ram_code_page(uint32_t index);
void bus_clear_ram_code_pages(void);

/*
 * The CPU's side. These run the instruction cache, count the time an access
 * takes, and raise an exception where the CPU would, after which they return
 * false.
 */

bool cpu_fetch_instruction(void);
/* Without the instruction cache, which generated code leaves stale. */
bool cpu_fetch_instruction_uncached(void);
bool cpu_read_memory_byte(VirtualMemoryAddress address, uint8_t *value);
bool cpu_read_memory_halfword(VirtualMemoryAddress address, uint16_t *value);
bool cpu_read_memory_word(VirtualMemoryAddress address, uint32_t *value);
bool cpu_write_memory_byte(VirtualMemoryAddress address, uint32_t value);
bool cpu_write_memory_halfword(VirtualMemoryAddress address, uint32_t value);
bool cpu_write_memory_word(VirtualMemoryAddress address, uint32_t value);

/* For generated code. Instead of raising it these return an exception: its
 * number negated for reads, the number for writes. */
uint64_t cpu_thunk_read_memory_byte(uint32_t address);
uint64_t cpu_thunk_read_memory_halfword(uint32_t address);
uint64_t cpu_thunk_read_memory_word(uint32_t address);
uint32_t cpu_thunk_write_memory_byte(uint32_t address, uint32_t value);
uint32_t cpu_thunk_write_memory_halfword(uint32_t address, uint32_t value);
uint32_t cpu_thunk_write_memory_word(uint32_t address, uint32_t value);
/* These know no exceptions. */
uint32_t cpu_thunk_unchecked_read_memory_byte(uint32_t address);
uint32_t cpu_thunk_unchecked_read_memory_halfword(uint32_t address);
uint32_t cpu_thunk_unchecked_read_memory_word(uint32_t address);
void cpu_thunk_unchecked_write_memory_byte(uint32_t address, uint32_t value);
void cpu_thunk_unchecked_write_memory_halfword(uint32_t address, uint32_t value);
void cpu_thunk_unchecked_write_memory_word(uint32_t address, uint32_t value);

/* RAM, scratchpad and, for reading, the BIOS, at any alignment and with no
 * side effects; false for everything else. */
bool cpu_safe_read_instruction(VirtualMemoryAddress address, uint32_t *value);
bool cpu_safe_read_memory_byte(VirtualMemoryAddress address, uint8_t *value);
bool cpu_safe_read_memory_halfword(VirtualMemoryAddress address, uint16_t *value);
bool cpu_safe_read_memory_word(VirtualMemoryAddress address, uint32_t *value);
bool cpu_safe_write_memory_byte(VirtualMemoryAddress address, uint8_t value);
bool cpu_safe_write_memory_halfword(VirtualMemoryAddress address, uint16_t value);
bool cpu_safe_write_memory_word(VirtualMemoryAddress address, uint32_t value);

/* Where that address is on the host, if generated code can go there directly;
 * NULL otherwise. read_ticks may be NULL. */
void *cpu_direct_read_pointer(VirtualMemoryAddress address, MemoryAccessSize size, TickCount *read_ticks);
void *cpu_direct_write_pointer(VirtualMemoryAddress address);

TickCount cpu_instruction_read_ticks(VirtualMemoryAddress address);
TickCount cpu_icache_fill_ticks(VirtualMemoryAddress address);
/* Goes through the cache lines of a block at pc, as if it was run. */
void cpu_check_icache_tags(uint32_t line_count, TickCount uncached_ticks);
void cpu_clear_icache(void);

RETRO_END_DECLS

#endif
