# Embedded Python scripting (optional).
#
# The interpreter is in a separate module, sigdigger_python.{dll,so}, next to the executable. SigDigger loads it
# at runtime (sigdigger_python = the loader), so the application starts without Python installed.
if(SIGDIGGER_WITH_PYTHON)
    add_library(sigdigger_python_impl STATIC PythonEngine.h PythonEngineImpl.cpp)
    target_link_libraries(sigdigger_python_impl PUBLIC sigdigger_plugin_api pybind11::embed)

    add_library(sigdigger_python_module MODULE PythonModule.cpp)
    target_link_libraries(sigdigger_python_module PRIVATE sigdigger_python_impl)
    set_target_properties(sigdigger_python_module PROPERTIES
        PREFIX ""
        OUTPUT_NAME "sigdigger_python"
        CXX_VISIBILITY_PRESET hidden
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/src/app"
        LIBRARY_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/src/app"
        LIBRARY_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/src/app")
    install(TARGETS sigdigger_python_module LIBRARY DESTINATION bin)

    # Windows packages: a private Python (the "embeddable" distribution plus NumPy, prepared by CI) is installed
    # next to the executable, so scripting works without a Python installation.
    set(SIGDIGGER_BUNDLE_PYTHON_DIR "" CACHE PATH "Folder with an embeddable Python to ship next to the executable")
    if(SIGDIGGER_BUNDLE_PYTHON_DIR)
        if(NOT EXISTS "${SIGDIGGER_BUNDLE_PYTHON_DIR}")
            message(FATAL_ERROR "SIGDIGGER_BUNDLE_PYTHON_DIR does not exist: ${SIGDIGGER_BUNDLE_PYTHON_DIR}")
        endif()
        message(STATUS "Bundling Python from ${SIGDIGGER_BUNDLE_PYTHON_DIR}")
        install(DIRECTORY "${SIGDIGGER_BUNDLE_PYTHON_DIR}/" DESTINATION bin)
    endif()
endif()

add_library(sigdigger_python STATIC PythonEngine.h PythonEngineLoader.cpp)
target_link_libraries(sigdigger_python PUBLIC sigdigger_plugin_api ${CMAKE_DL_LIBS})
if(SIGDIGGER_WITH_PYTHON)
    target_compile_definitions(sigdigger_python PRIVATE
        SIGDIGGER_HAS_PYTHON=1
        SIGDIGGER_PYTHON_MODULE_FILE="sigdigger_python${CMAKE_SHARED_MODULE_SUFFIX}"
        SIGDIGGER_PYTHON_VERSION="${Python3_VERSION_MAJOR}.${Python3_VERSION_MINOR}")
    add_dependencies(sigdigger_python sigdigger_python_module)
endif()

# Example and user tool scripts are copied next to the executable.
add_custom_target(sigdigger_scripts ALL
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/scripts ${CMAKE_BINARY_DIR}/src/app/scripts
    COMMENT "Copying Python tool scripts")
install(DIRECTORY ${CMAKE_SOURCE_DIR}/scripts/ DESTINATION bin/scripts FILES_MATCHING PATTERN "*.py")
