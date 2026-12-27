# Provide the KEGS sources (the Apple IIgs core) and stage the files we build
# into core/kegs-generated. Same scheme as StageAppleWin.cmake: restaged when
# the source commit or the patch script changes, or with -DKEGS_RESTAGE=ON.
# KEGS_SRC points at a gsplus checkout to build from instead of the pin.

set(KEGS_GEN "${CMAKE_SOURCE_DIR}/core/kegs-generated")
set(KEGS_PATCH_SCRIPT "${CMAKE_SOURCE_DIR}/tools/iigs/patch-staged-kegs.py")

option(KEGS_RESTAGE "Re-stage the KEGS sources from the source checkout" OFF)

find_package(Python3 COMPONENTS Interpreter REQUIRED)

apple2_provide_dependency(
  NAME KEGS
  PATH third_party/gsplus
  URL "${KEGS_URL}"
  COMMIT "${KEGS_COMMIT}"
  SENTINEL upstream/kegs/src/sim65816.c
  OVERRIDE KEGS_SRC
  RESULT KEGS_DIR)

set(_kegs_head "")
if(GIT_EXECUTABLE)
  execute_process(
    COMMAND ${GIT_EXECUTABLE} -C "${KEGS_DIR}" rev-parse HEAD
    OUTPUT_VARIABLE _kegs_head OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET)
endif()
if(NOT _kegs_head)
  set(_kegs_head "${KEGS_DIR}")
endif()
file(SHA256 "${KEGS_PATCH_SCRIPT}" _kegs_patch_hash)
set(_kegs_want "${_kegs_head} ${_kegs_patch_hash}")

set(_kegs_staged "")
if(EXISTS "${KEGS_GEN}/.source-info")
  file(READ "${KEGS_GEN}/.source-info" _kegs_staged)
  string(STRIP "${_kegs_staged}" _kegs_staged)
endif()

if(KEGS_RESTAGE OR NOT EXISTS "${KEGS_GEN}/sim65816.c"
   OR NOT _kegs_staged STREQUAL _kegs_want)
  message(STATUS "Staging KEGS sources from ${KEGS_DIR}")
  file(REMOVE_RECURSE "${KEGS_GEN}")
  file(MAKE_DIRECTORY "${KEGS_GEN}")
  file(GLOB _kegs_srcs
       "${KEGS_DIR}/upstream/kegs/src/*.c" "${KEGS_DIR}/upstream/kegs/src/*.h")
  file(COPY ${_kegs_srcs} DESTINATION "${KEGS_GEN}")

  execute_process(
    COMMAND "${Python3_EXECUTABLE}" "${KEGS_PATCH_SCRIPT}" "${KEGS_GEN}"
    RESULT_VARIABLE _rc
    OUTPUT_VARIABLE _out
    ERROR_VARIABLE _err)
  if(NOT _rc EQUAL 0)
    file(REMOVE_RECURSE "${KEGS_GEN}")
    message(FATAL_ERROR
      "KEGS staging patches failed. The pinned commit (${KEGS_COMMIT}) and "
      "the anchors in\n  ${KEGS_PATCH_SCRIPT}\nhave to agree.\n${_out}${_err}")
  endif()
  file(WRITE "${KEGS_GEN}/.source-info" "${_kegs_want}\n")
endif()

message(STATUS "KEGS staged at ${_kegs_head}")
