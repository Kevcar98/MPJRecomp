# CMake toolchain file: llvm-mingw (clang + lld, UCRT, x86_64).
# Usage: cmake -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/llvm-mingw.cmake ...
# The install location: -DLLVM_MINGW_ROOT=..., the LLVM_MINGW_ROOT environment variable, or llvm-mingw in this PC's
# tools folder (MPJ_TOOLS / mpj_paths.ini, cmake/mpj_paths.cmake).

include("${CMAKE_CURRENT_LIST_DIR}/mpj_paths.cmake")
if(NOT LLVM_MINGW_ROOT)
  if(DEFINED ENV{LLVM_MINGW_ROOT})
    set(LLVM_MINGW_ROOT "$ENV{LLVM_MINGW_ROOT}")
  else()
    mpj_path(MPJ_TOOLS tools)
    if(NOT MPJ_TOOLS)
      message(FATAL_ERROR "llvm-mingw not found: give -DLLVM_MINGW_ROOT=..., set LLVM_MINGW_ROOT, or set tools in mpj_paths.ini")
    endif()
    set(LLVM_MINGW_ROOT "${MPJ_TOOLS}/llvm-mingw")
  endif()
endif()

set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)

set(CMAKE_C_COMPILER   "${LLVM_MINGW_ROOT}/bin/clang.exe")
set(CMAKE_CXX_COMPILER "${LLVM_MINGW_ROOT}/bin/clang++.exe")
set(CMAKE_RC_COMPILER  "${LLVM_MINGW_ROOT}/bin/llvm-rc.exe")
set(CMAKE_AR           "${LLVM_MINGW_ROOT}/bin/llvm-ar.exe")
set(CMAKE_RANLIB       "${LLVM_MINGW_ROOT}/bin/llvm-ranlib.exe")

set(CMAKE_C_COMPILER_TARGET   x86_64-w64-windows-gnu)
set(CMAKE_CXX_COMPILER_TARGET x86_64-w64-windows-gnu)
