# Core library: pure C++20, no Qt dependency, so it can also back a command-line tool.
add_library(sigdigger_core STATIC
    Types.h Paths.h Job.h
    MappedFile.h MappedFile.cpp
    SampleFormat.h SampleFormat.cpp
    SignalSource.h SignalSource.cpp
    SignalFile.h SignalFile.cpp
    Json.h Json.cpp
    Units.h Units.cpp
)
target_include_directories(sigdigger_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_compile_features(sigdigger_core PUBLIC cxx_std_20)

find_package(Threads REQUIRED)
target_link_libraries(sigdigger_core PUBLIC Threads::Threads)
