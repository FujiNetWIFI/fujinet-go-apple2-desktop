# libapple2session: the toolkit-agnostic session core. Compiles the staged
# AppleWin tree (like the Android app's cpp-generated tree) plus the desktop
# session/audio/gamepad/FujiNet/debugger layers.

include(GNUInstallDirs)

set(AW "${CMAKE_SOURCE_DIR}/core/applewin-generated")

if(NOT EXISTS "${AW}/source/frontends/libretro/libretro.cpp")
  message(FATAL_ERROR
    "Staged AppleWin tree is missing. cmake/StageAppleWin.cmake should have "
    "produced it; re-run with -DAPPLEWIN_RESTAGE=ON.")
endif()

find_package(SDL3 CONFIG REQUIRED)
set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)

# ---- globals AppleWin's top-level CMakeLists would normally establish -------
# It assumes it is the top-level project; we add it as a subdirectory, so the
# settings it expects to be ambient have to be established here.

# Read by the staged source/CMakeLists.txt (see
# tools/applewin/patch-staged-tree.py) to skip libslirp/libpcap detection.
# FujiNet does not use the emulated Uthernet card, and linking the host's
# libslirp would break the flatpak build and the macOS/Windows
# self-containment checks. `appleii` falls back to its dummy network backend.
set(FUJINET_GO_DESKTOP ON)

set(CMAKE_POSITION_INDEPENDENT_CODE ON)
# AppleWin is a former Windows project: it uses _DEBUG, not NDEBUG.
add_compile_definitions("$<$<CONFIG:DEBUG>:_DEBUG>")
# Disable the VICE Z80's x86-32 regparm calling-convention optimisation: on
# the 32-bit x86 ABI it turns REGPARM1/2 into __attribute__((regparm(n))), and
# AppleWin declares some Uthernet handlers without the macro and defines them
# with it -- a hard error on x86. The opt is pure micro-tuning, so disabling
# it is correctness-neutral (and a no-op on other ABIs).
add_compile_definitions(NO_REGPARM)
add_compile_options(-Wno-switch -Wno-multichar -Wno-psabi)
# AppleWin sources include their own headers relative to source/.
include_directories("${AW}/source")

# zlib: resolved here, in the scope that is the *parent* of every AppleWin
# subdirectory, because sibling subdirectories do not see each other's
# find_package results.
if(WIN32)
  # Windows has no system zlib, so whatever is linked has to ship alongside
  # the exe -- and MSYS2's zlib package provides both a static library and an
  # import library for zlib1.dll, of which FindZLIB prefers the latter. That
  # put zlib1.dll in the exe's import table, which is a DLL the target machine
  # does not have and a launch failure with no error anyone can see. (Found by
  # the import-table check in the windows CI job, which is what it is for.)
  #
  # Needs CMake >= 3.24; on older ones it is ignored and the DLL comes back.
  set(ZLIB_USE_STATIC_LIBS ON)
endif()
find_package(ZLIB REQUIRED)

# ...and put its headers on the include path for the same reason Boost's go on
# below: AppleWin's minizip includes "zlib.h" but its CMakeLists never adds
# ZLIB_INCLUDE_DIRS, which goes unnoticed wherever zlib lives in a default
# include path (Linux /usr/include, MSYS2 /ucrt64/include) and fails the
# moment it does not -- a cross build, or a zlib in a private prefix.
# SYSTEM, so CMake drops it where it would have been redundant anyway.
include_directories(SYSTEM ${ZLIB_INCLUDE_DIRS})

# Boost is header-only for AppleWin's use (property_tree / algorithm-string /
# multi_array in common2). Setting Boost_INCLUDE_DIRS here makes the staged
# CMakeLists skip their own find_package(Boost).
# Located with find_path rather than find_package(Boost): only the headers are
# needed, and CMake 4 removed the FindBoost module (CMP0167) in favour of
# Boost's own config package, which a headers-only install does not ship.
if(DEFINED APPLE2_BOOST_INCLUDE_DIR)
  set(Boost_INCLUDE_DIRS "${APPLE2_BOOST_INCLUDE_DIR}")
else()
  find_path(APPLE2_BOOST_INCLUDE NAMES boost/version.hpp)
  if(NOT APPLE2_BOOST_INCLUDE)
    message(FATAL_ERROR
      "Boost headers (boost/version.hpp) not found. Install the Boost "
      "development headers (they are header-only here -- no compiled Boost "
      "libraries are used) or pass -DAPPLE2_BOOST_INCLUDE_DIR=/path/to/include.")
  endif()
  set(Boost_INCLUDE_DIRS "${APPLE2_BOOST_INCLUDE}")
endif()
message(STATUS "AppleWin: using Boost headers from ${Boost_INCLUDE_DIRS}")

# Put Boost on the include path for EVERY AppleWin subdirectory, not just the
# two that ask for it: frontends/libretro/retroregistry.cpp includes
# common2/ptreeregistry.h, which includes boost/property_tree, but the
# libretro target never adds Boost_INCLUDE_DIRS. That goes unnoticed wherever
# Boost lives in a default include path (Linux /usr/include, MSYS2
# /ucrt64/include) and fails on macOS, where Homebrew puts it under
# /opt/homebrew.
#
# SYSTEM matters: CMake drops a directory it considers an implicit system
# include, so this is a no-op on the platforms where it would have been
# redundant, and only takes effect where it is actually needed.
include_directories(SYSTEM ${Boost_INCLUDE_DIRS})

# How the staged resource/CMakeResources.cmake embeds ROMs and images. It
# shells out to `xxd -i` upstream; the staging step rewrites that to use this,
# because xxd is missing from the flatpak SDKs and from a default MSYS2
# install, and the shell redirection it used needs a shell.
set(APPLE2_XXD_I_COMMAND
    "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/applewin/xxd-i.py")

# ---- AppleWin component libraries, in dependency order ---------------------
add_subdirectory("${AW}/libyaml"                     applewin-libyaml)
add_subdirectory("${AW}/minizip"                     applewin-minizip)
# source/linux/libwindows is the Win32-on-POSIX shim: it exists to provide
# the Win32 APIs AppleWin was written against on platforms that lack them.
# On Windows the real ones are there, and AppleWin's own CMakeLists guards
# every use of this target with `if (NOT WIN32)` -- building it there fails
# outright (its fileapi.cpp calls realpath()).
if(NOT WIN32)
  add_subdirectory("${AW}/source/linux/libwindows"   applewin-libwindows)
endif()
add_subdirectory("${AW}/source"                      applewin-source)

# ---- the Apple II system ROMs ----------------------------------------------
# AppleWin's resource/ target compiles the ROM images into the binary with
# xxd -i. common2 links `apple2roms` unconditionally, so the target has to
# exist either way -- what changes is whether it carries Apple's bytes.
# See COMPLIANCE.md.
if(WITH_APPLE_ROMS)
  add_subdirectory("${AW}/resource"                  applewin-resource)
else()
  # Same map, filled from ROM files in the user's ROM directory at first use.
  # spoverslip.bin (the FujiNet SmartPort card firmware, not Apple's) and the
  # debugger font stay embedded, so FujiNet still works without any ROMs.
  set(ROM_LOADER_CPP "${CMAKE_CURRENT_BINARY_DIR}/apple2roms_loader.cpp")
  set(ROM_LOADER_H   "${CMAKE_CURRENT_BINARY_DIR}/apple2roms_data.h")
  set(ROM_EMBED_LIST "${CMAKE_CURRENT_BINARY_DIR}/apple2roms_embedded.txt")
  add_custom_command(
    OUTPUT "${ROM_LOADER_CPP}" "${ROM_LOADER_H}" "${ROM_EMBED_LIST}"
    COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_SOURCE_DIR}/tools/applewin/generate-rom-loader.py"
            "${AW}/resource/CMakeLists.txt"
            "${ROM_LOADER_CPP}" "${ROM_LOADER_H}" "${ROM_EMBED_LIST}"
    DEPENDS "${CMAKE_SOURCE_DIR}/tools/applewin/generate-rom-loader.py"
            "${AW}/resource/CMakeLists.txt"
    COMMENT "Generating the external ROM loader (WITH_APPLE_ROMS=OFF)"
    VERBATIM)

  # Embed the ones we keep exactly as add_resources() would, so the symbol
  # names the generated loader declares line up.
  # Run the generator at configure time too, so the embed list is known now.
  execute_process(
    COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_SOURCE_DIR}/tools/applewin/generate-rom-loader.py"
            "${AW}/resource/CMakeLists.txt"
            "${ROM_LOADER_CPP}" "${ROM_LOADER_H}" "${ROM_EMBED_LIST}"
    RESULT_VARIABLE _rc)
  if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "generate-rom-loader.py failed")
  endif()
  file(STRINGS "${ROM_EMBED_LIST}" ROM_EMBED_FILES)

  set(ROM_EMBED_SRC "")
  foreach(_res IN LISTS ROM_EMBED_FILES)
    set(_out "${CMAKE_CURRENT_BINARY_DIR}/${_res}.cpp")
    add_custom_command(
      OUTPUT "${_out}"
      COMMAND ${APPLE2_XXD_I_COMMAND} "${_res}" "${_out}"
      WORKING_DIRECTORY "${AW}/resource"
      DEPENDS "${AW}/resource/${_res}"
      COMMENT "Embedding resource: ${_res}"
      VERBATIM)
    list(APPEND ROM_EMBED_SRC "${_out}")
  endforeach()

  add_library(apple2roms STATIC "${ROM_LOADER_CPP}" "${ROM_LOADER_H}" ${ROM_EMBED_SRC})
  target_include_directories(apple2roms PUBLIC "${CMAKE_CURRENT_BINARY_DIR}")
  message(STATUS
    "WITH_APPLE_ROMS=OFF: the Apple II ROMs are NOT embedded; the app reads "
    "them from the user's ROM directory at run time")
endif()

add_subdirectory("${AW}/source/frontends/common2"    applewin-common2)
add_subdirectory("${AW}/source/frontends/libretro"   applewin-libretro)

# ---- the Apple IIgs ---------------------------------------------------------
add_subdirectory(iigs)

# ---- the session library ---------------------------------------------------
# The Help, embedded: data/help/help.md as topics of styled spans
# (core/include/apple2help.h), which every frontend lays out with its own
# toolkit. help_data.h declares the table; the build generates it.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(APPLE2_HELP_C "${CMAKE_BINARY_DIR}/generated/help_content.c")
add_custom_command(
  OUTPUT "${APPLE2_HELP_C}"
  COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_SOURCE_DIR}/tools/help/make-help.py"
          --src "${CMAKE_SOURCE_DIR}/data/help/help.md"
          --out-c "${APPLE2_HELP_C}"
  DEPENDS "${CMAKE_SOURCE_DIR}/tools/help/make-help.py"
          "${CMAKE_SOURCE_DIR}/data/help/help.md"
  COMMENT "Help"
  VERBATIM)

add_library(apple2session STATIC
  applewin/apple2_host.cpp
  src/session.c
  src/crt.c
  src/machine.c
  src/iigs_keys.c
  src/settings.c
  src/paths.c
  src/input_map.c
  src/input.c
  src/bindings.c
  src/hid_keys.c
  src/pad_assign.c
  src/controls.c
  src/apple2_keyboard.c
  src/audio_sdl.c
  src/gamepad_sdl.c
  src/fujinet_runtime.c
  src/help.c
  "${APPLE2_HELP_C}"
  debugger/m6502dasm.c
  debugger/w65816dasm.c
  debugger/dbgmach.c
  debugger/debugger.c
  debugger/expr.c
  debugger/prompt.c
  debugger/symbols.c
  debugger/symbols_builtin.c
  debugger/symbols_iigs.c
  debugger/memtools.c
  debugger/sptrace.c
  debugger/a2video.c
  debugger/vidtab.c
)

target_include_directories(apple2session
  PUBLIC include applewin
  PRIVATE src debugger
          "${AW}/source"
          "${AW}/source/frontends/libretro/libretro-common/include"
)
# -Wno-format-truncation: the path layer composes APPLE2_PATH_MAX-sized
# buffers from other max-sized buffers; snprintf truncation is the intended
# clamp there, not a bug.
target_compile_options(apple2session PRIVATE -Wall -Wextra -Wno-format-truncation)
# apple2_host.cpp is the one TU that includes AppleWin's headers, and those
# headers are not -Wall -Wextra clean (member-init order, unused parameters in
# the Card base class). They are upstream's to fix; silencing them only here
# keeps our own warnings visible instead of drowned.
set_source_files_properties(applewin/apple2_host.cpp PROPERTIES
  COMPILE_OPTIONS "-Wno-reorder;-Wno-unused-parameter")
target_compile_definitions(apple2session PRIVATE
  _GNU_SOURCE
  APPLE2_DEV_FUJINET_OUT="${CMAKE_SOURCE_DIR}/tools/fujinet/work/out"
  # AppleWin's debug symbol tables, staged into the tree by StageAppleWin.
  APPLE2_SOURCE_SYMBOLS_DIR="${AW}/bin"
  APPLE2_INSTALL_DATADIR="${CMAKE_INSTALL_FULL_DATADIR}/fujinet-go-apple2"
  APPLE2_INSTALL_LIBDIR="${CMAKE_INSTALL_FULL_LIBDIR}/fujinet-go-apple2"
  # Lets session.c tell a real core failure apart from "no ROMs imported
  # yet" on a WITH_APPLE_ROMS=OFF build, so it can report the latter with a
  # useful message instead of the generic one.
  $<$<BOOL:${WITH_APPLE_ROMS}>:APPLE2_ROMS_EMBEDDED>
)

# Referencing retro_* directly pulls in the libretro objects and transitively
# appleii / common2 / libwindows / yaml / minizip / apple2roms / zlib.
target_link_libraries(apple2session PUBLIC
  iigscore
  applewin_libretro
  ZLIB::ZLIB
  SDL3::SDL3
  Threads::Threads
)
if(WIN32)
  target_link_libraries(apple2session PUBLIC ws2_32 winmm)
else()
  target_link_libraries(apple2session PUBLIC dl m)
endif()

# The debugger reads AppleWin's symbol tables at run time; ship them.
install(FILES "${AW}/bin/APPLE2E.SYM" "${AW}/bin/A2_BASIC.SYM"
              "${AW}/bin/A2_DOS33.SYM2"
        DESTINATION ${CMAKE_INSTALL_DATADIR}/fujinet-go-apple2/symbols)

# ---- tests -----------------------------------------------------------------
add_executable(input_test tests/input_test.c)
target_link_libraries(input_test apple2session)

# The built-in Help covers every setting, key and context.
add_executable(help_test tests/help_test.c)
target_link_libraries(help_test PRIVATE apple2session)

add_executable(hostport_test tests/hostport_test.c)
target_link_libraries(hostport_test apple2session)

add_executable(import_test tests/import_test.c)
target_link_libraries(import_test apple2session)
target_include_directories(import_test PRIVATE src)

add_executable(boot_smoke tests/boot_smoke.c)
target_link_libraries(boot_smoke apple2session)

add_executable(debug_seam_test tests/debug_seam_test.c)
target_link_libraries(debug_seam_test apple2session)

add_executable(debug_engine_test tests/debug_engine_test.c)
target_link_libraries(debug_engine_test apple2session)

add_executable(bank_test tests/bank_test.c)
target_link_libraries(bank_test apple2session)
target_include_directories(bank_test PRIVATE debugger)

add_executable(memtools_test tests/memtools_test.c)
target_link_libraries(memtools_test apple2session)
target_include_directories(memtools_test PRIVATE debugger)

# The audio ring holds its fill against a mismatched device clock, with no
# trims and no glitches (applewin/audioring_s16.h).
add_executable(audioring_test tests/audioring_test.c)
target_include_directories(audioring_test PRIVATE applewin)
target_compile_definitions(audioring_test PRIVATE AUDIORING_HEADER="audioring_s16.h")
add_test(NAME audioring COMMAND audioring_test)

# The Apple IIgs's monitor (include/apple2crt.h)
add_executable(crt_test tests/crt_test.c)
target_link_libraries(crt_test apple2session)
add_test(NAME crt COMMAND crt_test)

add_executable(video_test tests/video_test.c)
target_link_libraries(video_test apple2session)

add_executable(vidtab_test tests/vidtab_test.c)
target_link_libraries(vidtab_test apple2session)

add_executable(dasm_test tests/dasm_test.c)
target_link_libraries(dasm_test apple2session)
target_include_directories(dasm_test PRIVATE debugger)

add_executable(sptrace_test tests/sptrace_test.c)
target_link_libraries(sptrace_test apple2session)
target_include_directories(sptrace_test PRIVATE debugger)

# The controllers: the merged input layer, the binding table, the remembered
# pad assignments and the pad layer. SDL virtual joysticks stand in for pads
# (gamepad_layer_test SKIPs where there are none, or real pads are attached).
add_executable(input_merge_test tests/input_merge_test.c)
target_link_libraries(input_merge_test apple2session)
target_include_directories(input_merge_test PRIVATE src)

add_executable(bindings_test tests/bindings_test.c)
target_link_libraries(bindings_test apple2session)
target_include_directories(bindings_test PRIVATE src)

add_executable(pad_assign_test tests/pad_assign_test.c)
target_link_libraries(pad_assign_test apple2session)
target_include_directories(pad_assign_test PRIVATE src)

add_executable(gamepad_test tests/gamepad_test.c)
target_link_libraries(gamepad_test apple2session)
target_include_directories(gamepad_test PRIVATE src)

add_executable(controls_test tests/controls_test.c)
target_link_libraries(controls_test apple2session)

add_executable(keyboard_test tests/keyboard_test.c)
target_link_libraries(keyboard_test apple2session)
target_include_directories(keyboard_test PRIVATE src)

add_executable(controllers_run_test tests/controllers_run_test.c)
target_link_libraries(controllers_run_test apple2session)

add_executable(gamepad_layer_test tests/gamepad_layer_test.c)
target_link_libraries(gamepad_layer_test apple2session)
target_include_directories(gamepad_layer_test PRIVATE src)

# The IIgs core, one aspect a run so ctest -j spreads them.
add_executable(iigs_core_test tests/iigs_core_test.c)
target_link_libraries(iigs_core_test apple2session)
foreach(_part IN ITEMS boot memory speed restart input bram disks)
  add_test(NAME iigs_${_part} COMMAND iigs_core_test ${_part})
  set_tests_properties(iigs_${_part} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
endforeach()
add_executable(iigs_session_test tests/iigs_session_test.c)
target_link_libraries(iigs_session_test apple2session)
target_include_directories(iigs_session_test PRIVATE src)
add_test(NAME iigs_session COMMAND iigs_session_test)
set_tests_properties(iigs_session PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
add_executable(combo_test tests/combo_test.c)
target_link_libraries(combo_test apple2session)
foreach(_part lists iie enhanced iigs)
  add_test(NAME combo_${_part} COMMAND combo_test ${_part})
  set_tests_properties(combo_${_part} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
endforeach()
add_executable(iigs_debug_test tests/iigs_debug_test.c)
target_link_libraries(iigs_debug_test apple2session)
target_include_directories(iigs_debug_test PRIVATE debugger)
add_test(NAME iigs_debug COMMAND iigs_debug_test)
set_tests_properties(iigs_debug PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
add_executable(iigs_smartport_test tests/iigs_smartport_test.c)
target_link_libraries(iigs_smartport_test apple2session)
if(WIN32)
  target_link_libraries(iigs_smartport_test ws2_32)
endif()
add_test(NAME iigs_smartport COMMAND iigs_smartport_test)
set_tests_properties(iigs_smartport PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
add_executable(iigs_keys_test tests/iigs_keys_test.c)
target_link_libraries(iigs_keys_test apple2session)
target_include_directories(iigs_keys_test PRIVATE src)
add_test(NAME iigs_keys COMMAND iigs_keys_test)

add_test(NAME input COMMAND input_test)
add_test(NAME input_merge COMMAND input_merge_test)
add_test(NAME bindings COMMAND bindings_test)
add_test(NAME pad_assign COMMAND pad_assign_test)
add_test(NAME gamepad COMMAND gamepad_test)
add_test(NAME controls COMMAND controls_test)
add_test(NAME keyboard COMMAND keyboard_test)
add_test(NAME controllers_run COMMAND controllers_run_test)
add_test(NAME gamepad_layer COMMAND gamepad_layer_test)
set_tests_properties(gamepad_layer PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
add_test(NAME hostport COMMAND hostport_test)
add_test(NAME help COMMAND help_test)
add_test(NAME dasm COMMAND dasm_test)
add_test(NAME sptrace COMMAND sptrace_test)
add_test(NAME import COMMAND import_test)
add_test(NAME boot_smoke COMMAND boot_smoke)
add_test(NAME debug_seam COMMAND debug_seam_test)
# The same seam on the machines that run AppleWin's other CPU loops (NMOS 6502,
# and the //e whose flat memory image is not valid).
add_test(NAME debug_seam_e COMMAND debug_seam_test "Apple //e")
add_test(NAME debug_seam_plus COMMAND debug_seam_test "Apple ][+")
add_test(NAME debug_engine COMMAND debug_engine_test)
add_test(NAME video COMMAND video_test)
add_test(NAME memtools COMMAND memtools_test)
add_test(NAME vidtab COMMAND vidtab_test)
add_test(NAME banks COMMAND bank_test)
add_test(NAME banks_plus COMMAND bank_test "Apple ][+")
set_tests_properties(boot_smoke debug_seam debug_seam_e debug_seam_plus debug_engine video vidtab banks banks_plus controllers_run
                     PROPERTIES SKIP_RETURN_CODE 77)

# Makes the COMPLIANCE.md claim checkable: a ROM-less build must not have any
# Apple (or third-party card) firmware compiled into it. Only meaningful for
# the configuration it describes.
if(NOT WITH_APPLE_ROMS)
  # Registered at the TOP level instead, so it can also be pointed at the
  # frontend executables -- those are the artifacts that actually ship, and
  # they are not known in this scope. See the end of the top-level
  # CMakeLists.txt.
endif()
