# tools/shader/shaderc: the runtime's shader recompiler (runtime/gpu/shadps4/shader_recompiler) as a host
# CLI for offline translation (docs/research/shader-offline.md). Linux x86-64, clang:
#   cmake -G Ninja -S tools/shader/shaderc -B build/shaderc -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_C_COMPILER=clang \
#         -DCMAKE_BUILD_TYPE=Release && ninja -C build/shaderc
cmake_minimum_required(VERSION 3.20)
project(b4s_shaderc C CXX)

get_filename_component(B4S_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../.. ABSOLUTE)
set(GPU ${B4S_ROOT}/runtime/gpu)
set(DEPS ${B4S_ROOT}/third_party/deps)
set(FMT ${B4S_ROOT}/third_party/FEX/External/fmt)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_FUZZERS OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF)
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
add_subdirectory(${GPU}/third_party/miniz ${CMAKE_BINARY_DIR}/miniz EXCLUDE_FROM_ALL)
unset(CMAKE_POLICY_VERSION_MINIMUM)
set(SIRIT_USE_SYSTEM_SPIRV_HEADERS OFF CACHE BOOL "" FORCE)
add_subdirectory(${GPU}/third_party/sirit ${CMAKE_BINARY_DIR}/sirit EXCLUDE_FROM_ALL)

file(GLOB_RECURSE RECOMPILER CONFIGURE_DEPENDS ${GPU}/shadps4/shader_recompiler/*.cpp)
set(COMMON error.cpp io_file.cpp path_util.cpp string_util.cpp thread.cpp signal_context.cpp number_utils.cpp)
list(TRANSFORM COMMON PREPEND ${GPU}/shadps4/common/)

add_executable(b4s-shaderc main.cpp stubs.cpp ${RECOMPILER} ${COMMON}
  ${GPU}/shadps4/video_core/amdgpu/pixel_format.cpp
  ${GPU}/shim/common/assert.cpp ${GPU}/shim/common/logging/log.cpp
  ${FMT}/src/format.cc ${FMT}/src/os.cc)
# stub/ first (Zydis stand-in, empty buffer cache header), then the runtime's own order (android.cmake)
target_include_directories(b4s-shaderc BEFORE PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/stub)
target_include_directories(b4s-shaderc PRIVATE
  ${GPU}/shim ${GPU}/shadps4 ${GPU}/third_party/gcn/include ${GPU}/third_party/half/include
  ${GPU}/third_party/xbyak ${DEPS}/boost ${DEPS}/Vulkan-Headers/include ${DEPS}/robin-map/include
  ${FMT}/include ${GPU}/third_party/magic_enum/include ${GPU}/third_party/magic_enum/include/magic_enum)
target_compile_definitions(b4s-shaderc PRIVATE BOOST_ASIO_STANDALONE NDEBUG)
target_compile_options(b4s-shaderc PRIVATE -Wno-deprecated-declarations -Wno-missing-field-initializers
  -Wno-unknown-attributes -Wno-ignored-attributes)
target_link_libraries(b4s-shaderc PRIVATE sirit miniz pthread)

# B4S_SELECT_MEMO's per-stage key (runtime/gpu/shim/bbport_select_memo_sharps.h) against the real StageSpecialization
# (docs/research/native-engine-2026-12-10.md §6): not in the default build; `ninja test-select-memo-spec`.
add_executable(test-select-memo-spec EXCLUDE_FROM_ALL test_select_memo_spec.cpp stubs.cpp ${RECOMPILER} ${COMMON}
  ${GPU}/shadps4/video_core/amdgpu/pixel_format.cpp
  ${GPU}/shim/common/assert.cpp ${GPU}/shim/common/logging/log.cpp
  ${FMT}/src/format.cc ${FMT}/src/os.cc)
target_include_directories(test-select-memo-spec BEFORE PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/stub)
target_include_directories(test-select-memo-spec PRIVATE
  ${GPU}/shim ${GPU}/shadps4 ${GPU}/third_party/gcn/include ${GPU}/third_party/half/include
  ${GPU}/third_party/xbyak ${DEPS}/boost ${DEPS}/Vulkan-Headers/include ${DEPS}/robin-map/include
  ${FMT}/include ${GPU}/third_party/magic_enum/include ${GPU}/third_party/magic_enum/include/magic_enum)
target_compile_definitions(test-select-memo-spec PRIVATE BOOST_ASIO_STANDALONE NDEBUG)
target_compile_options(test-select-memo-spec PRIVATE -Wno-deprecated-declarations -Wno-missing-field-initializers
  -Wno-unknown-attributes -Wno-ignored-attributes)
target_link_libraries(test-select-memo-spec PRIVATE sirit miniz pthread)
