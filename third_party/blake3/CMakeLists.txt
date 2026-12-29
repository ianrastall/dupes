# BLAKE3 1.8.9, unmodified files from https://github.com/BLAKE3-team/BLAKE3
# (commit 3d2992d47ca48a023da9f20dd458d1dadc3ab895, folder c/). Only this file
# is ours. To update, copy the same files from a newer tag.
if(NOT (CMAKE_SIZEOF_VOID_P EQUAL 8 AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64)$"))
  message(FATAL_ERROR "Only x64 is set up. For ARM64, add upstream's blake3_neon.c here.")
endif()

add_library(blake3 STATIC blake3.c blake3_dispatch.c blake3_portable.c)
target_include_directories(blake3 SYSTEM PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

# The best version for the CPU is picked at run time.
if(MSVC)
  enable_language(ASM_MASM)
  set(suffix windows_msvc.asm)
else()
  enable_language(ASM)
  set(suffix windows_gnu.S)
endif()
foreach(simd sse2 sse41 avx2 avx512)
  target_sources(blake3 PRIVATE blake3_${simd}_x86-64_${suffix})
endforeach()
