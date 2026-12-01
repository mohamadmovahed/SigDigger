# sigdigger-mcp: the stdio MCP server AI clients start; it forwards tool calls to the running SigDigger, or serves
# them on its own with --headless.
qt_add_executable(sigdigger_mcp main.cpp Headless.h Headless.cpp ${CMAKE_SOURCE_DIR}/src/gui/ToolRegistry.cpp)
target_include_directories(sigdigger_mcp PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(sigdigger_mcp PRIVATE sigdigger_agent sigdigger_tools)
target_compile_definitions(sigdigger_mcp PRIVATE SIGDIGGER_VERSION="${PROJECT_VERSION}")
# Next to SigDigger, where the AI Agents panel tells the user to find it.
set_target_properties(sigdigger_mcp PROPERTIES OUTPUT_NAME sigdigger-mcp
                      RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/src/app
                      RUNTIME_OUTPUT_DIRECTORY_DEBUG ${CMAKE_BINARY_DIR}/src/app
                      RUNTIME_OUTPUT_DIRECTORY_RELEASE ${CMAKE_BINARY_DIR}/src/app)
install(TARGETS sigdigger_mcp RUNTIME DESTINATION bin)
