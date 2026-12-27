# Windows frontend: native Win32 (GDI + DwmFlush vsync) over the shared
# session core. Built only on Windows hosts; verified by the Windows CI job
# (MSYS2/MinGW-w64) and, before that, by cross-compiling with
# cmake/toolchains/mingw-w64.cmake and running under wine.
# WIN32_EXECUTABLE => WinMain, no console window.

if(NOT WIN32)
  return()
endif()

enable_language(RC)

# The manifest carries the app version in its assembly identity, so it is
# generated from PROJECT_VERSION rather than repeating it. resource.rc picks
# the generated copy up through the RC compiler's include path (below).
configure_file(app.manifest.in "${CMAKE_CURRENT_BINARY_DIR}/app.manifest" @ONLY)

add_executable(fujinet-go-apple2-windows WIN32
  main.c
  keys.c
  prefs.c
  controllers/controllers_window.c
  display.c
  debugger/dbg_window.c
  debugger/dbg_video.c
  help/help_window.c
  resource.rc
)
target_link_libraries(fujinet-go-apple2-windows PRIVATE
  apple2session
  # d3d11: the picture (display.c; d3dcompiler_47 and avrt are loaded, not
  # linked). dwmapi: DwmFlush, the GDI fallback's frame clock.
  d3d11 gdi32 user32 comdlg32 dwmapi shell32 comctl32
)
# The debugger window talks to the shared engine (core/include/apple2debug.h).
# CMAKE_CURRENT_BINARY_DIR is on the list for the RC compiler's sake: that is
# where the generated app.manifest lands.
# core/src: the Controllers window's Map mode talks to the binding table
# (bindings.h, private to the session library).
target_include_directories(fujinet-go-apple2-windows PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${CMAKE_CURRENT_BINARY_DIR}"
  "${CMAKE_SOURCE_DIR}/core/src")
target_compile_options(fujinet-go-apple2-windows PRIVATE -Wall -Wextra)

# Bundle the MinGW runtime statically so the .exe has no loose DLL deps --
# the same promise the Windows CI job checks with objdump on the import table.
target_link_options(fujinet-go-apple2-windows PRIVATE
  -static -static-libgcc -static-libstdc++)

install(TARGETS fujinet-go-apple2-windows RUNTIME DESTINATION bin)

# The monitor's shader against its reference in C; skips without Direct3D 11.
add_executable(crt_hlsl_test crt_hlsl_test.c)
target_link_libraries(crt_hlsl_test PRIVATE apple2session d3d11 gdi32 user32 dwmapi)
target_compile_options(crt_hlsl_test PRIVATE -Wall -Wextra)
target_link_options(crt_hlsl_test PRIVATE -static -static-libgcc -static-libstdc++)
add_test(NAME crt_hlsl COMMAND crt_hlsl_test)
set_tests_properties(crt_hlsl PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
