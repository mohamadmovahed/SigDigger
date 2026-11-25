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

if(TARGET dvbs2rx)
    target_sources(sigdigger_tools PRIVATE Dvbs2Tool.cpp Dvbs2Live.h Dvbs2Live.cpp)
    target_link_libraries(sigdigger_tools PRIVATE dvbs2rx::dvbs2rx)
    # PUBLIC: the GUI shows the DVB-S2 panel only when the receiver is built in.
    target_compile_definitions(sigdigger_tools PUBLIC SIGDIGGER_HAVE_DVBS2)
endif()
