# B4S-Android: the PC port's renderer (gpu/: shadPS4's video core + shader recompiler, the
# Gnm/VideoOut drivers and the port's shims) built for Android arm64. Included from
# runtime/CMakeLists.txt; the PC build (gpu/CMakeLists.txt) is kept for reference only.
#
# Differences from the PC build:
#   - static library, linked into the runtime executable (runtime_* symbols resolve at link)
#   - no X11, Zydis or xbyak: the SRT walker is bytecode for an interpreter (compat/srt_vm.*)
#   - no FFmpeg: AvPlayer decodes with the phone's MediaCodec (compat/avplayer_android.cpp)
#   - vk_low_latency.h, vk_checkpoints.h and host_passes/aa_pass.h are missing from the PC repo
#     (its .gitignore): compat/video_core/ has minimal stand-ins
#   - libc++ 19 has std::jthread/stop_token only with -fexperimental-library
#   - host shaders compiled with the NDK's glslc
#   - no -ftls-model=initial-exec (the library ends up in a dlopen'ed .so in the APK)
set(BBGPU_DIR ${CMAKE_CURRENT_SOURCE_DIR}/gpu)
set(B4S_DEPS ${B4S_ROOT}/third_party/deps)

# ---- third-party dependencies ----
set(Vulkan_INCLUDE_DIR ${B4S_DEPS}/Vulkan-Headers/include CACHE PATH "" FORCE)
set(Vulkan_LIBRARY ${CMAKE_SYSROOT}/usr/lib/aarch64-linux-android/${ANDROID_PLATFORM_LEVEL}/libvulkan.so
    CACHE FILEPATH "" FORCE)
find_package(Vulkan REQUIRED)

add_library(b4s_gpu_deps INTERFACE)
target_include_directories(b4s_gpu_deps INTERFACE
  ${B4S_DEPS}/Vulkan-Headers/include
  ${B4S_DEPS}/VulkanMemoryAllocator/include
  ${B4S_DEPS}/robin-map/include
  ${B4S_DEPS}/boost
  ${FEX_SRC}/External/fmt/include
  ${FEX_SRC}/External/xxhash
  ${BBGPU_DIR}/third_party/magic_enum/include
  ${BBGPU_DIR}/third_party/magic_enum/include/magic_enum
  ${SDL3_INCLUDE})
target_link_libraries(b4s_gpu_deps INTERFACE
  ${FEX_BUILD}/External/fmt/libfmt.a ${FEX_BUILD}/External/xxhash/cmake_unofficial/libxxhash.a)

set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_FUZZERS OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF)
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
add_subdirectory(${BBGPU_DIR}/third_party/miniz ${CMAKE_BINARY_DIR}/miniz EXCLUDE_FROM_ALL)
unset(CMAKE_POLICY_VERSION_MINIMUM)
add_library(miniz::miniz ALIAS miniz)

set(SIRIT_USE_SYSTEM_SPIRV_HEADERS OFF CACHE BOOL "" FORCE)
add_subdirectory(${BBGPU_DIR}/third_party/sirit ${CMAKE_BINARY_DIR}/sirit EXCLUDE_FROM_ALL)

set(FFX_VK_PORTABLE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(FFX_VK_PORTABLE_BUILD_PROBE OFF CACHE BOOL "" FORCE)
set(FFX_VK_PORTABLE_INSTALL OFF CACHE BOOL "" FORCE)
add_subdirectory(${BBGPU_DIR}/third_party/fsr-vulkan ${CMAKE_BINARY_DIR}/fsr-vulkan EXCLUDE_FROM_ALL)

# ---- host shaders -> headers (const uint32_t SYMBOL[], as glslangValidator --vn writes) ----
file(GLOB B4S_GLSLC "${ANDROID_NDK}/shader-tools/*/glslc*")
list(GET B4S_GLSLC 0 B4S_GLSLC)
set(SHADER_SRC ${BBGPU_DIR}/shadps4/video_core/host_shaders)
set(SHADER_INCLUDE ${CMAKE_BINARY_DIR}/gpu-include)
set(SHADER_DIR ${SHADER_INCLUDE}/video_core/host_shaders)
set(SHADER_HEADERS "")
function(add_host_shader FILENAME SHADER_NAME)
  set(OUT ${SHADER_DIR}/${SHADER_NAME}.h)
  string(TOUPPER ${SHADER_NAME} SYMBOL)
  set(DEFINES ${ARGN})
  list(TRANSFORM DEFINES PREPEND "-D")
  add_custom_command(OUTPUT ${OUT}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${SHADER_DIR}
    COMMAND ${B4S_GLSLC} --target-env=vulkan1.3 -mfmt=c -o ${OUT}.inc ${DEFINES} ${SHADER_SRC}/${FILENAME}
    COMMAND ${CMAKE_COMMAND} -DINPUT=${OUT}.inc -DOUTPUT=${OUT} -DSYMBOL=${SYMBOL}
            -P ${BBGPU_DIR}/compat/wrap_spirv_header.cmake
    DEPENDS ${SHADER_SRC}/${FILENAME} ${BBGPU_DIR}/compat/wrap_spirv_header.cmake VERBATIM)
  set(SHADER_HEADERS ${SHADER_HEADERS} ${OUT} PARENT_SCOPE)
endfunction()
# The list below is the PC build's (gpu/CMakeLists.txt).
add_host_shader(color_to_ms_depth.frag color_to_ms_depth_frag)
add_host_shader(ms_image_blit.frag ms_image_blit_frag)
add_host_shader(ms_image_blit.frag ms_image_blit_msaa_frag SRC_MSAA=1)
add_host_shader(fault_buffer_process.comp fault_buffer_process_comp)
add_host_shader(fs_tri.vert fs_tri_vert)
add_host_shader(fsr.comp fsr_easu_comp SAMPLE_EASU=1)
add_host_shader(fsr.comp fsr_rcas_comp SAMPLE_RCAS=1)
add_host_shader(post_process.frag post_process_frag)
add_host_shader(camera_motion.comp camera_motion_comp)
add_host_shader(upscale_merge.comp upscale_merge_comp)
add_host_shader(upscale_reactive.comp upscale_reactive_comp)
add_host_shader(taa.comp taa_comp)
add_host_shader(taa_sharpen.comp taa_sharpen_comp)
add_host_shader(taa_sharpen.comp taa_sharpen_ldr_comp LDR_OUTPUT=1)
add_host_shader(fsr4_color.comp fsr4_decode_comp)
add_host_shader(fsr4_color.comp fsr4_encode_comp ENCODE=1)
add_host_shader(ctr_fsr4_pack.comp ctr_fsr4_pack_comp)
add_host_shader(fg_convert.comp fg_convert_comp)
add_host_shader(fsr4_reactive.comp fsr4_reactive_comp)
add_host_shader(ctr_fsr3_inputs.comp ctr_fsr3_inputs_comp)
add_host_shader(ctr_fsr3_inputs.comp ctr_fsr3_inputs_d_comp DEPTH_MSAA=1)
add_host_shader(ctr_fsr3_inputs.comp ctr_fsr3_inputs_v_comp VELOCITY_MSAA=1)
add_host_shader(ctr_fsr3_inputs.comp ctr_fsr3_inputs_dv_comp DEPTH_MSAA=1 VELOCITY_MSAA=1)
add_host_shader(buffer_multi_copy.comp buffer_multi_copy_comp)
add_host_shader(depth_resample.frag depth_resample_frag)
add_host_shader(depth_resample.frag depth_stencil_resample_frag HAS_STENCIL=1)
add_host_shader(depth_resample.frag depth_stencil_bits_frag STENCIL_BITS=1)
add_host_shader(camera_motion.comp camera_motion_debug_comp DEBUG_OVERLAY=1)
foreach(BPP IN ITEMS 8 16 32 64 96 128)
  add_host_shader(tiling.comp tiling_micro_${BPP}_comp BITS_PER_PIXEL=${BPP} IS_MACRO_TILED=0)
  add_host_shader(tiling.comp tiling_macro_${BPP}_comp BITS_PER_PIXEL=${BPP} IS_MACRO_TILED=1)
endforeach()
# B4S, 2026-12-08: BC -> EAC/ETC2 transcode (B4S_BC_TRANSCODE, texture_cache/tex_mem.h).
add_host_shader(bc45_to_eac.comp bc45_to_eac_comp)
foreach(BC IN ITEMS BC1 BC2 BC3 BC7)
  string(TOLOWER ${BC} BC_NAME)
  add_host_shader(bc_to_etc2.comp bc_to_etc2_${BC_NAME}_comp SRC_${BC}=1)
endforeach()
# B4S, 2026-12-06: Snapdragon GSR 1 (B4S_UPSCALE=gsr, host_passes/gsr_pass.cpp), made from the upstream shader
# that tools/deps/fetch_deps.sh deps fetches (compat/sgsr_vulkan.cmake). Without it the pass is left out and
# B4S_UPSCALE=gsr says so in the log.
set(B4S_SGSR_UPSTREAM ${B4S_DEPS}/snapdragon-gsr/sgsr/v1/include/glsl/sgsr1_shader_mobile_edge_direction.frag)
if(EXISTS ${B4S_SGSR_UPSTREAM})
  set(B4S_SGSR_GLSL ${SHADER_DIR}/sgsr1_vulkan.frag)
  add_custom_command(OUTPUT ${B4S_SGSR_GLSL}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${SHADER_DIR}
    COMMAND ${CMAKE_COMMAND} -DINPUT=${B4S_SGSR_UPSTREAM} -DOUTPUT=${B4S_SGSR_GLSL}
            -P ${BBGPU_DIR}/compat/sgsr_vulkan.cmake
    DEPENDS ${B4S_SGSR_UPSTREAM} ${BBGPU_DIR}/compat/sgsr_vulkan.cmake VERBATIM)
  foreach(VARIANT IN ITEMS sgsr1_edge_frag sgsr1_frag)
    set(OUT ${SHADER_DIR}/${VARIANT}.h)
    string(TOUPPER ${VARIANT} SYMBOL)
    set(EDGE "")
    if(VARIANT STREQUAL "sgsr1_edge_frag")
      set(EDGE -DUseEdgeDirection)
    endif()
    add_custom_command(OUTPUT ${OUT}
      COMMAND ${B4S_GLSLC} --target-env=vulkan1.3 -mfmt=c -o ${OUT}.inc -DUseUniformBlock ${EDGE} ${B4S_SGSR_GLSL}
      COMMAND ${CMAKE_COMMAND} -DINPUT=${OUT}.inc -DOUTPUT=${OUT} -DSYMBOL=${SYMBOL}
              -P ${BBGPU_DIR}/compat/wrap_spirv_header.cmake
      DEPENDS ${B4S_SGSR_GLSL} ${BBGPU_DIR}/compat/wrap_spirv_header.cmake VERBATIM)
    list(APPEND SHADER_HEADERS ${OUT})
  endforeach()
  add_host_shader(sgsr1.vert sgsr1_vert)
  set(B4S_HAVE_SGSR ON)
else()
  message(WARNING "${B4S_SGSR_UPSTREAM} is missing (bash tools/deps/fetch_deps.sh deps): "
                  "the Snapdragon GSR present pass (B4S_UPSCALE=gsr) is left out of this build")
  set(B4S_HAVE_SGSR OFF)
endif()
add_custom_target(b4s_host_shaders DEPENDS ${SHADER_HEADERS})

# ---- the renderer library ----
file(GLOB_RECURSE BBGPU_VIDEO_CORE CONFIGURE_DEPENDS ${BBGPU_DIR}/shadps4/video_core/*.cpp)
file(GLOB_RECURSE BBGPU_RECOMPILER CONFIGURE_DEPENDS ${BBGPU_DIR}/shadps4/shader_recompiler/*.cpp)
list(FILTER BBGPU_VIDEO_CORE EXCLUDE REGEX "renderdoc\\.cpp$")
set(BBGPU_COMMON
  error.cpp io_file.cpp native_clock.cpp number_utils.cpp path_util.cpp rdtsc.cpp spin_lock.cpp
  recursive_lock.cpp string_util.cpp thread.cpp signal_context.cpp)
list(TRANSFORM BBGPU_COMMON PREPEND ${BBGPU_DIR}/shadps4/common/)
file(GLOB BBGPU_SHIM CONFIGURE_DEPENDS ${BBGPU_DIR}/shim/*.cpp ${BBGPU_DIR}/shim/*/*.cpp)
add_library(bbgpu STATIC
  ${BBGPU_VIDEO_CORE} ${BBGPU_RECOMPILER} ${BBGPU_COMMON} ${BBGPU_SHIM}
  ${BBGPU_DIR}/shim/common/logging/log.cpp
  ${BBGPU_DIR}/shadps4/core/libraries/gnmdriver/gnmdriver.cpp
  ${BBGPU_DIR}/shadps4/core/libraries/videoout/driver.cpp
  ${BBGPU_DIR}/shadps4/core/libraries/videoout/video_out.cpp
  ${BBGPU_DIR}/shadps4/core/libraries/kernel/equeue.cpp
  ${BBGPU_DIR}/compat/avplayer_android.cpp
  ${BBGPU_DIR}/compat/srt_vm.cpp
  ${BBGPU_DIR}/compat/srt_vm_loads.S
  ${BBGPU_DIR}/third_party/imgui/imgui.cpp ${BBGPU_DIR}/third_party/imgui/imgui_draw.cpp
  ${BBGPU_DIR}/third_party/imgui/imgui_tables.cpp ${BBGPU_DIR}/third_party/imgui/imgui_widgets.cpp
  ${BBGPU_DIR}/third_party/imgui/backends/imgui_impl_vulkan.cpp)
add_dependencies(bbgpu b4s_host_shaders)
set_target_properties(bbgpu PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
# compat/ first: x86intrin.h and the SRT walker headers replace the x86 ones.
target_include_directories(bbgpu BEFORE PRIVATE ${BBGPU_DIR}/compat)
target_include_directories(bbgpu PRIVATE
  ${BBGPU_DIR}/shim ${BBGPU_DIR}/shadps4 ${SHADER_INCLUDE}
  ${BBGPU_DIR}/third_party/gcn/include ${BBGPU_DIR}/third_party/half/include
  ${BBGPU_DIR}/third_party/imgui ${BBGPU_DIR}/third_party/imgui/backends)
target_compile_definitions(bbgpu PRIVATE BOOST_ASIO_STANDALONE NDEBUG IMGUI_IMPL_VULKAN_NO_PROTOTYPES
  BB_FONT_PATH="${BBGPU_DIR}/third_party/fonts/DejaVuSans.ttf" B4S_ANDROID=1)
if(B4S_HAVE_SGSR)
  target_compile_definitions(bbgpu PRIVATE B4S_HAVE_SGSR=1) # host_passes/gsr_pass.cpp
endif()
target_compile_options(bbgpu PRIVATE
  "$<$<COMPILE_LANGUAGE:CXX>:-include${BBGPU_DIR}/compat/b4s_gpu_compat.h>"
  "$<$<COMPILE_LANGUAGE:CXX>:-include${B4S_ROOT}/patches/fex/compat/atomic_ref_compat.h>"
  $<$<COMPILE_LANGUAGE:CXX>:-fexperimental-library>
  $<$<BOOL:${B4S_FRAME_POINTER}>:-fno-omit-frame-pointer> # B4S_FRAME_POINTER (runtime/CMakeLists.txt)
  -Wno-deprecated-declarations -Wno-missing-field-initializers
  -Wno-unknown-attributes -Wno-ignored-attributes)
set_source_files_properties(
  ${BBGPU_DIR}/third_party/imgui/imgui.cpp ${BBGPU_DIR}/third_party/imgui/imgui_draw.cpp
  ${BBGPU_DIR}/third_party/imgui/imgui_tables.cpp ${BBGPU_DIR}/third_party/imgui/imgui_widgets.cpp
  ${BBGPU_DIR}/third_party/imgui/backends/imgui_impl_vulkan.cpp PROPERTIES
  COMPILE_OPTIONS "-fvisibility=hidden;-fvisibility-inlines-hidden")
set_source_files_properties(${BBGPU_DIR}/shim/bbport_overlay.cpp PROPERTIES
  OBJECT_DEPENDS "${BBGPU_DIR}/third_party/fonts/DejaVuSans.ttf")
target_link_libraries(bbgpu PRIVATE ffx-vulkan::portable ffx-vulkan::fsr4-v07-vulkan
  ffx-vulkan::fsr3-vk-framegeneration-3.1.6)
target_link_libraries(bbgpu PUBLIC b4s_gpu_deps miniz::miniz sirit mediandk android log)
# AvPlayer calls the game's allocators and event callback through the guest CPU (b4s/b4s_cpu.h).
set_source_files_properties(${BBGPU_DIR}/compat/avplayer_android.cpp PROPERTIES
  INCLUDE_DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/b4s)
