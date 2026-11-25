find_package(Catch2 3 QUIET)
if(NOT Catch2_FOUND)
    include(FetchContent)
    FetchContent_Declare(Catch2
        GIT_REPOSITORY https://github.com/catchorg/Catch2.git
        GIT_TAG v3.7.1
        GIT_SHALLOW TRUE)
    FetchContent_MakeAvailable(Catch2)
    list(APPEND CMAKE_MODULE_PATH ${catch2_SOURCE_DIR}/extras)
endif()
include(Catch)

add_executable(core_tests
    SignalGen.h
    test_formats.cpp
    test_dsp.cpp
    test_analysis.cpp
    test_demod.cpp
    test_tools.cpp
)
target_link_libraries(core_tests PRIVATE sigdigger_core sigdigger_dsp sigdigger_tools Catch2::Catch2WithMain)
if(TARGET dvbs2rx)
    target_sources(core_tests PRIVATE test_dvbs2.cpp)
    target_link_libraries(core_tests PRIVATE dvbs2rx::dvbs2rx)
endif()
catch_discover_tests(core_tests)

if(SIGDIGGER_BUILD_GUI)
    find_package(Qt6 REQUIRED COMPONENTS Test)
    add_executable(gui_tests test_gui.cpp)
    target_link_libraries(gui_tests PRIVATE sigdigger_gui Qt6::Test Catch2::Catch2)
    target_compile_definitions(gui_tests PRIVATE SIGDIGGER_TEST_PLUGIN_DIR="$<TARGET_FILE_DIR:sigdigger_example_plugin>")
    add_dependencies(gui_tests sigdigger_example_plugin)
    if(TARGET dvbs2rx)
        target_link_libraries(gui_tests PRIVATE dvbs2rx::dvbs2rx)
    endif()
    catch_discover_tests(gui_tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()
