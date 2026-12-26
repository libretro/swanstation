add_library(core
    bios.c
    bios.h
    bus.c
    bus.h
    c_bridge.cpp
    c_bridge.h
    c_types.h
    cdrom.c
    cdrom.h
    cdrom_async_reader.c
    cdrom_async_reader.h
    cheats.c
    cheats.h
    controller.c
    controller.h
    cpu_code_cache.cpp
    cpu_code_cache.h
    cpu_core.cpp
    cpu_core.h
    cpu_core_private.h
    cpu_types.cpp
    cpu_types.h
    dma.c
    dma.h
    exe_loader.c
    exe_loader.h
    gpu.c
    gpu.h
    gpu_backend.c
    gpu_backend.h
    gl_shaders.c
    gl_shaders.h
    gpu_hw.c
    gpu_hw.h
    gpu_hw_opengl.c
    gpu_hw_opengl.h
    gpu_hw_vulkan.c
    gpu_sw.c
    gpu_sw_backend.c
    gpu_sw_backend.h
    gpu_types.h
    gte.cpp
    gte.h
    gte_types.h
    host_display.c
    host_display.h
    host_display_opengl.c
    host_display_vulkan.c
    host_interface.h
    interrupt_controller.c
    interrupt_controller.h
    libcrypt_game_codes.c
    libcrypt_game_codes.h
    mdec.c
    mdec.h
    memory_card.c
    memory_card.h
    pad.c
    pad.h
    pgxp.cpp
    pgxp.h
    resources.c
    resources.h
    save_state_version.h
    settings.c
    settings.h
    shader_cache_version.h
    sio.c
    sio.h
    spu.c
    spu.h
    system.c
    system.h
    texture_replacements.c
    texture_replacements.h
    timers.c
    timers.h
    timing_event.c
    timing_event.h
    types.h
)

set(RECOMPILER_SRCS
    cpu_recompiler_code_generator.cpp
    cpu_recompiler_code_generator.h
    cpu_recompiler_code_generator_generic.cpp
    cpu_recompiler_register_cache.cpp
    cpu_recompiler_register_cache.h
    cpu_recompiler_thunks.h
    cpu_recompiler_types.h
)

target_include_directories(core PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_include_directories(core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_link_libraries(core PUBLIC Threads::Threads common libretro-common)
target_link_libraries(core PRIVATE openbios)

if(WIN32)
  target_sources(core PRIVATE
    gpu_hw_d3d.c
    gpu_hw_d3d.h
    gpu_hw_d3d11.c
    host_display_d3d11.c
  )
  if(USE_D3D12)
    target_compile_definitions(core PUBLIC "USE_D3D12=1")
    target_sources(core PRIVATE
      gpu_hw_d3d12.c
      host_display_d3d12.c
    )
  endif()
  target_link_libraries(core PRIVATE winmm.lib)
endif()

if(HAVE_METAL)
  target_sources(core PRIVATE
    gpu_hw_metal.c
    gpu_metal.c
    gpu_metal.h
  )
endif()

if(${CPU_ARCH} STREQUAL "x64")
  target_include_directories(core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/../../dep/xbyak/xbyak")
  target_compile_definitions(core PUBLIC "WITH_RECOMPILER=1" "WITH_MMAP_FASTMEM=1")
  target_sources(core PRIVATE ${RECOMPILER_SRCS}
    cpu_recompiler_code_generator_x64.cpp
  )
  message("Building x64 recompiler")
elseif(${CPU_ARCH} STREQUAL "aarch32")
  target_compile_definitions(core PUBLIC "WITH_RECOMPILER=1")
  target_sources(core PRIVATE ${RECOMPILER_SRCS}
    cpu_recompiler_code_generator_aarch32.cpp
  )
  target_link_libraries(core PUBLIC vixl)
  message("Building AArch32 recompiler")
elseif(${CPU_ARCH} STREQUAL "aarch64")
  target_compile_definitions(core PUBLIC "WITH_RECOMPILER=1" "WITH_MMAP_FASTMEM=1")
  target_sources(core PRIVATE ${RECOMPILER_SRCS}
    cpu_recompiler_code_generator_aarch64.cpp
  )
  target_link_libraries(core PUBLIC vixl)
  message("Building AArch64 recompiler")
else()
  message("Not building recompiler")
endif()
