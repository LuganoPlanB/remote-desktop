cmake_minimum_required(VERSION 3.20)
project(ssh_wayremote_client C)
set(CMAKE_C_STANDARD 11)
find_package(SDL3 3.4.18 EXACT CONFIG REQUIRED)
find_package(ZLIB REQUIRED)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/ssh-bootstrap.h"
  COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/../tools/embed-script.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/bootstrap.sh" "${CMAKE_CURRENT_BINARY_DIR}/ssh-bootstrap.h"
  DEPENDS bootstrap.sh ../tools/embed-script.py VERBATIM)
if(NOT WR_HOST_BINARY OR NOT EXISTS "${WR_HOST_BINARY}")
  message(FATAL_ERROR "WR_HOST_BINARY must name the tested static Linux x86-64 host")
endif()
add_custom_target(embedded_host
  COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/../tools/embed-host.py"
    "${WR_HOST_BINARY}" "${CMAKE_CURRENT_BINARY_DIR}/host-payload.h"
  BYPRODUCTS "${CMAKE_CURRENT_BINARY_DIR}/host-payload.h"
  VERBATIM)
add_library(viewer_frontend frontend.c)
target_link_libraries(viewer_frontend PUBLIC SDL3::SDL3)
add_library(viewer_decoder decoder.c ../common/wire.c vendor/ssh-desktop/vt/vt.c
  vendor/ssh-desktop/sixel/sixel.c vendor/ssh-desktop/sixel/palette.c)
target_include_directories(viewer_decoder PRIVATE vendor/ssh-desktop)
target_link_libraries(viewer_decoder PUBLIC ZLIB::ZLIB)
add_executable(ssh-wayremote main.c input.c payload.c ssh.c "${CMAKE_CURRENT_BINARY_DIR}/host-payload.h" "${CMAKE_CURRENT_BINARY_DIR}/ssh-bootstrap.h")
add_dependencies(ssh-wayremote embedded_host)
target_include_directories(ssh-wayremote PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(ssh-wayremote PRIVATE viewer_frontend viewer_decoder)
target_compile_options(ssh-wayremote PRIVATE -Wall -Wextra -Werror)
target_compile_options(viewer_frontend PRIVATE -Wall -Wextra -Werror)
add_executable(viewer-scenario ../tests/viewer-scenario.c)
target_link_libraries(viewer-scenario PRIVATE viewer_frontend viewer_decoder)
