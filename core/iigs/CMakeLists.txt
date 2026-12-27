# iigscore: KEGS (staged, see cmake/StageKegs.cmake) plus the host around it.
# KEGS's window, sound card and joystick drivers are left out; iigs_host.c is
# the platform.

set(KG "${CMAKE_SOURCE_DIR}/core/kegs-generated")

set(KEGS_NAMES
  adb applesingle clock config debugger doc dyna_filt dyna_type dyna_validate
  dynapro engine_c iwm mockingboard moremem paddles scc scc_socket_driver
  sim65816 smartport sound undeflate unshk video voc woz)
if(WIN32)
  list(APPEND KEGS_NAMES scc_windriver)
else()
  list(APPEND KEGS_NAMES scc_unixdriver)
endif()
set(KEGS_SOURCES "")
foreach(_n IN LISTS KEGS_NAMES)
  list(APPEND KEGS_SOURCES "${KG}/${_n}.c")
endforeach()

# The system ROMs, by version: roms/iigs-rom01.rom (128K), iigs-rom03.rom (256K).
# A version whose file is not in the tree is import-only. See COMPLIANCE.md.
set(IIGS_ROM_SOURCES "")
set(IIGS_ROM_DEFS "")
if(WITH_APPLE_ROMS)
  foreach(_v IN ITEMS 01 03)
    set(_rom "${CMAKE_CURRENT_SOURCE_DIR}/roms/iigs-rom${_v}.rom")
    if(EXISTS "${_rom}")
      set(_out "${CMAKE_CURRENT_BINARY_DIR}/iigs-rom${_v}.cpp")
      add_custom_command(OUTPUT "${_out}"
        COMMAND ${APPLE2_XXD_I_COMMAND} "${_rom}" "${_out}"
        DEPENDS "${_rom}" COMMENT "Embedding iigs-rom${_v}.rom" VERBATIM)
      list(APPEND IIGS_ROM_SOURCES "${_out}")
      list(APPEND IIGS_ROM_DEFS IIGS_HAVE_ROM${_v})
    endif()
  endforeach()
endif()

add_library(iigscore STATIC ${KEGS_SOURCES} iigs_smartport.c iigs_host.c
  iigs_debug.c
  iigs_slip.cpp iigs_roms.cpp ${IIGS_ROM_SOURCES})
set_source_files_properties(iigs_roms.cpp PROPERTIES
  COMPILE_DEFINITIONS "${IIGS_ROM_DEFS}")
target_include_directories(iigscore
  PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}"
  PRIVATE "${KG}" "${CMAKE_SOURCE_DIR}/core/applewin")
# Upstream's warnings are upstream's to fix; ours stay visible.
set_source_files_properties(${KEGS_SOURCES} iigs_smartport.c PROPERTIES
  COMPILE_OPTIONS "-include;${CMAKE_CURRENT_SOURCE_DIR}/kegs_prefix.h;-fno-strict-aliasing")
set_source_files_properties(${KEGS_SOURCES} PROPERTIES
  COMPILE_OPTIONS "-w;-include;${CMAKE_CURRENT_SOURCE_DIR}/kegs_prefix.h;-fno-strict-aliasing")
set_source_files_properties(iigs_host.c iigs_debug.c PROPERTIES
  COMPILE_OPTIONS "-Wall;-fno-strict-aliasing")
target_compile_definitions(iigscore PRIVATE _GNU_SOURCE)
set_source_files_properties(iigs_slip.cpp PROPERTIES
  COMPILE_DEFINITIONS "DEV_RELAY_SLIP=TRUE;SLIP_PROTOCOL_NET=1")
