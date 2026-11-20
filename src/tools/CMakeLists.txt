# Plugin API (header-only on top of core and dsp) and the tools built into SigDigger.
add_library(sigdigger_plugin_api INTERFACE)
target_include_directories(sigdigger_plugin_api INTERFACE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(sigdigger_plugin_api INTERFACE sigdigger_core sigdigger_dsp)

add_library(sigdigger_tools STATIC
    BuiltinTools.h BuiltinTools.cpp
    EditTools.cpp
    AnalysisTools.cpp
    DemodTools.cpp
    ToolUtil.h ToolUtil.cpp
)
target_link_libraries(sigdigger_tools PUBLIC sigdigger_plugin_api)
