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
    test_live.cpp
)
target_link_libraries(core_tests PRIVATE sigdigger_core sigdigger_dsp sigdigger_tools sigdigger_sdr Catch2::Catch2WithMain)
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
    if(SIGDIGGER_WITH_PYTHON)
        target_compile_definitions(gui_tests PRIVATE
            SIGDIGGER_TEST_MODULE_DIR="${CMAKE_BINARY_DIR}/src/app"
            SIGDIGGER_TEST_SCRIPTS_DIR="${CMAKE_SOURCE_DIR}/scripts")
    endif()
    catch_discover_tests(gui_tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()

if(SIGDIGGER_WITH_PYTHON)
    add_executable(python_tests test_python.cpp)
    target_link_libraries(python_tests PRIVATE sigdigger_python_impl Catch2::Catch2WithMain)
    target_compile_definitions(python_tests PRIVATE
        SIGDIGGER_SCRIPTS_DIR="${CMAKE_SOURCE_DIR}/scripts"
        SIGDIGGER_TEST_TMP_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    catch_discover_tests(python_tests DISCOVERY_MODE PRE_TEST)

    # The application path: the module loaded at runtime.
    add_executable(python_module_tests test_python_module.cpp)
    target_link_libraries(python_module_tests PRIVATE sigdigger_python Catch2::Catch2WithMain)
    target_compile_definitions(python_module_tests PRIVATE SIGDIGGER_MODULE_DIR="${CMAKE_BINARY_DIR}/src/app")
    catch_discover_tests(python_module_tests DISCOVERY_MODE PRE_TEST)
endif()

if(SIGDIGGER_BUILD_GUI)
    # AI agent access: tools, MCP protocol, the sigdigger-mcp bridge (to a running server and headless), HTTP, chat.
    add_executable(agent_tests test_agent.cpp)
    target_link_libraries(agent_tests PRIVATE sigdigger_agent sigdigger_tools Catch2::Catch2)
    target_compile_definitions(agent_tests PRIVATE SIGDIGGER_MCP_BRIDGE="$<TARGET_FILE:sigdigger_mcp>")
    add_dependencies(agent_tests sigdigger_mcp)
    catch_discover_tests(agent_tests)
endif()
