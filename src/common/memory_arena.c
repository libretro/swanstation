#include "memory_arena.h"

#include <stdio.h>

#include "log.h"

#if defined(_WIN32)
#include "windows_headers.h"
#elif defined(__ANDROID__)
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/ashmem.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#define HAVE_MEMORY_ARENA_MMAP 1
#elif defined(__linux__) || defined(__APPLE__) || defined(__FreeBSD__)
#include <errno.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#define HAVE_MEMORY_ARENA_MMAP 1
#endif

static const char s_channel[] = "MemoryArena";

#ifdef __ANDROID__
#define ASHMEM_DEVICE "/dev/ashmem"

typedef int (*shared_memory_create_t)(const char*, size_t);

static int ashmem_create_file_mapping(const char *name, size_t size)
{
   static void                  *libandroid;
   static shared_memory_create_t shared_memory_create;
   static bool                   looked_up;
   int fd, ret;

   if (!looked_up)
   {
      libandroid = dlopen("libandroid.so", RTLD_LAZY | RTLD_LOCAL);
      if (libandroid)
         shared_memory_create = (shared_memory_create_t)dlsym(libandroid, "ASharedMemory_create");
      looked_up = true;
   }

   if (shared_memory_create)
      return shared_memory_create(name, size);

   fd = open(ASHMEM_DEVICE, O_RDWR);
   if (fd < 0)
      return fd;

   ioctl(fd, ASHMEM_SET_NAME, name);
   ret = ioctl(fd, ASHMEM_SET_SIZE, size);
   if (ret < 0)
   {
      close(fd);
      Log_Writef(s_channel, "ashmem_create_file_mapping", LOGLEVEL_ERROR,
            "Ashmem returned error: 0x%08x", ret);
      return ret;
   }
   return fd;
}
#endif

void *memory_arena_find_base_address(size_t size)
{
   void *base_address;
#if defined(_WIN32)
   base_address = VirtualAlloc(NULL, size, MEM_RESERVE, PAGE_READWRITE);
   if (base_address)
      VirtualFree(base_address, 0, MEM_RELEASE);
#elif defined(__ANDROID__)
   base_address = mmap(NULL, size, PROT_NONE, MAP_ANON | MAP_SHARED, -1, 0);
   if (base_address == MAP_FAILED)
      base_address = NULL;
   else
      munmap(base_address, size);
#elif defined(HAVE_MEMORY_ARENA_MMAP)
   base_address = mmap(NULL, size, PROT_NONE, MAP_ANON | MAP_PRIVATE, -1, 0);
   if (base_address == MAP_FAILED)
      base_address = NULL;
   else
      munmap(base_address, size);
#else
   base_address = NULL;
#endif

   if (!base_address)
      Log_Writef(s_channel, "memory_arena_find_base_address", LOGLEVEL_ERROR,
            "Failed to get base address for memory mapping of size %lu", (unsigned long)size);
   return base_address;
}

bool memory_arena_create(memory_arena_t *arena, size_t size, bool writable, bool executable)
{
   static const char func[] = "memory_arena_create";
   static const char probe  = 0;
   char name[64];

   memory_arena_destroy(arena);

#if defined(_WIN32)
   sprintf(name, "swanstation_%u_%p", (unsigned)GetCurrentProcessId(), (const void*)&probe);
   arena->file_handle = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL,
         writable ? (executable ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE) : PAGE_READONLY,
         (DWORD)(size >> 16 >> 16), (DWORD)size, name);
   if (!arena->file_handle)
   {
      Log_Writef(s_channel, func, LOGLEVEL_ERROR, "CreateFileMapping failed: %u", (unsigned)GetLastError());
      return false;
   }
#elif defined(HAVE_MEMORY_ARENA_MMAP)
   sprintf(name, "swanstation_%u_%p", (unsigned)getpid(), (const void*)&probe);
#if defined(__ANDROID__)
   arena->shmem_fd = ashmem_create_file_mapping(name, size);
   if (arena->shmem_fd < 0)
   {
      Log_Writef(s_channel, func, LOGLEVEL_ERROR, "AshmemCreateFileMapping failed: %d %d", arena->shmem_fd, errno);
      arena->shmem_fd = -1;
      return false;
   }
#else
#if defined(__FreeBSD__)
   arena->shmem_fd = shm_open(SHM_ANON, O_CREAT | O_EXCL | (writable ? O_RDWR : O_RDONLY), 0600);
#else
   arena->shmem_fd = shm_open(name, O_CREAT | O_EXCL | (writable ? O_RDWR : O_RDONLY), 0600);
#endif
   if (arena->shmem_fd < 0)
   {
      Log_Writef(s_channel, func, LOGLEVEL_ERROR, "shm_open failed: %d", errno);
      arena->shmem_fd = -1;
      return false;
   }
#if !defined(__FreeBSD__)
   /* The descriptor keeps the memory alive. */
   shm_unlink(name);
#endif
   if (ftruncate(arena->shmem_fd, (off_t)size) < 0)
   {
      Log_Writef(s_channel, func, LOGLEVEL_ERROR, "ftruncate(%lu) failed: %d", (unsigned long)size, errno);
      memory_arena_destroy(arena);
      return false;
   }
#endif
#else
   (void)func;
   (void)probe;
   (void)name;
   return false;
#endif

   arena->size       = size;
   arena->writable   = writable;
   arena->executable = executable;
   return true;
}

void memory_arena_destroy(memory_arena_t *arena)
{
#if defined(_WIN32)
   if (arena->file_handle)
   {
      CloseHandle(arena->file_handle);
      arena->file_handle = NULL;
   }
#elif defined(HAVE_MEMORY_ARENA_MMAP)
   if (arena->shmem_fd >= 0)
   {
      close(arena->shmem_fd);
      arena->shmem_fd = -1;
   }
#endif
   arena->size = 0;
}

void *memory_arena_map(memory_arena_t *arena, size_t offset, size_t size,
      bool writable, bool executable, void *fixed_address)
{
#if defined(_WIN32)
   return MapViewOfFileEx(arena->file_handle,
         FILE_MAP_READ | (writable ? FILE_MAP_WRITE : 0) | (executable ? FILE_MAP_EXECUTE : 0),
         (DWORD)(offset >> 16 >> 16), (DWORD)offset, size, fixed_address);
#elif defined(HAVE_MEMORY_ARENA_MMAP)
   void *base_pointer = mmap(fixed_address, size,
         PROT_READ | (writable ? PROT_WRITE : 0) | (executable ? PROT_EXEC : 0),
         fixed_address ? (MAP_SHARED | MAP_FIXED) : MAP_SHARED, arena->shmem_fd, (off_t)offset);
   return (base_pointer == MAP_FAILED) ? NULL : base_pointer;
#else
   return NULL;
#endif
}

bool memory_arena_flush(void *address, size_t size)
{
#if defined(_WIN32)
   return FlushViewOfFile(address, size) != 0;
#elif defined(HAVE_MEMORY_ARENA_MMAP)
   return msync(address, size, 0) >= 0;
#else
   return false;
#endif
}

bool memory_arena_unmap(void *address, size_t size)
{
#if defined(_WIN32)
   const bool result = UnmapViewOfFile(address) != 0;
#elif defined(HAVE_MEMORY_ARENA_MMAP)
   const bool result = munmap(address, size) >= 0;
#else
   const bool result = false;
#endif
   if (!result)
      Log_Writef(s_channel, "memory_arena_unmap", LOGLEVEL_ERROR,
            "Failed to unmap previously-created view at %p", address);
   return result;
}

void *memory_arena_reserve(size_t size, void *fixed_address)
{
#if defined(_WIN32)
   return VirtualAlloc(fixed_address, size, MEM_RESERVE, PAGE_NOACCESS);
#elif defined(HAVE_MEMORY_ARENA_MMAP)
   void *base_pointer = mmap(fixed_address, size, PROT_NONE,
         fixed_address ? (MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED) : (MAP_PRIVATE | MAP_ANONYMOUS), -1, 0);
   return (base_pointer == MAP_FAILED) ? NULL : base_pointer;
#else
   return NULL;
#endif
}

bool memory_arena_unreserve(void *address, size_t size)
{
#if defined(_WIN32)
   const bool result = VirtualFree(address, 0, MEM_RELEASE) != 0;
#elif defined(HAVE_MEMORY_ARENA_MMAP)
   const bool result = munmap(address, size) >= 0;
#else
   const bool result = false;
#endif
   if (!result)
      Log_Writef(s_channel, "memory_arena_unreserve", LOGLEVEL_ERROR,
            "Failed to release previously-created view at %p", address);
   return result;
}

bool memory_arena_protect(void *address, size_t length, bool readable, bool writable, bool executable)
{
#if defined(_WIN32)
   static const DWORD protection_table[2][2][2] = {
      {{PAGE_NOACCESS, PAGE_EXECUTE}, {PAGE_WRITECOPY, PAGE_EXECUTE_WRITECOPY}},
      {{PAGE_READONLY, PAGE_EXECUTE_READ}, {PAGE_READWRITE, PAGE_EXECUTE_READWRITE}}};
   DWORD old_protect;
   return VirtualProtect(address, length,
         protection_table[readable ? 1 : 0][writable ? 1 : 0][executable ? 1 : 0], &old_protect) != 0;
#elif defined(HAVE_MEMORY_ARENA_MMAP)
   return mprotect(address, length,
         (readable ? PROT_READ : 0) | (writable ? PROT_WRITE : 0) | (executable ? PROT_EXEC : 0)) >= 0;
#else
   return false;
#endif
}
