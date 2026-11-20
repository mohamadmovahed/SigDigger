# Example plugin, built as a shared library into <build>/src/app/plugins next to the executable.
add_library(sigdigger_example_plugin MODULE PowerPlugin.cpp)
target_link_libraries(sigdigger_example_plugin PRIVATE sigdigger_plugin_api)
set_target_properties(sigdigger_example_plugin PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
    PREFIX ""
    OUTPUT_NAME "sigdigger_power"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/src/app/plugins"
    LIBRARY_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/src/app/plugins"
    LIBRARY_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/src/app/plugins")
install(TARGETS sigdigger_example_plugin LIBRARY DESTINATION bin/plugins)
