# librtmc: an ORB-independent C API over an installed OpenRTM-aist 2.x.
#
#   cmake -B build -DOpenRTM_DIR=<prefix>/lib/cmake/openrtm-2.1
#   cmake --build build && ctest --test-dir build
#
# SPDX-License-Identifier: LGPL-2.1-or-later
cmake_minimum_required(VERSION 3.16)
project(librtmc VERSION 0.3.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

option(RTMC_BUILD_TESTS "Build the C unit tests" ON)

find_package(OpenRTM 2 REQUIRED)
message(STATUS "librtmc: OpenRTM-aist ${OPENRTM_VERSION} on ${OPENRTM_ORB}")

add_library(rtmc SHARED src/rtmc.cpp src/typecode_default.cpp)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(rtmc PRIVATE -Wall -Wextra)
endif()
target_include_directories(rtmc
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
  PRIVATE ${OPENRTM_INCLUDE_DIRS})
# OPENRTM_CFLAGS carries the ORB's definitions (-D__x86__ ... for omniORB).
target_compile_options(rtmc PRIVATE ${OPENRTM_CFLAGS})
# OutPortBase::init is virtual from OpenRTM-aist 2.1 on.
if(OPENRTM_VERSION VERSION_GREATER_EQUAL 2.1)
  target_compile_definitions(rtmc PRIVATE RTMC_OUTPORT_INIT_VIRTUAL=1)
endif()
target_link_directories(rtmc PRIVATE ${OPENRTM_LIBRARY_DIRS})
target_link_libraries(rtmc PRIVATE ${OPENRTM_LIBRARIES})
set_target_properties(rtmc PROPERTIES
  VERSION ${PROJECT_VERSION}
  SOVERSION 0
  CXX_VISIBILITY_PRESET hidden
  VISIBILITY_INLINES_HIDDEN ON
  BUILD_RPATH "${OPENRTM_LIBRARY_DIRS}")
if(NOT WIN32)
  # Only the rtmc_* functions are exported.
  target_link_options(rtmc PRIVATE "LINKER:--exclude-libs,ALL")
endif()

include(GNUInstallDirs)
install(TARGETS rtmc EXPORT rtmcTargets
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/rtmc DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT rtmcTargets NAMESPACE rtmc::
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/rtmc
  FILE rtmcConfig.cmake)

if(RTMC_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

option(RTMC_BUILD_EXAMPLES "Build the examples" ON)
if(RTMC_BUILD_EXAMPLES)
  add_executable(rtmc_hello examples/hello.c)
  target_link_libraries(rtmc_hello PRIVATE rtmc)
  if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(rtmc_hello PRIVATE -Wall -Wextra)
  endif()
endif()
