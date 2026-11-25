find_package(GTest QUIET)
if(NOT GTest_FOUND)
  include(FetchContent)
  FetchContent_Declare(googletest URL https://github.com/google/googletest/archive/refs/tags/v1.14.0.tar.gz)
  set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(googletest)
endif()

add_executable(dvbs2rx_tests
  test_bbframe.cpp
  test_constellation.cpp
  test_fec.cpp
  test_modcod.cpp
  test_plframe.cpp
  test_receiver.cpp
  test_ts.cpp)
target_link_libraries(dvbs2rx_tests PRIVATE dvbs2rx::dvbs2rx GTest::gtest_main)
include(GoogleTest)
gtest_discover_tests(dvbs2rx_tests DISCOVERY_TIMEOUT 60)
