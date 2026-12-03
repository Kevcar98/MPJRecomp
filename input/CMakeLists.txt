# Input layer: mpjinput.dll (nn::hid / nn::irsensor at the API level, NOTES > M8 design). Built from system/CMakeLists.txt
# (add_subdirectory), linked against mpjrt and SDL3; copied next to mpj.exe (MPJ_BIN_DIR, set by graphics/).
add_library(mpjinput SHARED hid.c motion.c wt/nnpad_sdl.c mpjinput.def)
set_target_properties(mpjinput PROPERTIES PREFIX "" OUTPUT_NAME mpjinput)
target_include_directories(mpjinput PRIVATE wt ../system/include ../system/runtime "${SDL3_DIR_MINGW}/include")
target_compile_options(mpjinput PRIVATE -O2 -fno-strict-aliasing -mcx16 -Wno-everything)
target_link_libraries(mpjinput PRIVATE mpjrt "${SDL3_DIR_MINGW}/lib/libSDL3.dll.a" user32 winmm)
add_custom_command(TARGET mpjinput POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:mpjinput> "${MPJ_BIN_DIR}")

# hid handlers with a test pad (no hardware): mpj_hid_test.exe, exit 0 = pass
add_executable(mpj_hid_test tests/hid_test.c)
target_include_directories(mpj_hid_test PRIVATE wt ../system/include ../system/runtime)
target_link_libraries(mpj_hid_test PRIVATE mpjrt mpjinput)
