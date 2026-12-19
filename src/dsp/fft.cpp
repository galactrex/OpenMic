#include "dsp/fft.h"

#include <cmath>

namespace om::dsp {

RealFft::RealFft(int n) : n_(n), twiddle_(size_t(n / 2)), work_(size_t(n)), bitrev_(size_t(n)) {
    constexpr double kPi = 3.14159265358979323846;
    for (int k = 0; k < n / 2; ++k) twiddle_[size_t(k)] = std::polar(1.0, -2.0 * kPi * k / n);
    int bits = 0;
    while ((1 << bits) < n) ++bits;
    for (int i = 0; i < n; ++i) {
        int r = 0;
        for (int b = 0; b < bits; ++b) r |= ((i >> b) & 1) << (bits - 1 - b);
        bitrev_[size_t(i)] = r;
    }
}

void RealFft::forward(const float* in, std::complex<float>* out) {
    // Iterative complex radix-2 in double: 2048 points every 40 ms is far below any budget, and
    // double keeps the error orders under the display's resolution.
    for (int i = 0; i < n_; ++i) work_[size_t(bitrev_[size_t(i)])] = in[i];
    for (int len = 2; len <= n_; len <<= 1) {
        const int half = len / 2, step = n_ / len;
        for (int start = 0; start < n_; start += len)
            for (int j = 0; j < half; ++j) {
                const std::complex<double> t = twiddle_[size_t(j * step)] * work_[size_t(start + j + half)];
                work_[size_t(start + j + half)] = work_[size_t(start + j)] - t;
                work_[size_t(start + j)] += t;
            }
    }
    for (int k = 0; k <= n_ / 2; ++k) out[k] = std::complex<float>(work_[size_t(k)]);
}

}  // namespace om::dsp
