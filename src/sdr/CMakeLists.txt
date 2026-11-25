# Live SDR input (no Qt): device interface, simulated receiver, optional SoapySDR and libiio backends,
# ring-buffer live signal and SigMF recording.
add_library(sigdigger_sdr STATIC
    SdrDevice.h SdrBackends.h SdrBackends.cpp
    SimulatedDevice.cpp
    LiveCapture.h LiveCapture.cpp
)
target_include_directories(sigdigger_sdr PUBLIC ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(sigdigger_sdr PUBLIC sigdigger_core)

if(SIGDIGGER_WITH_SOAPY)
    target_sources(sigdigger_sdr PRIVATE SoapyDevice.cpp)
    target_link_libraries(sigdigger_sdr PRIVATE ${SIGDIGGER_SOAPY_TARGET})
    target_compile_definitions(sigdigger_sdr PUBLIC SIGDIGGER_HAVE_SOAPY)
endif()
if(SIGDIGGER_WITH_IIO)
    target_sources(sigdigger_sdr PRIVATE IioDevice.cpp)
    target_link_libraries(sigdigger_sdr PRIVATE ${SIGDIGGER_IIO_TARGET})
    target_compile_definitions(sigdigger_sdr PUBLIC SIGDIGGER_HAVE_IIO)
endif()
