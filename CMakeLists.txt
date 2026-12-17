cmake_minimum_required(VERSION 3.21)
project(DispV VERSION 0.2.1 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(Qt6 6.4 REQUIRED COMPONENTS Core Gui Widgets Network OpenGLWidgets)
find_package(PkgConfig REQUIRED)
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavcodec libavutil libswscale)

add_library(dispv_core STATIC
  third_party/monocypher/monocypher.c
  src/AppController.cpp src/AppController.h
  src/Capture.h src/CursorOverlay.h src/Frame.h
  src/Connection.cpp src/Connection.h
  src/Discovery.cpp src/Discovery.h
  src/MediaLink.cpp src/MediaLink.h
  src/MainWindow.cpp src/MainWindow.h
  src/ReceiverPipeline.cpp src/ReceiverPipeline.h
  src/SecureChannel.cpp src/SecureChannel.h
  src/SenderPipeline.cpp src/SenderPipeline.h
  src/Settings.cpp src/Settings.h
  src/VideoCodec.cpp src/VideoCodec.h
  src/ViewerWindow.cpp src/ViewerWindow.h)
target_sources(dispv_core PRIVATE src/dispv.qrc)
set_target_properties(dispv_core PROPERTIES AUTORCC ON)
target_include_directories(dispv_core PUBLIC src third_party/monocypher)
target_compile_definitions(dispv_core PUBLIC DISPV_VERSION="${PROJECT_VERSION}")
target_compile_options(dispv_core PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra>)
target_link_libraries(dispv_core PUBLIC Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network
  Qt6::OpenGLWidgets PkgConfig::FFMPEG)

if(WIN32)
  target_sources(dispv_core PRIVATE src/CaptureWindows.cpp src/CaptureWindows.h
    src/VirtualDisplayWindows.cpp src/VirtualDisplayWindows.h)
  target_compile_definitions(dispv_core PUBLIC UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
    _WIN32_WINNT=0x0A00)
  target_link_libraries(dispv_core PUBLIC d3d11 dxgi dxguid setupapi newdev winmm ws2_32 bcrypt shell32 ole32)
else()
  find_package(Qt6 REQUIRED COMPONENTS DBus)
  pkg_check_modules(PIPEWIRE REQUIRED IMPORTED_TARGET libpipewire-0.3)
  target_sources(dispv_core PRIVATE src/CaptureLinux.cpp src/CaptureLinux.h)
  target_link_libraries(dispv_core PUBLIC Qt6::DBus PkgConfig::PIPEWIRE)
endif()

add_executable(dispv WIN32 src/main.cpp)
if(WIN32)
  target_sources(dispv PRIVATE packaging/windows/dispv.rc)
endif()
target_link_libraries(dispv PRIVATE dispv_core)

enable_testing()
add_executable(dispv_tests tests/tests.cpp)
target_link_libraries(dispv_tests PRIVATE dispv_core)
add_test(NAME dispv_tests COMMAND dispv_tests)

if(NOT WIN32)
  include(GNUInstallDirs)
  install(TARGETS dispv RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
  install(FILES packaging/linux/dispv.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
  install(FILES packaging/linux/dispv.svg
    DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
  install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/dispv RENAME copyright)
  install(FILES THIRD-PARTY.md third_party/monocypher/LICENCE.md DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/dispv)
endif()

if(NOT WIN32)
  set(CPACK_GENERATOR DEB)
  set(CPACK_STRIP_FILES ON)
  set(CPACK_PACKAGING_INSTALL_PREFIX /usr)
  set(CPACK_PACKAGE_NAME dispv)
  set(CPACK_PACKAGE_CONTACT "MRA810 <175801675+MRA810@users.noreply.github.com>")
  set(CPACK_DEBIAN_PACKAGE_HOMEPAGE "https://github.com/MRA810/DispV")
  set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Use another computer on your Wi-Fi as a second display")
  set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
  set(CPACK_DEBIAN_PACKAGE_SECTION utils)
  set(CPACK_DEBIAN_PACKAGE_DEPENDS # for Ubuntu 26.04; other releases name these differently
    "libqt6openglwidgets6, libqt6widgets6, libqt6network6, libqt6dbus6, qt6-wayland, libavcodec62 | libavcodec-extra62, libavutil60, libswscale9, libpipewire-0.3-0t64")
  set(CPACK_DEBIAN_PACKAGE_RECOMMENDS "intel-media-va-driver-non-free")
  include(CPack)
endif()
