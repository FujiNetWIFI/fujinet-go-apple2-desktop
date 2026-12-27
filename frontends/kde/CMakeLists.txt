# KDE frontend: plain Qt6 Widgets -- deliberately NOT KDE Frameworks. Breeze
# arrives through the platform theme, and staying framework-free keeps this
# frontend reusable (and the future Windows port clean). Found-or-skipped so
# a machine without Qt can still build the core and the GNOME side.

# Qt 6.7 for QRhiWidget (the GPU display); ShaderTools bakes its shaders.
find_package(Qt6 6.7 COMPONENTS Widgets GuiPrivate ShaderTools QUIET)

if(NOT Qt6_FOUND)
  message(STATUS "KDE frontend: Qt6 Widgets not found -- skipping")
  return()
endif()

set(CMAKE_AUTOMOC ON)

set(KDE_APP_ID online.fujinet.go.apple2.kde)

add_executable(fujinet-go-apple2-kde
  main.cpp
  MainWindow.cpp
  DisplayWidget.cpp
  SoftDisplayWidget.cpp
  FrameFeed.cpp
  KeyForward.cpp
  controllers/ControllersWindow.cpp
  SettingsDialog.cpp
  FujiNetWindows.cpp
  help/HelpWindow.cpp
  debugger/DebuggerWindow.cpp
  debugger/VideoTab.cpp
)

target_link_libraries(fujinet-go-apple2-kde PRIVATE
  apple2session Qt6::Widgets Qt6::GuiPrivate)
# bindings.h is the session's private header, as the sibling Controllers
# windows include it.
target_include_directories(fujinet-go-apple2-kde PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_SOURCE_DIR}/core/src")
# The display's shaders, baked for every backend and embedded as resources.
qt_add_shaders(fujinet-go-apple2-kde "display_shaders"
  PREFIX "/"
  FILES shaders/display.vert shaders/display.frag shaders/crt.frag)
target_compile_options(fujinet-go-apple2-kde PRIVATE -Wall -Wextra)
target_compile_definitions(fujinet-go-apple2-kde PRIVATE
  APPLE2_ICON_FILE="${CMAKE_SOURCE_DIR}/data/icons/hicolor/256x256/apps/fujinet-go-apple2.png")

if(WITH_WEBVIEW)
  # QtWebEngine is enormous and absent on many systems, so it is never a hard
  # dependency: without it the FujiNet config opens in the system browser.
  find_package(Qt6 6.4 COMPONENTS WebEngineWidgets QUIET)
  if(Qt6WebEngineWidgets_FOUND)
    target_link_libraries(fujinet-go-apple2-kde PRIVATE Qt6::WebEngineWidgets)
    target_compile_definitions(fujinet-go-apple2-kde PRIVATE HAVE_WEBENGINE)
  else()
    message(STATUS "KDE frontend: QtWebEngine not found -- FujiNet config opens in the browser")
  endif()
endif()

install(TARGETS fujinet-go-apple2-kde RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES data/${KDE_APP_ID}.desktop
        DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES data/${KDE_APP_ID}.metainfo.xml
        DESTINATION ${CMAKE_INSTALL_DATADIR}/metainfo)

# The monitor's shader against its reference in C. SKIPs without a GPU.
add_executable(crt_shader_test crt_shader_test.cpp)
target_link_libraries(crt_shader_test PRIVATE apple2session Qt6::GuiPrivate)
qt_add_shaders(crt_shader_test "crt_test_shaders" PREFIX "/"
               FILES shaders/display.vert shaders/crt.frag)
target_compile_options(crt_shader_test PRIVATE -Wall -Wextra)
add_test(NAME crt_shader COMMAND crt_shader_test)
set_tests_properties(crt_shader PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60
                     ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# The Debugger window, on the offscreen platform, against a running session
# whose RAM holds a hand-assembled loop. Skips (QSKIP) without the Apple II
# ROMs, like the core's engine tests.
find_package(Qt6 COMPONENTS Test QUIET)

# The Controllers window, offscreen, on an SDL virtual gamepad (no machine): hidden
# at start, fixed size, the mouse holding a button and dragging the stick, the
# paddles' knobs, the keyboard's caps, Map taking a key and a gamepad button, F9,
# and a pad's row with its port picker. SKIPs (77) where SDL has no virtual
# joysticks. SDL3 is the session library's dependency, so the test finds it too.
find_package(SDL3 CONFIG QUIET)
if(Qt6Test_FOUND AND SDL3_FOUND)
  add_executable(controllers_test_kde controllers_test.cpp
                 controllers/ControllersWindow.cpp KeyForward.cpp
                 help/HelpWindow.cpp debugger/DebuggerWindow.cpp
                 debugger/VideoTab.cpp)
  set_target_properties(controllers_test_kde PROPERTIES CXX_STANDARD 17)
  target_link_libraries(controllers_test_kde PRIVATE apple2session
                        Qt6::Widgets Qt6::GuiPrivate Qt6::Test SDL3::SDL3)
  target_include_directories(controllers_test_kde PRIVATE
                             "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_SOURCE_DIR}/core/src")
  target_compile_options(controllers_test_kde PRIVATE -Wall -Wextra)
  add_test(NAME controllers_kde COMMAND controllers_test_kde)
  set_tests_properties(controllers_kde PROPERTIES
                       SKIP_RETURN_CODE 77 TIMEOUT 60
                       ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()

if(Qt6Test_FOUND)
  add_executable(debugger_test debugger_test.cpp debugger/DebuggerWindow.cpp
                 debugger/VideoTab.cpp
                 help/HelpWindow.cpp)
  target_include_directories(debugger_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
  target_link_libraries(debugger_test PRIVATE apple2session
                        Qt6::Widgets Qt6::Test)
  target_compile_options(debugger_test PRIVATE -Wall -Wextra)
  add_test(NAME debugger_kde COMMAND debugger_test)
  set_tests_properties(debugger_kde PROPERTIES
                       ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()

find_program(DESKTOP_FILE_VALIDATE desktop-file-validate)
if(DESKTOP_FILE_VALIDATE)
  add_test(NAME desktop_entry_kde
           COMMAND ${DESKTOP_FILE_VALIDATE}
                   "${CMAKE_CURRENT_SOURCE_DIR}/data/${KDE_APP_ID}.desktop")
endif()
find_program(APPSTREAMCLI appstreamcli)
if(APPSTREAMCLI)
  add_test(NAME metainfo_kde
           COMMAND ${APPSTREAMCLI} validate --no-net --pedantic
                   "${CMAKE_CURRENT_SOURCE_DIR}/data/${KDE_APP_ID}.metainfo.xml")
endif()
