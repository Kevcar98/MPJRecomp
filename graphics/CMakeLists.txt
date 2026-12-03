# Graphics layer: mpjgfx.dll (NVN on Vulkan, Witch Time's layer in wt/ over compat/) and wt_glslang.dll (GLSL -> SPIR-V
# through the Vulkan SDK's glslang.dll). Built from system/CMakeLists.txt (add_subdirectory), linked against mpjrt.
# Both DLLs, SDL3.dll and glslang's DLLs are copied to MPJ_BIN_DIR (next to mpj.exe).
set(VULKAN_SDK "$ENV{VULKAN_SDK}" CACHE PATH "LunarG Vulkan SDK (its installer sets VULKAN_SDK)")
# this PC's work and tools folders: -DMPJ_WORK / -DMPJ_TOOLS, MPJ_WORK / MPJ_TOOLS, or mpj_paths.ini (cmake/mpj_paths.cmake)
include("${CMAKE_CURRENT_LIST_DIR}/../cmake/mpj_paths.cmake")
mpj_path(MPJ_WORK work)
mpj_path(MPJ_TOOLS tools)
if(NOT MPJ_WORK)
  message(FATAL_ERROR "no work folder: give -DMPJ_WORK=..., set MPJ_WORK, or set work in mpj_paths.ini")
endif()
set(SDL3_DIR_MINGW "${MPJ_TOOLS}/SDL3/x86_64-w64-mingw32" CACHE PATH "SDL3 mingw devel package")
set(MPJ_BIN_DIR "${MPJ_WORK}/gen/bin" CACHE PATH "folder of mpj.exe")
get_filename_component(LLVM_BIN "${CMAKE_C_COMPILER}" DIRECTORY)

# import libraries for the SDK's glslang DLLs, made from their export tables (the SDK's .lib files are static MSVC C++)
set(GLSLANG_IMPLIBS)
foreach(dll glslang glslang-default-resource-limits)
  set(def "${CMAKE_CURRENT_BINARY_DIR}/${dll}.def")
  set(lib "${CMAKE_CURRENT_BINARY_DIR}/lib${dll}.dll.a")
  if(NOT EXISTS "${lib}")
    execute_process(COMMAND "${LLVM_BIN}/llvm-readobj.exe" --coff-exports "${VULKAN_SDK}/Bin/${dll}.dll"
                    OUTPUT_VARIABLE exports COMMAND_ERROR_IS_FATAL ANY)
    string(REGEX MATCHALL "Name: [A-Za-z_0-9]+" names "${exports}")
    set(text "LIBRARY ${dll}.dll\nEXPORTS\n")
    foreach(n ${names})
      string(REPLACE "Name: " "" n "${n}")
      string(APPEND text "  ${n}\n")
    endforeach()
    file(WRITE "${def}" "${text}")
    execute_process(COMMAND "${LLVM_BIN}/llvm-dlltool.exe" -m i386:x86-64 -d "${def}" -l "${lib}" COMMAND_ERROR_IS_FATAL ANY)
  endif()
  list(APPEND GLSLANG_IMPLIBS "${lib}")
endforeach()

add_library(wt_glslang SHARED wt/vk_glslang_shim.c)
set_target_properties(wt_glslang PROPERTIES PREFIX "" OUTPUT_NAME wt_glslang)
target_compile_options(wt_glslang PRIVATE -O2)
# [mpj] glslang built from source with llvm-mingw (static, GLSL only, no optimizer: the shim does not use it on Windows)
# goes inside wt_glslang.dll with libc++: no glslang.dll, no Visual C++ runtime on the player's PC. Without it, the
# Vulkan SDK's glslang.dll (needs the Visual C++ runtime).
set(GLSLANG_STATIC_DIR "${MPJ_TOOLS}/glslang-16.2.0" CACHE PATH "glslang 16.2.0 built static with llvm-mingw (lib/, include/)")
if(EXISTS "${GLSLANG_STATIC_DIR}/lib/libglslang.a")
  set(GLSLANG_DLLS)
  target_include_directories(wt_glslang PRIVATE "${GLSLANG_STATIC_DIR}/include")
  set(gl "${GLSLANG_STATIC_DIR}/lib")
  target_link_libraries(wt_glslang PRIVATE -Wl,--start-group "${gl}/libglslang-default-resource-limits.a" "${gl}/libglslang.a"
                        "${gl}/libMachineIndependent.a" "${gl}/libGenericCodeGen.a" "${gl}/libOSDependent.a" "${gl}/libSPIRV.a"
                        -Wl,--end-group -static -lc++)
else()
  set(GLSLANG_DLLS "${VULKAN_SDK}/Bin/glslang.dll" "${VULKAN_SDK}/Bin/glslang-default-resource-limits.dll")
  target_include_directories(wt_glslang PRIVATE "${VULKAN_SDK}/Include")
  target_link_libraries(wt_glslang PRIVATE ${GLSLANG_IMPLIBS})
endif()

add_library(mpjgfx SHARED
  compat/compat.c compat/stubs.c compat/nvn_sdk_mpj.c compat/nvn_devinfo.c
  wt/display.c wt/gfx_options.c wt/mx_translate.c wt/nvn_c4.c wt/nvn_c5.c wt/nvn_gl.c wt/nvn_sdk.c wt/nvn_stub.c
  wt/nvn_vk.c wt/pcmenu.c wt/prompts.c wt/tex_decode.c wt/tex_pack.c)
set_target_properties(mpjgfx PROPERTIES PREFIX "" OUTPUT_NAME mpjgfx)
# compat/ first (hostrt.h / sdklift.h / stand-ins for generated headers), then Witch Time's files. Nothing generated
# from the game is compiled in: nvnDeviceGetInteger's sdk answers are read at start (compat/nvn_devinfo.c)
target_include_directories(mpjgfx PRIVATE compat wt third_party ../system/include ../system/runtime
                           "${VULKAN_SDK}/Include" "${SDL3_DIR_MINGW}/include")
target_compile_options(mpjgfx PRIVATE -O2 -fno-strict-aliasing -mcx16 -Wno-everything)
target_link_libraries(mpjgfx PRIVATE mpjrt "${VULKAN_SDK}/Lib/vulkan-1.lib" "${SDL3_DIR_MINGW}/lib/libSDL3.dll.a"
                      opengl32 gdi32 user32 shell32 ole32 dwmapi winmm -Wl,--error-limit=0)

add_custom_command(TARGET mpjgfx POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E make_directory "${MPJ_BIN_DIR}"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:mpjgfx> $<TARGET_FILE:wt_glslang>
          "${SDL3_DIR_MINGW}/bin/SDL3.dll" ${GLSLANG_DLLS} "${MPJ_BIN_DIR}")
add_dependencies(mpjgfx wt_glslang)

# wt_glslang.dll check (run from MPJ_BIN_DIR): exit 0 = pass
add_executable(mpj_glsl_test tests/glsl_test.c)
add_custom_command(TARGET mpj_glsl_test POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:mpj_glsl_test> "${MPJ_BIN_DIR}")
add_dependencies(mpj_glsl_test mpjgfx)

# Bindless textures in the translator (M7 step 6) on synthetic machine code: mpj_bindless_test.exe (run from MPJ_BIN_DIR), exit 0 = pass
add_executable(mpj_bindless_test tests/bindless_test.c wt/mx_translate.c)
target_include_directories(mpj_bindless_test PRIVATE wt)
add_custom_command(TARGET mpj_bindless_test POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:mpj_bindless_test> "${MPJ_BIN_DIR}")
add_dependencies(mpj_bindless_test wt_glslang)
