# dvbs2rx: standalone DVB-S2/S2X receiver library (IQ -> BBFRAME). Pure C++20; depends only
# on the standard library and the `ldpc` library. No Kilid headers: it can be copied out and
# built on its own.
#
# The ldpc dependency is taken from, in order: an existing ldpc::ldpc target, DVBS2RX_LDPC_DIR
# (a source checkout, added with add_subdirectory), find_package(ldpc), FetchContent.
cmake_minimum_required(VERSION 3.20)
project(dvbs2rx VERSION 0.1.0 DESCRIPTION "DVB-S2/S2X receiver (IQ to BBFRAME)" LANGUAGES CXX)

if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
  set(DVBS2RX_IS_TOP_LEVEL ON)
else()
  set(DVBS2RX_IS_TOP_LEVEL OFF)
endif()

option(DVBS2RX_BUILD_TESTS "Build the dvbs2rx unit tests" ${DVBS2RX_IS_TOP_LEVEL})
set(DVBS2RX_LDPC_DIR "" CACHE PATH "Source checkout of the ldpc library (optional)")

if(NOT TARGET ldpc::ldpc)
  if(DVBS2RX_LDPC_DIR)
    add_subdirectory("${DVBS2RX_LDPC_DIR}" "${CMAKE_BINARY_DIR}/_deps/ldpc" EXCLUDE_FROM_ALL)
  else()
    find_package(ldpc QUIET CONFIG)
    if(NOT ldpc_FOUND)
      include(FetchContent)
      FetchContent_Declare(ldpc GIT_REPOSITORY https://github.com/mohamadmovahed/Ldpc.git
                                GIT_TAG af1cbf1dafef528a66aaab5e96d7151720755e9c)
      FetchContent_MakeAvailable(ldpc)
    endif()
  endif()
endif()

add_library(dvbs2rx
  src/bbframe.cpp
  src/constellation.cpp
  src/demodulator.cpp
  src/fec.cpp
  src/modcod.cpp
  src/modulator.cpp
  src/plframe.cpp
  src/receiver.cpp
  src/ts.cpp)
add_library(dvbs2rx::dvbs2rx ALIAS dvbs2rx)
target_compile_features(dvbs2rx PUBLIC cxx_std_20)
target_include_directories(dvbs2rx PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>)
target_link_libraries(dvbs2rx PRIVATE ldpc::ldpc)
set_target_properties(dvbs2rx PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(DVBS2RX_IS_TOP_LEVEL)
  if(MSVC)
    target_compile_options(dvbs2rx PRIVATE /W4 /WX)
  else()
    target_compile_options(dvbs2rx PRIVATE -Wall -Wextra -Wpedantic -Werror)
  endif()
endif()

if(DVBS2RX_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
