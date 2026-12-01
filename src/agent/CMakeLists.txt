# AI agent access: the agent tools, the Model Context Protocol (MCP) server and the in-app chat. Qt Core and
# Network only, so the stdio bridge (sigdigger-mcp) can use it without the GUI.
find_package(Qt6 REQUIRED COMPONENTS Core Network)
add_library(sigdigger_agent STATIC
    AgentTools.h AgentTools.cpp
    McpServer.h McpServer.cpp
    AgentServer.h AgentServer.cpp
    McpHttpServer.h McpHttpServer.cpp
    ChatAgent.h ChatAgent.cpp
)
target_include_directories(sigdigger_agent PUBLIC ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(sigdigger_agent PUBLIC sigdigger_core sigdigger_dsp sigdigger_plugin_api Qt6::Core Qt6::Network)
target_compile_definitions(sigdigger_agent PRIVATE SIGDIGGER_VERSION="${PROJECT_VERSION}")
set_target_properties(sigdigger_agent PROPERTIES AUTOMOC ON)
