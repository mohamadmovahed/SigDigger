qt_add_executable(sigdigger WIN32 main.cpp)
target_link_libraries(sigdigger PRIVATE sigdigger_gui)
target_compile_definitions(sigdigger PRIVATE SIGDIGGER_VERSION="${PROJECT_VERSION}")
set_target_properties(sigdigger PROPERTIES OUTPUT_NAME SigDigger)

if(WIN32)
    # Icon and version information of SigDigger.exe
    set(SIGDIGGER_ICO "${CMAKE_SOURCE_DIR}/assets/sigdigger.ico")
    file(TO_CMAKE_PATH "${SIGDIGGER_ICO}" SIGDIGGER_ICO)
    configure_file(sigdigger.rc.in ${CMAKE_CURRENT_BINARY_DIR}/sigdigger.rc @ONLY)
    target_sources(sigdigger PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/sigdigger.rc)
endif()

install(TARGETS sigdigger RUNTIME DESTINATION bin)

if(WIN32)
    # Bundle the Qt runtime into the install tree (used by CPack).
    qt_generate_deploy_app_script(
        TARGET sigdigger
        OUTPUT_SCRIPT deploy_script
        NO_UNSUPPORTED_PLATFORM_ERROR)
    install(SCRIPT ${deploy_script})
    # And the Microsoft C++ runtime, so SigDigger runs on PCs without the Visual C++ redistributable.
    set(CMAKE_INSTALL_SYSTEM_RUNTIME_DESTINATION bin)
    set(CMAKE_INSTALL_UCRT_LIBRARIES TRUE)
    include(InstallRequiredSystemLibraries)
elseif(UNIX AND NOT APPLE)
    install(FILES sigdigger.desktop DESTINATION share/applications)
    install(FILES ${CMAKE_SOURCE_DIR}/assets/sigdigger.png DESTINATION share/icons/hicolor/256x256/apps)
endif()
