# System layer: mpjrt.dll (runtime the lifted module DLLs link against) and mpj.exe (launcher).
#   cmake -S system -B <work>/build/system -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/llvm-mingw.cmake [-DMPJ_WORK=<work>]
#   cmake --build <work>/build/system
# (<work> and the tools folder: -D, MPJ_WORK / MPJ_TOOLS, or mpj_paths.ini at the repo root: cmake/mpj_paths.cmake)
cmake_minimum_required(VERSION 3.25)
project(mpj_system C)
set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
# source paths kept in the binaries (__FILE__ in asserts) relative to the repo, not this PC's folders (the release
# ships these DLLs)
get_filename_component(MPJ_REPO_DIR "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
add_compile_options("-ffile-prefix-map=${MPJ_REPO_DIR}/=")

add_library(mpjrt SHARED
  runtime/boot.c runtime/dispatch.c runtime/hle.c runtime/loader.c runtime/log.c
  runtime/memory.c runtime/modules.c runtime/svc.c runtime/threads.c runtime/kernel.c runtime/fiber.c runtime/ipc.c runtime/services.c runtime/srv_audio.c runtime/srv_ro.c runtime/hle_pl.c
  runtime/hle_fs.c runtime/hle_account.c runtime/hle_time.c runtime/hle_oe.c runtime/hle_misc.c runtime/hle_net.c runtime/hle_codec.c
  runtime/eh/nncxxrt.c runtime/eh/nnunwind.c runtime/hle_movie.c runtime/hle_swkbd.c runtime/hle_ldn.c runtime/hle_nettrace.c runtime/hle_watch.c runtime/databrk.c runtime/core.c runtime/modreport.c runtime/hitchprof.c runtime/hle_libc.c)
set_target_properties(mpjrt PROPERTIES PREFIX "" OUTPUT_NAME mpjrt)
target_include_directories(mpjrt PRIVATE include runtime runtime/eh)
target_compile_options(mpjrt PRIVATE -O2 -Wall -Wno-unused-parameter -fno-strict-aliasing -mcx16)
target_link_libraries(mpjrt PRIVATE bcrypt mfplat mfreadwrite mfuuid shlwapi ole32 ws2_32 iphlpapi)

add_executable(mpj launcher/main.c)
target_link_libraries(mpj PRIVATE mpjrt)

# Unit test of the nn::fs handlers on temporary folders (no game files): mpj_fs_test.exe, exit code 0 = pass.
add_executable(mpj_fs_test tests/fs_test.c)
target_include_directories(mpj_fs_test PRIVATE include runtime)
target_link_libraries(mpj_fs_test PRIVATE mpjrt)

# Graphics layer (graphics/): mpjgfx.dll, wt_glslang.dll
add_subdirectory(../graphics graphics)

# Unit test of the kernel layer (threads, mutex, condvar, arbiter, events, MapMemory): mpj_kernel_test.exe, exit 0 = pass.
add_executable(mpj_kernel_test tests/kernel_test.c)
target_include_directories(mpj_kernel_test PRIVATE include runtime)
target_link_libraries(mpj_kernel_test PRIVATE mpjrt)

# Unit test of the IPC service layer and the silent audio renderer: mpj_ipc_test.exe, exit 0 = pass.
add_executable(mpj_ipc_test tests/ipc_test.c)
target_include_directories(mpj_ipc_test PRIVATE include runtime)
target_link_libraries(mpj_ipc_test PRIVATE mpjrt)

# Test of ldr:ro with the dump's NRR and one NRO: mpj_ro_test.exe <dump> <work>, exit 0 = pass.
add_executable(mpj_ro_test tests/ro_test.c)
target_include_directories(mpj_ro_test PRIVATE include runtime)
target_link_libraries(mpj_ro_test PRIVATE mpjrt)

# Input layer (input/): mpjinput.dll
add_subdirectory(../input input)

# Audio layer (audio/): mpjaudio.dll
add_subdirectory(../audio audio)

# Test of the C++ exception runtime (eh/) on a synthetic image: mpj_eh_test.exe, exit 0 = pass.
add_executable(mpj_eh_test tests/eh_test.c)
target_include_directories(mpj_eh_test PRIVATE include runtime runtime/eh)
target_link_libraries(mpj_eh_test PRIVATE mpjrt)

# Test of movie:: on Media Foundation on a clip it encodes itself: mpj_movie_test.exe, exit 0 = pass.
add_executable(mpj_movie_test tests/movie_test.c)
target_include_directories(mpj_movie_test PRIVATE include runtime)
target_link_libraries(mpj_movie_test PRIVATE mpjrt mfplat mfreadwrite mfuuid ole32)

# Test of the real UDP sockets (nn::socket on Winsock, MPJ_NIFM_FAKE) on 127.0.0.1: mpj_net_test.exe, exit 0 = pass.
add_executable(mpj_net_test tests/net_test.c)
target_include_directories(mpj_net_test PRIVATE include runtime)
target_link_libraries(mpj_net_test PRIVATE mpjrt)

# Test of the ldn link (two processes over UDP on this PC): mpj_ldn_test.exe, exit 0 = pass.
add_executable(mpj_ldn_test tests/ldn_test.c)
target_include_directories(mpj_ldn_test PRIVATE include runtime)
target_link_libraries(mpj_ldn_test PRIVATE mpjrt)
