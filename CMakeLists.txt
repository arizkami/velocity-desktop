cmake_minimum_required(VERSION 3.20)
project(spheredesktop VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(DEPS REQUIRED IMPORTED_TARGET
  wayland-client wayland-egl wayland-cursor egl glesv2
  freetype2 harfbuzz fontconfig xkbcommon libpng gdk-pixbuf-2.0 gio-2.0 gio-unix-2.0 libpulse libdrm)
pkg_get_variable(WAYLAND_PROTOCOLS_DIR wayland-protocols pkgdatadir)
find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)

# ---- Yoga layout: system package if present, otherwise fetched from GitHub ----
pkg_check_modules(YOGA QUIET IMPORTED_TARGET yoga)
if(YOGA_FOUND)
  message(STATUS "Using system Yoga ${YOGA_VERSION}")
  set(YOGA_TARGET PkgConfig::YOGA)
else()
  message(STATUS "System Yoga not found - fetching facebook/yoga v3.2.1")
  include(FetchContent)
  FetchContent_Declare(yoga
    GIT_REPOSITORY https://github.com/facebook/yoga.git
    GIT_TAG        v3.2.1
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  yoga)
  FetchContent_MakeAvailable(yoga)
  set(YOGA_TARGET yogacore)
endif()

# ---- Wayland protocol code generation ----
set(PROTO_DIR ${CMAKE_BINARY_DIR}/protocols)
file(MAKE_DIRECTORY ${PROTO_DIR})
set(PROTO_SRCS)
function(wl_protocol name xml)
  add_custom_command(
    OUTPUT ${PROTO_DIR}/${name}-client-protocol.h ${PROTO_DIR}/${name}-protocol.c
    COMMAND ${WAYLAND_SCANNER} client-header ${xml} ${PROTO_DIR}/${name}-client-protocol.h
    COMMAND ${WAYLAND_SCANNER} private-code  ${xml} ${PROTO_DIR}/${name}-protocol.c
    DEPENDS ${xml} VERBATIM)
  set(PROTO_SRCS ${PROTO_SRCS} ${PROTO_DIR}/${name}-protocol.c
                 ${PROTO_DIR}/${name}-client-protocol.h PARENT_SCOPE)
endfunction()
wl_protocol(xdg-shell ${WAYLAND_PROTOCOLS_DIR}/stable/xdg-shell/xdg-shell.xml)
wl_protocol(xdg-activation-v1 ${WAYLAND_PROTOCOLS_DIR}/staging/xdg-activation/xdg-activation-v1.xml)
wl_protocol(ext-background-effect-v1 ${WAYLAND_PROTOCOLS_DIR}/staging/ext-background-effect/ext-background-effect-v1.xml)
# vendored (wlr-protocols, MIT-style licence in the files)
wl_protocol(wlr-layer-shell-unstable-v1 ${CMAKE_SOURCE_DIR}/protocols/wlr-layer-shell-unstable-v1.xml)
wl_protocol(wlr-screencopy-unstable-v1 ${CMAKE_SOURCE_DIR}/protocols/wlr-screencopy-unstable-v1.xml)
wl_protocol(wlr-output-management-unstable-v1 ${CMAKE_SOURCE_DIR}/protocols/wlr-output-management-unstable-v1.xml)
wl_protocol(wlr-foreign-toplevel-management-unstable-v1 ${CMAKE_SOURCE_DIR}/protocols/wlr-foreign-toplevel-management-unstable-v1.xml)
# vendored (Weston, MIT): lets sphere-shell be Weston's desktop-shell client
wl_protocol(weston-desktop-shell ${CMAKE_SOURCE_DIR}/protocols/weston-desktop-shell.xml)

# ---- GLSL shaders embedded as C++ raw strings ----
file(GLOB SHADER_FILES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/shaders/*.glsl)
set(SHADER_HDR ${CMAKE_BINARY_DIR}/generated/shaders_embedded.h)
add_custom_command(
  OUTPUT ${SHADER_HDR}
  COMMAND ${CMAKE_COMMAND} -DOUT=${SHADER_HDR} -DSRC_DIR=${CMAKE_SOURCE_DIR}/shaders
          -P ${CMAKE_SOURCE_DIR}/cmake/EmbedShaders.cmake
  DEPENDS ${SHADER_FILES} ${CMAKE_SOURCE_DIR}/cmake/EmbedShaders.cmake
  VERBATIM)

# ---- libsphere: rendering, text, layout, Wayland client, app toolkit, IPC ----
add_library(sphere STATIC
  src/platform/wayland.cpp src/platform/toplevels.cpp
  src/gfx/gl_util.cpp
  src/gfx/renderer.cpp
  src/text/text.cpp
  src/ui/layout.cpp
  src/sphere/app.cpp
  src/sphere/ipc.cpp
  src/sphere/settings.cpp
  src/sphere/sysinfo.cpp
  src/sphere/theme.cpp
  src/sphere/wallpaper.cpp
  src/sphere/system.cpp
  src/sphere/appindex.cpp
  ${PROTO_SRCS}
  ${SHADER_HDR})
target_include_directories(sphere PUBLIC
  ${CMAKE_SOURCE_DIR}/src ${PROTO_DIR} ${CMAKE_BINARY_DIR}/generated)
target_link_libraries(sphere PUBLIC PkgConfig::DEPS ${YOGA_TARGET} m)
set(SPHERE_WARNINGS
  $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers>)
target_compile_options(sphere PRIVATE ${SPHERE_WARNINGS})

# ---- programs ----
function(sphere_program name)
  add_executable(${name} ${ARGN})
  target_link_libraries(${name} PRIVATE sphere)
  target_compile_options(${name} PRIVATE ${SPHERE_WARNINGS})
endfunction()
sphere_program(sphere-shell src/shell/main.cpp src/shell/shell.cpp src/shell/launchpad.cpp src/shell/topbar.cpp src/shell/missioncontrol.cpp src/shell/notifyd.cpp src/shell/appmenus.cpp src/shell/auth.cpp)
sphere_program(sphere-files src/apps/files/main.cpp)
sphere_program(sphere-terminal src/apps/terminal/main.cpp)
sphere_program(sphere-settings src/apps/settings/main.cpp)
sphere_program(sphere-displays src/tools/displays.cpp)
sphere_program(sphere-screenshot src/tools/screenshot.cpp)

# ---- install (scripts/install.sh; default prefix /opt/sphereos) ----
if(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
  set(CMAKE_INSTALL_PREFIX /opt/sphereos CACHE PATH "install prefix" FORCE)
endif()
install(TARGETS sphere-shell sphere-files sphere-terminal sphere-settings sphere-displays sphere-screenshot RUNTIME DESTINATION bin)
install(PROGRAMS session/sphereos-session session/sphereos-shell-start session/sphereos-shell-loop
                 session/sphereos-askpass scripts/uninstall.sh
        DESTINATION bin)
install(FILES session/sphereos-portals.conf DESTINATION share/xdg-desktop-portal)
install(DIRECTORY themes/SphereOS DESTINATION share/themes)   # window style for other apps (labwc, GTK 3/4)
install(FILES README.md DESTINATION .)
