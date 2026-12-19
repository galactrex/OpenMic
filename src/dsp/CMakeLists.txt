# omdsp: portable DSP library (no windows.h). Later tasks add sources here.
add_library(omdsp STATIC
    biquad.cpp
    chain.cpp
    compressor.cpp
    deesser.cpp
    eq.cpp
    fft.cpp
    gate.cpp
    limiter.cpp
    params.cpp
    presets.cpp
    waterfall.cpp
)
target_include_directories(omdsp PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
