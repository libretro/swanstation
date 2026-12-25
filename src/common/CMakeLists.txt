add_library(common
  align.h
  bitfield.h
  bitutils.h
  cd_image.c
  cd_image.h
  cd_image_chd.c
  cd_image_ecm.c
  cd_image_pbp.c
  cd_image_ppf.c
  cd_xa.c
  cd_xa.h
  dimensional_array.h
  fifo.h
  file_system.cpp
  file_system.h
  file_view.c
  file_view.h
  image.cpp
  image.h
  gl/loader.c
  gl/loader.h
  gl/program.cpp
  gl/program.h
  gl/shader_cache.cpp
  gl/shader_cache.h
  gl/stream_buffer.cpp
  gl/stream_buffer.h
  gl/texture.cpp
  gl/texture.h
  hash_combine.h
  iso_reader.c
  iso_reader.h
  jit_code_buffer.c
  jit_code_buffer.h
  log.c
  lockfree.h
  log.h
  memory_arena.c
  memory_arena.h
  page_fault_handler.c
  page_fault_handler.h
  switch_host.c
  switch_host.h
  platform.h
  rectangle.h
  state_wrapper.c
  state_wrapper.h
  string.cpp
  string.h
  string_util.cpp
  string_util.h
  thread_priority.h
  types.h
  vulkan/builders.cpp
  vulkan/builders.h
  vulkan/context.cpp
  vulkan/context.h
  vulkan/embedded_shaders.cpp
  vulkan/embedded_shaders.h
  vulkan/shader_cache.cpp
  vulkan/shader_cache.h
  vulkan/staging_buffer.cpp
  vulkan/staging_buffer.h
  vulkan/staging_texture.cpp
  vulkan/staging_texture.h
  vulkan/stream_buffer.cpp
  vulkan/stream_buffer.h
  vulkan/texture.cpp
  vulkan/texture.h
  vulkan/util.cpp
  vulkan/util.h
  window_info.h
)

target_include_directories(common PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_include_directories(common PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_include_directories(common PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/../../dep/libretro-common/include")
target_link_libraries(common PRIVATE Threads::Threads libretro-common)
target_compile_definitions(common PRIVATE -D__LIBRETRO__)

if(WIN32)
  target_sources(common PRIVATE
    d3d11/shader_compiler.cpp
    d3d11/shader_compiler.h
    d3d11/staging_texture.cpp
    d3d11/staging_texture.h
    d3d11/stream_buffer.cpp
    d3d11/stream_buffer.h
    d3d11/texture.cpp
    d3d11/texture.h
    d3d_common/embedded_shaders.cpp
    d3d_common/embedded_shaders.h
    display.hlsl.h
    windows_headers.h
  )
  if(USE_D3D12)
    target_sources(common PRIVATE
      d3d12/context.cpp
      d3d12/context.h
      d3d12/descriptor_heap_manager.cpp
      d3d12/descriptor_heap_manager.h
      d3d12/shader_cache.cpp
      d3d12/shader_cache.h
      d3d12/staging_texture.cpp
      d3d12/staging_texture.h
      d3d12/stream_buffer.cpp
      d3d12/stream_buffer.h
      d3d12/texture.cpp
      d3d12/texture.h
      d3d12/util.cpp
      d3d12/util.h
    )
  endif()

endif()

if(HAVE_METAL)
  target_sources(common PRIVATE
    metal/embedded_air.inc
    metal/embedded_shaders.c
    metal/embedded_shaders.h
  )
endif()

if(ANDROID)
  target_link_libraries(common PRIVATE log)
endif()

if(APPLE)
  # Needed for Vulkan Swap Chain, and by the Metal renderer.
  target_link_libraries(common PRIVATE "objc")
endif()

if(${CMAKE_SYSTEM_NAME} STREQUAL "Linux")
  # We need -lrt for shm_unlink
  target_link_libraries(common PRIVATE rt)
endif()
