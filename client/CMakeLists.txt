# Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.20)
set(version_file "${CMAKE_CURRENT_SOURCE_DIR}/../VERSION")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${version_file}")
file(READ "${version_file}" WR_VERSION)
string(STRIP "${WR_VERSION}" WR_VERSION)
if(NOT WR_VERSION MATCHES "^[0-9]+[.][0-9]+[.][0-9]+$")
  message(FATAL_ERROR "VERSION must be MAJOR.MINOR.PATCH")
endif()
project(plan_b_remote_client VERSION "${WR_VERSION}" LANGUAGES C)
configure_file(bootstrap.sh bootstrap.sh @ONLY)
set(CMAKE_C_STANDARD 11)
find_package(SDL3 3.4.18 EXACT CONFIG REQUIRED)
if(WIN32)
  # Compile the same pinned zlib sources used for the Linux host.
  set(zlib_sources adler32.c compress.c crc32.c deflate.c infback.c inffast.c
    inflate.c inftrees.c trees.c uncompr.c zutil.c)
  list(TRANSFORM zlib_sources PREPEND "${WR_ZLIB_SOURCE}/")
  add_library(win_zlib STATIC ${zlib_sources})
  target_include_directories(win_zlib PUBLIC "${WR_ZLIB_SOURCE}")
  add_library(ZLIB::ZLIB ALIAS win_zlib)
  set(transport windows.c)
else()
  find_package(ZLIB REQUIRED)
  set(transport posix.c ssh.c)
endif()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/ssh-bootstrap.h"
  COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/../tools/embed-script.py"
    "${CMAKE_CURRENT_BINARY_DIR}/bootstrap.sh" "${CMAKE_CURRENT_BINARY_DIR}/ssh-bootstrap.h"
  DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/bootstrap.sh" ../tools/embed-script.py VERBATIM)
if(NOT WR_HOST_BINARY OR NOT EXISTS "${WR_HOST_BINARY}")
  message(FATAL_ERROR "WR_HOST_BINARY must name the tested static Linux x86-64 host")
endif()
if(NOT WR_FOOT_ARCHIVE OR NOT EXISTS "${WR_FOOT_ARCHIVE}")
  message(FATAL_ERROR "WR_FOOT_ARCHIVE must name the static foot archive")
endif()
add_custom_target(embedded_host
  COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/../tools/embed-host.py"
    "${WR_HOST_BINARY}" "${CMAKE_CURRENT_BINARY_DIR}/host-payload.h" "${WR_FOOT_ARCHIVE}"
  BYPRODUCTS "${CMAKE_CURRENT_BINARY_DIR}/host-payload.h"
  VERBATIM)
add_library(viewer_frontend frontend.c)
target_link_libraries(viewer_frontend PUBLIC SDL3::SDL3)
add_library(viewer_decoder decoder.c ../common/wire.c vendor/ssh-desktop/vt/vt.c
  vendor/ssh-desktop/sixel/sixel.c vendor/ssh-desktop/sixel/palette.c)
target_include_directories(viewer_decoder PRIVATE vendor/ssh-desktop)
target_link_libraries(viewer_decoder PUBLIC ZLIB::ZLIB)
add_executable(plan-b-remote main.c input.c payload.c ssh-setup.c ${transport} "${CMAKE_CURRENT_BINARY_DIR}/host-payload.h" "${CMAKE_CURRENT_BINARY_DIR}/ssh-bootstrap.h")
add_dependencies(plan-b-remote embedded_host)
target_compile_definitions(plan-b-remote PRIVATE WR_VERSION="${WR_VERSION}")
target_include_directories(plan-b-remote PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(plan-b-remote PRIVATE viewer_frontend viewer_decoder)
if(WIN32)
  # Keep the console subsystem and convert the UTF-16 command line in wmain.
  target_link_options(plan-b-remote PRIVATE -municode -static)
  target_compile_definitions(plan-b-remote PRIVATE _WIN32_WINNT=0x0A00)
endif()
target_compile_options(plan-b-remote PRIVATE -Wall -Wextra -Werror)
target_compile_options(viewer_frontend PRIVATE -Wall -Wextra -Werror)
add_executable(viewer-scenario ../tests/viewer-scenario.c)
target_link_libraries(viewer-scenario PRIVATE viewer_frontend viewer_decoder)
