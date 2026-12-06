# B4S, 2026-12-06 (docs/research/present-gsr2-pacing.md): Snapdragon GSR 1's GLSL ES shader (SnapdragonStudios/
# snapdragon-gsr @ d926f07, BSD-3-Clause; tools/deps/fetch_deps.sh deps puts it in third_party/deps) made into
# the Vulkan variant the presenter uses (host_passes/gsr_pass.cpp). The upstream file is left as fetched; the
# copy in the build tree differs in three places only:
#   - #version 300 es -> 310 es (Vulkan needs ESSL 3.10 or later; textureGather is 3.10);
#   - its uniform block (set 0, binding 0) becomes a push constant block (16 bytes: ViewportInfo);
#   - "highp vec2(" -> "vec2(" (a precision qualifier on a constructor is not GLSL; the arguments are highp,
#     so the result is too).
# glslc then compiles it with -DUseUniformBlock and, for the edge direction variant, -DUseEdgeDirection.
#   cmake -DINPUT=<upstream .frag> -DOUTPUT=<build copy> -P sgsr_vulkan.cmake
set(EXPECTED_SHA256 0863ca68eaf10909ae5cf8455fb077497f80437580aa8e291aaca7529061934d)
file(SHA256 "${INPUT}" HASH)
if(NOT HASH STREQUAL EXPECTED_SHA256)
  message(FATAL_ERROR "${INPUT}: SHA-256 ${HASH}, expected ${EXPECTED_SHA256} (fetch it again: "
                      "rm -r third_party/deps/snapdragon-gsr; bash tools/deps/fetch_deps.sh deps)")
endif()
file(READ "${INPUT}" SRC)
function(replace_once FROM TO)
  string(FIND "${SRC}" "${FROM}" AT)
  if(AT EQUAL -1)
    message(FATAL_ERROR "sgsr_vulkan.cmake: '${FROM}' not found in ${INPUT}")
  endif()
  string(REPLACE "${FROM}" "${TO}" OUT "${SRC}")
  set(SRC "${OUT}" PARENT_SCOPE)
endfunction()
# ESSL wants #version first, before any comment: the note goes on the line after it.
replace_once("#version 300 es" "#version 310 es\n// Generated from the upstream file by runtime/gpu/compat/sgsr_vulkan.cmake")
replace_once("layout (set=0, binding = 0) uniform UniformBlock" "layout (push_constant) uniform UniformBlock")
replace_once("highp vec2(" "vec2(")
file(WRITE "${OUTPUT}" "${SRC}")
