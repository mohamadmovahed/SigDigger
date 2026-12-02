qt_add_library(sigdigger_gui STATIC
    Theme.h Theme.cpp
    ColorMap.h ColorMap.cpp
    PlotUtil.h PlotUtil.cpp
    BackgroundWorker.h BackgroundWorker.cpp
    SignalModel.h SignalModel.cpp
    SpectrogramView.h SpectrogramView.cpp
    SpectrumView.h SpectrumView.cpp
    TimeView.h TimeView.cpp
    ConstellationView.h ConstellationView.cpp
    SignalView.h SignalView.cpp
    OverviewBar.h OverviewBar.cpp
    Playback.h Playback.cpp
    ToolRegistry.h ToolRegistry.cpp
    ToolDialog.h ToolDialog.cpp
    Recipe.h Recipe.cpp
    OpenRawDialog.h OpenRawDialog.cpp
    Panels.h Panels.cpp
    MainWindow.h MainWindow.cpp MainWindowUtil.h
    MainWindowUi.cpp MainWindowFiles.cpp MainWindowView.cpp MainWindowTools.cpp MainWindowPython.cpp MainWindowLive.cpp
    LivePanel.h LivePanel.cpp
    AgentPanel.h AgentPanel.cpp ChatPanel.h ChatPanel.cpp MainWindowAgent.cpp
    ConsolePanel.h ConsolePanel.cpp
)
if(TARGET dvbs2rx)
    target_sources(sigdigger_gui PRIVATE Dvbs2Monitor.h Dvbs2Monitor.cpp Dvbs2Panel.h Dvbs2Panel.cpp)
endif()
target_include_directories(sigdigger_gui PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(sigdigger_gui PUBLIC sigdigger_core sigdigger_dsp sigdigger_tools sigdigger_python sigdigger_sdr sigdigger_agent Qt6::Widgets)
target_compile_definitions(sigdigger_gui PRIVATE SIGDIGGER_VERSION="${PROJECT_VERSION}")
