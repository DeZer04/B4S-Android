# B4S-Android runtime: the PC port's HLE runtime (pcport/, from krixsan's
# Basara-4-Sumeragi-Native-PC @ 9fa72fd) built for Android arm64, with FEXCore
# as the guest CPU (b4s/). See README.md.
cmake_minimum_required(VERSION 3.22)
project(b4s_runtime C CXX ASM)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 20)

# Every phone that runs Turnip (Adreno 6xx and newer) has ARMv8.2 cores (Cortex-A55/A75 and later):
# LSE atomics inline instead of the outlined __aarch64_* helpers (~6 % of the GPU command thread
# in battle). FEXCore keeps its own flags (tools/fex/build_fexcore.sh).
# B4S_RCPC (an A/B experiment, off): +rcpc makes C++ acquire loads LDAPR (RCpc) instead of LDAR,
# which need not wait for earlier release stores; the Cortex-A55/A75 and later cores have it. The
# battle profile showed acquire loads stalling in the guest copy path (see gpu/shim/bbgpu.cpp
# B4S_FAST_COPY). Needs its own build tree (every object changes).
# B4S_ARMV80 (off; B4S, 2026-12-10): the ARMv8.0 build, an extra APK for phones whose cores lack LSE (Snapdragon
# 460/662/665/680/685: Cortex-A73/A53 with an Adreno 610), where the normal build dies with SIGILL. Atomics go
# through compiler-rt's outline helpers, which pick LSE or an LDAXR/STLXR loop from HWCAP at load time. FEXCore
# and the module get the same (tools/app/build_native_linux.sh CPU=v80; docs/research/armv80-2026-12-10.md).
option(B4S_RCPC "Acquire loads as LDAPR (-march=armv8.2-a+rcpc)" OFF)
option(B4S_ARMV80 "ARMv8.0 build: -march=armv8-a with outline atomics" OFF)
if(B4S_ARMV80)
  if(B4S_RCPC)
    message(FATAL_ERROR "B4S_RCPC needs ARMv8.3 cores; B4S_ARMV80 is for ARMv8.0 ones")
  endif()
  add_compile_options(-march=armv8-a $<$<COMPILE_LANGUAGE:C,CXX>:-moutline-atomics>)
elseif(B4S_RCPC)
  add_compile_options(-march=armv8.2-a+rcpc)
else()
  add_compile_options(-march=armv8.2-a)
endif()

# B4S, 2026-12-07 (build-flag review, A/B builds of libmain.so; each option at its default gives the build as before,
# and each one needs its own build tree like B4S_RCPC):
# B4S_FRAME_POINTER (on): frame records (x29) in every non-leaf function. The NDK's clang (r28c) keeps them on
# Android arm64 without any flag (-mframe-pointer=non-leaf), so bbgpu's -fno-omit-frame-pointer (gpu/android.cmake)
# changes nothing. Off: -fomit-frame-pointer on everything built here (FEXCore is prebuilt with its own flags), which
# frees x29 and drops the frame record where nothing else needs it. Crash reports and C++ exceptions unwind with
# .eh_frame either way; frame-chain walkers (simpleperf --call-graph fp, heapprofd) lose the chain.
option(B4S_FRAME_POINTER "Frame pointers (off: -fomit-frame-pointer)" ON)
if(NOT B4S_FRAME_POINTER)
  add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:-fomit-frame-pointer>)
endif()
# B4S_HIDDEN_VISIBILITY (off): libmain.so exports only what is looked up in it by name, from the version script
# written below (B4S_APP): JNI_OnLoad (SDL's), the Java_* natives (SDL's, b4s/app_android.c, b4s/shader_prepare.c)
# and SDL_main (SDLActivity's nativeRunMain dlsym's it). Nothing else imports from it: librecomp.so needs only libc
# (the bridge dlsym's the module's exports), the adrenotools hooks import from libhook_impl.so and libbloodframe.so
# from the system. Our targets compile with -fvisibility=hidden -fvisibility-inlines-hidden (global data addressed
# directly instead of through the GOT) and the script hides the rest (SDL's API, FEXCore, sirit, libc++), so
# --gc-sections (the NDK's default) can drop what only the export list kept. Off: ~12,400 exported symbols, as
# before. With it on, tombstones name only those few functions: symbolize with the unstripped libmain.so.
option(B4S_HIDDEN_VISIBILITY "Export only JNI_OnLoad, Java_* and SDL_main from libmain.so" OFF)
# B4S_THINLTO (off): ThinLTO (-flto=thin) for libmain.so's code: inlining across files in the renderer and the
# HLE runtime, and with B4S_HIDDEN_VISIBILITY the removal of functions nothing calls. Objects and archives then
# hold LLVM bitcode; the link does the code generation (longer, all cores).
# B4S_PGO (off; B4S, 2026-12-10, docs/research/pgo-thinlto-2026-12-10.md): profile-guided optimization of the same
# code. generate = an instrumented build that writes its counters on the phone (b4s/pgo_dump.c, into the app's files
# folder, which Kirim Log zips); use = a build with the merged profile B4S_PGO_PROFILE, whose file names must be this
# tree's (tools/app/build_native_linux.sh PGO=use puts tools/pgo/merge.sh's merged profile into them). A build-time
# switch only: there is no environment switch.
# Both leave libadrenotools and its hook libraries as they were (no LTO, no counters: the hooks are loaded into the
# GPU driver's linker namespace and have no profile runtime); see the B4S_APP block below.
option(B4S_THINLTO "ThinLTO (-flto=thin)" OFF)
set(B4S_PGO "off" CACHE STRING "Profile-guided optimization of libmain: off, generate or use")
set_property(CACHE B4S_PGO PROPERTY STRINGS off generate use)
set(B4S_PGO_PROFILE "" CACHE FILEPATH "B4S_PGO=use: the merged .profdata, with this tree's file names")
# The instrumented build's cost (docs/research/pgo-thinlto-2026-12-10.md §3; testers' weak phones must stay playable):
# B4S_PGO_UPDATE single (default) = plain counter increments, which the compiler keeps in registers inside loops;
# a few counts are lost where threads run the same code at once, which PGO tolerates. atomic = exact counts, but every
# increment is a memory atomic (an outline call on the ARMv8.0 build) and no loop promotion.
# B4S_PGO_VALUE_PROFILE (off): value profiling, i.e. a runtime call at every indirect call (the Vulkan dispatch table,
# virtual calls) and at every memcpy/memset of a variable size; it feeds indirect-call promotion and memcpy size
# specialization. Off in both the generate and the use build (they must agree, or the use build warns at every function
# with such a site).
set(B4S_PGO_UPDATE "single" CACHE STRING "B4S_PGO=generate: counter updates, single or atomic")
set_property(CACHE B4S_PGO_UPDATE PROPERTY STRINGS single atomic)
option(B4S_PGO_VALUE_PROFILE "B4S_PGO: value profiling (indirect calls, memcpy sizes)" OFF)
set(B4S_OPT_CFLAGS "") # C and C++ only; the .S files are assembled as before
set(B4S_OPT_LDFLAGS "")
if(B4S_THINLTO)
  list(APPEND B4S_OPT_CFLAGS -flto=thin)
  # lld's ThinLTO cache: a module whose bitcode did not change is not compiled again at the next link (pruned past
  # 4 GB or two weeks unused).
  list(APPEND B4S_OPT_LDFLAGS -flto=thin "LINKER:--thinlto-cache-dir=${CMAKE_BINARY_DIR}/thinlto-cache"
       "LINKER:--thinlto-cache-policy=cache_size_bytes=4g:prune_after=1209600s")
endif()
if(NOT B4S_PGO STREQUAL "off" AND NOT B4S_PGO_VALUE_PROFILE)
  list(APPEND B4S_OPT_CFLAGS "SHELL:-mllvm -disable-vp=true")
endif()
if(B4S_PGO STREQUAL "generate")
  if(NOT B4S_PGO_UPDATE MATCHES "^(single|atomic)$")
    message(FATAL_ERROR "B4S_PGO_UPDATE is single or atomic (not ${B4S_PGO_UPDATE})")
  endif()
  list(APPEND B4S_OPT_CFLAGS -fprofile-generate -fprofile-update=${B4S_PGO_UPDATE})
  list(APPEND B4S_OPT_LDFLAGS -fprofile-generate)
  add_compile_definitions(B4S_PGO_GENERATE=1)
elseif(B4S_PGO STREQUAL "use")
  if(NOT EXISTS "${B4S_PGO_PROFILE}")
    message(FATAL_ERROR "B4S_PGO=use needs B4S_PGO_PROFILE: the merged .profdata with this tree's file names "
                        "(tools/app/build_native_linux.sh PGO=use PGO_PROFILE=... makes it)")
  endif()
  # A function whose code changed since the profile (hash mismatch, inline and template functions included) or
  # that the profile does not have is built as without a profile; the use pass names each one in a warning
  # (build_native_linux.sh counts them: the profile's match rate). Not -fsplit-machine-functions: NDK r28c's clang
  # writes the split-off .cold parts an empty unwind entry, which aborted B2H's build at its first C++ exception
  # through one (Utage runtime/cmake/PublicProducts.cmake, MKW_SPLIT_FUNCTIONS).
  # The warnings stay warnings in the targets built with -Werror (sirit). "Not in the profile" also names the functions
  # the generate build's linker dropped as unused (--gc-sections takes their counters along): dead code, no loss.
  list(APPEND B4S_OPT_CFLAGS "-fprofile-use=${B4S_PGO_PROFILE}" -Wno-profile-instr-unprofiled -Wno-error=backend-plugin
       "SHELL:-mllvm -pgo-warn-missing-function" "SHELL:-mllvm -no-pgo-warn-mismatch-comdat-weak=false")
  # Whole functions marked hot or unlikely by the profile go to .text.hot / .text.unlikely, kept apart by the linker:
  # the battle's code in fewer pages (i-cache, iTLB).
  list(APPEND B4S_OPT_LDFLAGS "LINKER:-z,keep-text-section-prefix")
elseif(NOT B4S_PGO STREQUAL "off")
  message(FATAL_ERROR "B4S_PGO is off, generate or use (not ${B4S_PGO})")
endif()
foreach(flag IN LISTS B4S_OPT_CFLAGS)
  add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:${flag}>")
endforeach()
if(B4S_OPT_LDFLAGS)
  add_link_options(${B4S_OPT_LDFLAGS})
endif()

set(B4S_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/..)
set(PCPORT_REPO "F:/basara_work/Basara-4-Sumeragi-Native-PC" CACHE PATH "Read-only clone of the PC port")
set(SDL3_INCLUDE "F:/basara_work/U3Wii-Android/third_party/deps/SDL/include" CACHE PATH "SDL3 headers")
set(FEX_SRC ${B4S_ROOT}/third_party/FEX)
set(FEX_BUILD ${B4S_ROOT}/build/fex-android CACHE PATH "Output of tools/fex/build_fexcore.sh")

# LibAtrac9 (MIT), used by the AJM/NGS2 HLE.
file(GLOB B4S_ATRAC9 CONFIGURE_DEPENDS ${PCPORT_REPO}/third_party/LibAtrac9/C/src/*.c)
add_library(atrac9 STATIC ${B4S_ATRAC9})
target_compile_options(atrac9 PRIVATE -w)

# FEXCore, prebuilt by tools/fex/build_fexcore.sh.
add_library(fexcore INTERFACE)
target_include_directories(fexcore INTERFACE
  ${FEX_SRC}/FEXCore/include ${FEX_BUILD}/include ${FEX_SRC}/External/fmt/include
  ${FEX_SRC}/FEXHeaderUtils ${FEX_SRC}/External/unordered_dense/include)
target_compile_definitions(fexcore INTERFACE
  ARCHITECTURE_arm64=1 JIT_ARM64 FEX_DISABLE_TELEMETRY=1 FEXCORE_HAS_PRESERVE_ALL_ATTR=1
  "FEXCORE_PRESERVE_ALL_ATTR=__attribute__((preserve_all))")
target_compile_options(fexcore INTERFACE
  $<$<COMPILE_LANGUAGE:CXX>:-include ${B4S_ROOT}/patches/fex/compat/android_compat.h -fno-exceptions>)
target_link_libraries(fexcore INTERFACE
  ${FEX_BUILD}/FEXCore/Source/libFEXCore.a ${FEX_BUILD}/FEXCore/Source/libFEXCore_Base.a
  ${FEX_BUILD}/FEXCore/Source/libJemallocLibs.a ${FEX_BUILD}/External/rpmalloc/librpmalloc.a
  ${FEX_BUILD}/External/fmt/libfmt.a ${FEX_BUILD}/External/xxhash/cmake_unofficial/libxxhash.a
  ${FEX_BUILD}/External/cephes/libcephes_128bit.a ${FEX_BUILD}/External/SoftFloat-3e/libsoftfloat_3e.a
  dl log)

# B4S glue: FEX guest CPU, host-call trampoline, POSIX compat, Android logging.
add_library(b4s_core STATIC
  b4s/cpu_fex.cpp b4s/host_call.S b4s/compat_posix.c b4s/log_android.c b4s/thread_placement.c
  b4s/perf_android.c b4s/label_wait.c b4s/mem_pressure.c # memory pressure stats, B4S_MEM_HEADROOM_MB (docs/research/battle-stutter.md)
  b4s/cpu_cores.c # the core classes (cpu_capacity, else the clock) for the placement and the monitors (thread-budget.md §9)
  b4s/recomp_bridge.cpp b4s/recomp_bridge.S # static recompilation: B4S_RECOMP (docs/research/recomp-bridge.md)
  b4s/ndraw_stats.cpp # B4S_NDRAW_STATS (docs/research/ndraw-native-feasibility.md, Phase 1)
  b4s/diag_22690.cpp # B4S_DIAG_22690: near-miss telemetry for the all7d crash (LIFT, 2026-12-03)
  b4s/job_guard.cpp # B4S_JOB_GUARD: the 1.1.0 JobThread crash sites (docs/research/jobcrash-2026-12-10.md)
  b4s/pkgfs.c # the game read straight from its .pkg files: B4S_PKG_INDEX (docs/research/launcher-pkg.md)
  b4s/dedupfs.c # a deduplicated game folder (B4S Lite stage 2): B4S_DEDUP (docs/research/lite-edition-2026-12-09.md C8)
  b4s/gpu_stall.c # "GPU macet": waits for the GPU over 3 s, noted for the launcher
  b4s/input_latency.c) # the "Input latency:" line and B4S_INPUT_JIT (docs/research/input-latency-2026-12-10.md)
target_include_directories(b4s_core PUBLIC b4s pcport)
target_include_directories(b4s_core PRIVATE recomp/include)
target_link_libraries(b4s_core PUBLIC fexcore z)
include(b4s/pkgfs.cmake) # libdeflate for the .pkg reader when fetched (PKGFAST, docs/research/pkg-fast-read.md)
# The bridge calls b4s_ndraw_init through a weak reference (its tests leave ndraw_stats.cpp out), which alone
# does not pull the object out of the archive.
target_link_options(b4s_core INTERFACE "LINKER:--undefined=b4s_ndraw_init" "LINKER:--undefined=b4s_diag_init"
  "LINKER:--undefined=b4s_job_guard_init")

# The PC port's runtime sources (probe.c, the x86 loader, is replaced by b4s/loader.c).
file(GLOB B4S_PCPORT CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/pcport/*.c)
list(REMOVE_ITEM B4S_PCPORT ${CMAKE_CURRENT_SOURCE_DIR}/pcport/probe.c)
add_library(pcport OBJECT ${B4S_PCPORT})
target_include_directories(pcport PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/pcport
  ${CMAKE_CURRENT_SOURCE_DIR}/b4s
  ${PCPORT_REPO}
  ${PCPORT_REPO}/third_party/LibAtrac9/C/src
  ${SDL3_INCLUDE})
target_compile_definitions(pcport PRIVATE _GNU_SOURCE B4S_ANDROID=1)
target_compile_options(pcport PRIVATE -Wall -Wextra -Wno-unused-parameter)

# Phase 1 gate binary for adb shell: the game boots under FEX with a headless GPU and a
# null SDL (audio sink, no input) until its first command submission.
add_executable(b4s_headless
  b4s/loader.c b4s/gpu_headless.c b4s/sdl_headless.c b4s/avplayer_standalone.cpp $<TARGET_OBJECTS:pcport>)
target_include_directories(b4s_headless PRIVATE pcport b4s ${SDL3_INCLUDE})
target_compile_definitions(b4s_headless PRIVATE _GNU_SOURCE B4S_ANDROID=1)
target_compile_options(b4s_headless PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_include_directories(b4s_headless PRIVATE gpu/shadps4)
set_target_properties(b4s_headless PROPERTIES CXX_STANDARD 23)
target_link_libraries(b4s_headless PRIVATE b4s_core atrac9 mediandk -static-libstdc++ m)

# Phase 3: the renderer (gpu/, shadPS4-based) as a static library; see gpu/android.cmake.
include(gpu/android.cmake)

# Phase 3 test binary for adb shell: the game under FEX with the real renderer. With no display,
# B4S_HEADLESS=1 renders into offscreen images and B4S_VK_DRIVER=<Turnip HAL .so> loads the
# driver directly; BB_FINAL_DUMP_TRIGGER=<file> saves the next frame (raw BGRA) when the file
# exists. Input and audio are still the null SDL.
add_executable(b4s_gpu b4s/loader.c b4s/vk_driver.c b4s/kbase_import_hook.c b4s/sdl_headless.c b4s/sdl_headless_video.c
  $<TARGET_OBJECTS:pcport>)
target_include_directories(b4s_gpu PRIVATE pcport b4s ${SDL3_INCLUDE} ${B4S_ROOT}/third_party/deps/Vulkan-Headers/include)
target_compile_definitions(b4s_gpu PRIVATE _GNU_SOURCE B4S_ANDROID=1)
target_compile_options(b4s_gpu PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(b4s_gpu PRIVATE bbgpu b4s_core atrac9 -static-libstdc++ m)
target_link_options(b4s_gpu PRIVATE -Wl,--error-limit=0)

# Phase 5: the Android app's native library, libmain.so (SDL's SDLActivity loads it; see app/ and
# tools/app/build_apk.ps1, which configures its own build tree with -DB4S_APP=ON; the adb test
# binaries above are not affected). Inside: the loader as SDL_main (b4s/app_android.c), the
# runtime, the renderer, real SDL3 (the surface, gamepads, AAudio) and libadrenotools, which loads
# the player's Turnip under a second copy of the system Vulkan loader, so the loader's WSI works.
option(B4S_APP "Build the Android app's libmain.so" OFF)
if(B4S_APP)
  set(SDL3_SOURCE "F:/basara_work/U3Wii-Android/third_party/deps/SDL" CACHE PATH "SDL3 source tree (3.4.4)")
  set(ADRENOTOOLS_SOURCE "F:/basara_work/U3Wii-Android/third_party/src/libadrenotools" CACHE PATH
      "libadrenotools source (BSD-2-Clause)")
  set(SDL_SHARED OFF CACHE BOOL "" FORCE)
  set(SDL_STATIC ON CACHE BOOL "" FORCE)
  set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
  set(SDL_TESTS OFF CACHE BOOL "" FORCE)
  set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(SDL_DISABLE_INSTALL ON CACHE BOOL "" FORCE)
  add_subdirectory(${SDL3_SOURCE} ${CMAKE_BINARY_DIR}/SDL3 EXCLUDE_FROM_ALL)
  # B4S, 2026-12-10: libadrenotools (its static part in libmain.so, the hook libraries beside it) without
  # B4S_THINLTO's and B4S_PGO's flags: the hooks run in the GPU driver's linker namespace, with no profile runtime
  # (instrumented, they would not link: -Wl,--no-undefined), and stay the same libraries as in the normal build.
  # The folder's options are set aside while the subdirectory is read (it copies them), then put back.
  get_directory_property(b4s_copts COMPILE_OPTIONS)
  get_directory_property(b4s_lopts LINK_OPTIONS)
  set(b4s_copts_plain ${b4s_copts})
  foreach(flag IN LISTS B4S_OPT_CFLAGS)
    list(REMOVE_ITEM b4s_copts_plain "$<$<COMPILE_LANGUAGE:C,CXX>:${flag}>")
  endforeach()
  set(b4s_lopts_plain ${b4s_lopts})
  if(B4S_OPT_LDFLAGS)
    list(REMOVE_ITEM b4s_lopts_plain ${B4S_OPT_LDFLAGS})
  endif()
  set_directory_properties(PROPERTIES COMPILE_OPTIONS "${b4s_copts_plain}" LINK_OPTIONS "${b4s_lopts_plain}")
  add_subdirectory(${ADRENOTOOLS_SOURCE} ${CMAKE_BINARY_DIR}/adrenotools EXCLUDE_FROM_ALL)
  set_directory_properties(PROPERTIES COMPILE_OPTIONS "${b4s_copts}" LINK_OPTIONS "${b4s_lopts}")

  add_library(b4s_main SHARED b4s/app_android.c b4s/loader.c b4s/vk_driver.c
    b4s/kbase_import_hook.c # B4S_KBASE_IMPORT (docs/research/mali-0x88-root-cause-2026-12-09.md)
    b4s/shader_prepare.c # the launcher's shader preparation (JNI ShaderPrepare.nativePrepare)
    $<TARGET_OBJECTS:pcport>)
  set_target_properties(b4s_main PROPERTIES OUTPUT_NAME main)
  target_include_directories(b4s_main PRIVATE pcport b4s ${SDL3_INCLUDE} ${B4S_ROOT}/third_party/deps/Vulkan-Headers/include)
  target_compile_definitions(b4s_main PRIVATE _GNU_SOURCE B4S_ANDROID=1 B4S_APP=1 B4S_ADRENOTOOLS=1)
  target_compile_options(b4s_main PRIVATE -Wall -Wextra -Wno-unused-parameter)
  target_link_libraries(b4s_main PRIVATE bbgpu b4s_core atrac9 SDL3::SDL3-static adrenotools android log
    -static-libstdc++ m)
  # 16 KiB-page phones (Android 15+) load it too; the hooks are loaded from nativeLibraryDir.
  # B4S, 2026-12-02: -Bsymbolic-functions binds libmain's calls to its own functions at link time; with
  # every C++ symbol exported they went through PLT stubs (3.8 % of the GPU command thread on the X6).
  # Nothing interposes them (the adrenotools hooks live in the driver's namespace).
  target_link_options(b4s_main PRIVATE -Wl,-z,max-page-size=16384 -Wl,--error-limit=0 -Wl,-Bsymbolic-functions)
  add_dependencies(b4s_main main_hook file_redirect_hook gsl_alloc_hook hook_impl)
  # B4S_PGO=generate: the writer of the counters (b4s/pgo_dump.c, started from SDL_main). The game's clean ends are
  # _Exit(0) (the SDL quit, gpu/shim/bbgpu.cpp) and _exit(0) (runtime_restart, b4s/loader.c), which skip the profile
  # runtime's write at exit: the linker sends exit, _exit and _Exit through pgo_dump.c's wrappers instead, so those
  # files stay as in the other builds.
  if(B4S_PGO STREQUAL "generate")
    target_sources(b4s_main PRIVATE b4s/pgo_dump.c)
    target_link_options(b4s_main PRIVATE "LINKER:--wrap=exit,--wrap=_exit,--wrap=_Exit")
  endif()
endif()

# B4S_HIDDEN_VISIBILITY (above): our code hidden, and libmain.so's export list. --no-undefined-version (the NDK's)
# fails the link when a name listed here is gone.
if(B4S_HIDDEN_VISIBILITY)
  set_target_properties(bbgpu b4s_core pcport atrac9 PROPERTIES
    C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
  if(B4S_APP)
    set_target_properties(b4s_main PROPERTIES
      C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
    set(B4S_EXPORTS_MAP ${CMAKE_BINARY_DIR}/libmain_exports.map)
    file(CONFIGURE OUTPUT ${B4S_EXPORTS_MAP} @ONLY
      CONTENT "{\n  global:\n    JNI_OnLoad;\n    SDL_main;\n    Java_*;\n  local:\n    *;\n};\n")
    target_link_options(b4s_main PRIVATE -Wl,--version-script=${B4S_EXPORTS_MAP})
    set_property(TARGET b4s_main APPEND PROPERTY LINK_DEPENDS ${B4S_EXPORTS_MAP})
  endif()
endif()
