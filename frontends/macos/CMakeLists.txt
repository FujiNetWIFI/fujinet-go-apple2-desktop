# macOS frontend: native AppKit (Objective-C) over the shared session core.
# Built only on Apple hosts; verified by the macOS CI job, which is the only
# machine that ever compiles it.

if(NOT APPLE)
  return()
endif()

enable_language(OBJC)

add_executable(fujinet-go-apple2-macos MACOSX_BUNDLE
  main.m
  AppDelegate.m
  Apple2KeyForward.m
  InputSettings.m
  SettingsForm.m
  SettingsWindow.m
  DisplayView.m
  controllers/ControllersWindow.m
  help/HelpWindow.m
  debugger/DebuggerWindow.m
  debugger/VideoTab.m
)
set_target_properties(fujinet-go-apple2-macos PROPERTIES
  OUTPUT_NAME "FujiNet Go Apple II"
  MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/Info.plist.in"
)
target_link_libraries(fujinet-go-apple2-macos PRIVATE
  apple2session
  "-framework Cocoa"
  "-framework CoreVideo"
  "-framework QuartzCore"
  "-framework Metal"        # the picture is a texture on a CAMetalLayer
  "-framework UniformTypeIdentifiers"
  "-framework WebKit"
)
# core/src for bindings.h, the Controllers panel's Map mode (private to the
# session, like the GNOME, KDE and Windows frontends).
target_include_directories(fujinet-go-apple2-macos PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${CMAKE_SOURCE_DIR}/core/src")
target_compile_options(fujinet-go-apple2-macos PRIVATE -Wall -Wextra -fobjc-arc)

# App icon (rendered from the Android app's launcher art by
# tools/icons/make-icons.py, same source as every other frontend's icon --
# see the install rules at the bottom of the top-level CMakeLists.txt for the
# GNOME/KDE side). CFBundleIconFile in Info.plist.in names it "AppIcon".
add_custom_command(TARGET fujinet-go-apple2-macos POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy
          "${CMAKE_SOURCE_DIR}/data/icons/mac/fujinet-go-apple2.icns"
          "$<TARGET_BUNDLE_CONTENT_DIR:fujinet-go-apple2-macos>/Resources/AppIcon.icns"
  COMMENT "Copying the app icon into the bundle"
)

# Pack the FujiNet runtime into the bundle: the dylib into
# Contents/Frameworks, the pristine runtime tree into
# Contents/Resources/fujinet (main.m hands both paths to the session). The
# runtime is built by this same build (cmake/FujiNetRuntime.cmake), so wait
# for it; a tree left by an earlier manual run of the script is used as-is.
if(TARGET fujinet-runtime)
  add_dependencies(fujinet-go-apple2-macos fujinet-runtime)
endif()
if(TARGET fujinet-runtime OR EXISTS "${FUJINET_OUT}/libfujinet.dylib")
  add_custom_command(TARGET fujinet-go-apple2-macos POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory
            "$<TARGET_BUNDLE_CONTENT_DIR:fujinet-go-apple2-macos>/Frameworks"
    COMMAND ${CMAKE_COMMAND} -E copy "${FUJINET_OUT}/libfujinet.dylib"
            "$<TARGET_BUNDLE_CONTENT_DIR:fujinet-go-apple2-macos>/Frameworks/"
    COMMAND ${CMAKE_COMMAND} -E copy "${FUJINET_OUT}/fnconfig.ini"
            "$<TARGET_BUNDLE_CONTENT_DIR:fujinet-go-apple2-macos>/Resources/fujinet/fnconfig.ini"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${FUJINET_OUT}/data"
            "$<TARGET_BUNDLE_CONTENT_DIR:fujinet-go-apple2-macos>/Resources/fujinet/data"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${FUJINET_OUT}/SD"
            "$<TARGET_BUNDLE_CONTENT_DIR:fujinet-go-apple2-macos>/Resources/fujinet/SD"
    COMMENT "Bundling the FujiNet runtime into the app"
  )
else()
  message(STATUS
    "macOS frontend: FujiNet runtime disabled; the app will run without FujiNet")
endif()

# The Settings window's panes: nothing cut off or overlapping. It leaves a
# picture of each in settings-pictures, which CI uploads.
add_executable(settings_test
  settings_test.m
  SettingsWindow.m
  SettingsForm.m
  InputSettings.m
  help/HelpWindow.m
)
target_link_libraries(settings_test PRIVATE apple2session "-framework Cocoa")
target_include_directories(settings_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${CMAKE_SOURCE_DIR}/core/src")
target_compile_options(settings_test PRIVATE -Wall -Wextra -fobjc-arc)
add_test(NAME settings COMMAND settings_test "${CMAKE_BINARY_DIR}/settings-pictures")
set_tests_properties(settings PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
