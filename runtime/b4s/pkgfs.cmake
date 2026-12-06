# B4S-Android: libdeflate's decompression files for the .pkg reader (b4s/pkgfs.c: B4S_PKG_INFLATE, the disk
# cache's CRC-32; PKGFAST, docs/research/pkg-fast-read.md). third_party/deps/libdeflate (v1.25, MIT) comes from
# `tools/deps/fetch_deps.sh deflate`; without it pkgfs.c inflates with zlib alone and the build goes on.
set(B4S_LIBDEFLATE ${B4S_ROOT}/third_party/deps/libdeflate)
if(EXISTS ${B4S_LIBDEFLATE}/libdeflate.h)
  add_library(b4s_libdeflate STATIC
    ${B4S_LIBDEFLATE}/lib/deflate_decompress.c ${B4S_LIBDEFLATE}/lib/zlib_decompress.c
    ${B4S_LIBDEFLATE}/lib/adler32.c ${B4S_LIBDEFLATE}/lib/crc32.c ${B4S_LIBDEFLATE}/lib/utils.c
    ${B4S_LIBDEFLATE}/lib/arm/cpu_features.c ${B4S_LIBDEFLATE}/lib/x86/cpu_features.c)
  target_include_directories(b4s_libdeflate PUBLIC ${B4S_LIBDEFLATE})
  target_compile_options(b4s_libdeflate PRIVATE -O2 -w)
  target_compile_definitions(b4s_libdeflate INTERFACE B4S_HAVE_LIBDEFLATE=1)
  target_link_libraries(b4s_core PUBLIC b4s_libdeflate)
  message(STATUS "pkgfs: libdeflate from ${B4S_LIBDEFLATE}")
else()
  message(STATUS "pkgfs: no libdeflate (tools/deps/fetch_deps.sh deflate): the .pkg reader inflates with zlib")
endif()
