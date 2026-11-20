# Signal processing: FFT, filters, resampling, spectra, blind analysis and demodulation. No Qt.
add_library(sigdigger_dsp STATIC
    Fft.h Fft.cpp
    Window.h Window.cpp
    Fir.h Fir.cpp
    Nco.h
    Resampler.h Resampler.cpp
    Spectrum.h Spectrum.cpp
    Demod.h Demod.cpp
    Analysis.h Analysis.cpp
)
target_link_libraries(sigdigger_dsp PUBLIC sigdigger_core)
