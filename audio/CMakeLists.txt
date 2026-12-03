# Audio layer: mpjaudio.dll (the audio renderer mixed on the host, played through SDL3; NOTES > M9 design). Built from
# system/CMakeLists.txt (add_subdirectory), linked against mpjrt and SDL3; copied next to mpj.exe (MPJ_BIN_DIR, set by graphics/).
add_library(mpjaudio SHARED mpjaudio.c renderer.c)
set_target_properties(mpjaudio PROPERTIES PREFIX "" OUTPUT_NAME mpjaudio)
target_include_directories(mpjaudio PRIVATE . ../system/include ../system/runtime "${SDL3_DIR_MINGW}/include")
target_compile_options(mpjaudio PRIVATE -O2 -fno-strict-aliasing)
target_link_libraries(mpjaudio PRIVATE mpjrt "${SDL3_DIR_MINGW}/lib/libSDL3.dll.a")
add_custom_command(TARGET mpjaudio POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:mpjaudio> "${MPJ_BIN_DIR}")

# renderer test with hand-built input blocks (no sound device): mpj_audio_test.exe, exit 0 = pass
add_executable(mpj_audio_test tests/audio_test.c renderer.c)
target_include_directories(mpj_audio_test PRIVATE .)
target_compile_options(mpj_audio_test PRIVATE -O2 -DMPJA_TEST)
