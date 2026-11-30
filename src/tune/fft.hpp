// Small radix-2 complex FFT used by the pitch tracker (internal to baccan_tune).
#pragma once

#include <complex>
#include <cstddef>
#include <vector>

namespace baccan::tune::detail {

class Fft {
public:
    explicit Fft(std::size_t size_pow2);
    [[nodiscard]] std::size_t size() const noexcept { return n_; }
    /// In-place transform of `data` (size() elements). The inverse is scaled by 1/N.
    void forward(std::complex<double>* data) const;
    void inverse(std::complex<double>* data) const;

private:
    void transform(std::complex<double>* data, bool inverse) const;
    std::size_t n_;
    std::vector<std::complex<double>> twiddle_; // exp(-2 pi i k / n), k < n/2
    std::vector<std::size_t> bitrev_;
};

[[nodiscard]] std::size_t next_pow2(std::size_t n) noexcept;

} // namespace baccan::tune::detail
