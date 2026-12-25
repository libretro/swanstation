set(SRCS
	${CMAKE_CURRENT_SOURCE_DIR}/compat/compat_posix_string.c
	${CMAKE_CURRENT_SOURCE_DIR}/compat/compat_strl.c
	${CMAKE_CURRENT_SOURCE_DIR}/compat/fopen_utf8.c
	${CMAKE_CURRENT_SOURCE_DIR}/encodings/encoding_crc32.c
	${CMAKE_CURRENT_SOURCE_DIR}/encodings/encoding_deflate.c
	${CMAKE_CURRENT_SOURCE_DIR}/encodings/encoding_huffman.c
	${CMAKE_CURRENT_SOURCE_DIR}/encodings/encoding_rzstd.c
	${CMAKE_CURRENT_SOURCE_DIR}/encodings/encoding_utf.c
	${CMAKE_CURRENT_SOURCE_DIR}/encodings/encoding_xxh3.c
	${CMAKE_CURRENT_SOURCE_DIR}/encodings/encoding_xxh64.c
	${CMAKE_CURRENT_SOURCE_DIR}/features/features_cpu.c
	${CMAKE_CURRENT_SOURCE_DIR}/file/file_path.c
	${CMAKE_CURRENT_SOURCE_DIR}/file/file_path_io.c
	${CMAKE_CURRENT_SOURCE_DIR}/file/retro_dirent.c
	${CMAKE_CURRENT_SOURCE_DIR}/formats/7z/r7z_lzma.c
	${CMAKE_CURRENT_SOURCE_DIR}/formats/bmp/rbmp.c
	${CMAKE_CURRENT_SOURCE_DIR}/formats/chd/rchd.c
	${CMAKE_CURRENT_SOURCE_DIR}/formats/data_transfer.c
	${CMAKE_CURRENT_SOURCE_DIR}/formats/flac/rflac.c
	${CMAKE_CURRENT_SOURCE_DIR}/formats/image/image_cms.c
	${CMAKE_CURRENT_SOURCE_DIR}/formats/image_texture.c
	${CMAKE_CURRENT_SOURCE_DIR}/formats/image_transfer.c
	${CMAKE_CURRENT_SOURCE_DIR}/formats/jpeg/rjpeg.c
	${CMAKE_CURRENT_SOURCE_DIR}/formats/png/rpng.c
	${CMAKE_CURRENT_SOURCE_DIR}/formats/png/rpng_apng.c
	${CMAKE_CURRENT_SOURCE_DIR}/formats/tga/rtga.c
	${CMAKE_CURRENT_SOURCE_DIR}/glsym/glsym_gl.c
	${CMAKE_CURRENT_SOURCE_DIR}/glsym/rglgen.c
	${CMAKE_CURRENT_SOURCE_DIR}/memmap/memmap.c
	${CMAKE_CURRENT_SOURCE_DIR}/queues/retro_spsc.c
	${CMAKE_CURRENT_SOURCE_DIR}/rthreads/retro_eventcount.c
	${CMAKE_CURRENT_SOURCE_DIR}/rthreads/rthreads.c
	${CMAKE_CURRENT_SOURCE_DIR}/streams/file_stream.c
	${CMAKE_CURRENT_SOURCE_DIR}/streams/trans_stream.c
	${CMAKE_CURRENT_SOURCE_DIR}/streams/trans_stream_deflate.c
	${CMAKE_CURRENT_SOURCE_DIR}/streams/trans_stream_pipe.c
	${CMAKE_CURRENT_SOURCE_DIR}/string/rstrtod.c
	${CMAKE_CURRENT_SOURCE_DIR}/string/stdstring.c
	${CMAKE_CURRENT_SOURCE_DIR}/time/rtime.c
	${CMAKE_CURRENT_SOURCE_DIR}/utils/md5.c
	${CMAKE_CURRENT_SOURCE_DIR}/vfs/vfs_hybrid.c
	${CMAKE_CURRENT_SOURCE_DIR}/vfs/vfs_implementation.c
	${CMAKE_CURRENT_SOURCE_DIR}/vulkan/vulkan_symbol_wrapper.c
)

add_library(libretro-common ${SRCS})

# File mapping backs RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS (and
# filestream_get_mapped_ptr): mmap() on POSIX platforms, CreateFileMapping
# on Windows (automatic under _WIN32, no define needed).
# LIBRETRO_COMMON_NO_MMAP builds without it so the unmapped fallback
# paths (block scanners, seek+read) can be exercised and A/B tested.
option(LIBRETRO_COMMON_NO_MMAP "Disable file mapping (fallback-path testing)" OFF)
if(NOT WIN32 AND NOT LIBRETRO_COMMON_NO_MMAP)
  target_compile_definitions(libretro-common PRIVATE HAVE_MMAP)
endif()

# The image decoders texture replacements are loaded with, and the CHD
# reader with its FLAC and zstd codecs (deflate and LZMA are its defaults).
target_compile_definitions(libretro-common PRIVATE HAVE_RPNG HAVE_RJPEG HAVE_RBMP HAVE_RTGA
  HAVE_RCHD HAVE_RFLAC HAVE_RZSTD)

target_link_libraries(libretro-common PUBLIC Threads::Threads)

target_include_directories(libretro-common PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include/")
target_include_directories(libretro-common INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include/")

# The Vulkan headers vulkan_symbol_wrapper is declared against.
target_include_directories(libretro-common PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/../vulkan-headers/include")

# glsym is declared against the platform's OpenGL headers. Windows
# toolchains always have them; elsewhere the bundled copies stand in when the
# system has none. Apple's end at OpenGL 4.1 and OpenGL ES 3.0, before what
# the renderer names: there the bundled ones are taken instead, under Apple's
# file names.
if(APPLE)
  target_include_directories(libretro-common BEFORE PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/../gl-headers/apple"
    "${CMAKE_CURRENT_SOURCE_DIR}/../gl-headers/include")
elseif(NOT WIN32)
  target_compile_options(libretro-common PUBLIC "-idirafter${CMAKE_CURRENT_SOURCE_DIR}/../gl-headers/include")
endif()
