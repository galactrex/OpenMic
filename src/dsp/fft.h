#pragma once
// A real-input radix-2 FFT for the app's live voiceprint (not used on the audio thread).
#include <complex>
#include <cstddef>
#include <vector>

namespace om::dsp {

class RealFft {
public:
    // n: a power of two, at least 4.
    explicit RealFft(int n);
    int size() const { return n_; }
    // in: n samples. out: n / 2 + 1 bins, DC to Nyquist, unscaled (a full-scale cosine at bin k
    // gives |out[k]| = n / 2).
    void forward(const float* in, std::complex<float>* out);

private:
    int n_;
    std::vector<std::complex<double>> twiddle_, work_;
    std::vector<int> bitrev_;
};

}  // namespace om::dsp
