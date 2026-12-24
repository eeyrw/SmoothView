#include "smoothview/waveform/Analysis.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <limits>

namespace sv {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 2.0 * kPi;
constexpr size_t kMinFftSize = 256;

void fftInPlace(std::vector<std::complex<double>>& data) {
    const size_t n = data.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) {
            j ^= bit;
        }
        j ^= bit;
        if (i < j) {
            std::swap(data[i], data[j]);
        }
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        const double angle = -kTwoPi / static_cast<double>(len);
        const std::complex<double> wLen(std::cos(angle), std::sin(angle));
        for (size_t i = 0; i < n; i += len) {
            std::complex<double> w(1.0, 0.0);
            for (size_t j = 0; j < len / 2; ++j) {
                const std::complex<double> u = data[i + j];
                const std::complex<double> v = data[i + j + len / 2] * w;
                data[i + j] = u + v;
                data[i + j + len / 2] = u - v;
                w *= wLen;
            }
        }
    }
}

} // namespace

const char* mathOpLabel(MathOp op) {
    switch (op) {
    case MathOp::Add: return "A+B";
    case MathOp::Subtract: return "A-B";
    case MathOp::Multiply: return "A*B";
    case MathOp::Divide: return "A/B";
    case MathOp::Off:
    default: return "OFF";
    }
}

std::string mathOpSubtitle(MathOp op) {
    switch (op) {
    case MathOp::Add: return "CH0 + CH1";
    case MathOp::Subtract: return "CH0 - CH1";
    case MathOp::Multiply: return "CH0 * CH1";
    case MathOp::Divide: return "CH0 / CH1";
    case MathOp::Off:
    default: return "Off";
    }
}

bool computeMathSamples(MathOp op, const std::vector<float>& a, const std::vector<float>& b,
                        std::vector<float>& out) {
    out.clear();
    if (op == MathOp::Off) {
        return false;
    }
    const size_t count = std::min(a.size(), b.size());
    if (count == 0) {
        return false;
    }
    out.resize(count);
    for (size_t i = 0; i < count; ++i) {
        const double x = a[i];
        const double y = b[i];
        double value = 0.0;
        switch (op) {
        case MathOp::Add: value = x + y; break;
        case MathOp::Subtract: value = x - y; break;
        case MathOp::Multiply: value = x * y; break;
        case MathOp::Divide:
            value = std::fabs(y) < 1e-6 ? 0.0 : x / y;
            value = std::clamp(value, -10.0, 10.0);
            break;
        case MathOp::Off: break;
        }
        out[i] = std::isfinite(value) ? static_cast<float>(value) : 0.0f;
    }
    return true;
}

SpectrumResult computeSpectrum(const Channel& channel, double sampleRate, double xMin, double xMax,
                               size_t maxFftSize) {
    SpectrumResult result;
    const auto& samples = channel.samples;
    if (samples.size() < 8 || !(sampleRate > 0.0) || !(xMax > xMin) || maxFftSize < kMinFftSize) {
        return result;
    }
    const double dataEnd = static_cast<double>(samples.size() - 1) / sampleRate;
    const double t0 = std::max(0.0, xMin);
    const double t1 = std::min(dataEnd, xMax);
    if (!(t1 > t0)) {
        return result;
    }
    const size_t first = std::clamp(static_cast<size_t>(std::ceil(t0 * sampleRate)), size_t{0},
                                    samples.size() - 1);
    const size_t last = std::clamp(static_cast<size_t>(std::floor(t1 * sampleRate)), size_t{0},
                                   samples.size() - 1);
    const size_t available = last >= first ? last - first + 1 : 0;
    if (available < 8) {
        return result;
    }

    size_t maxPow2 = 1;
    while (maxPow2 <= maxFftSize / 2) {
        maxPow2 <<= 1;
    }
    size_t n = 1;
    const size_t capped = std::min(available, maxPow2);
    while (n * 2 <= capped) {
        n *= 2;
    }
    // Ensure at least 256 points (zero-padded when the visible slice is short).
    const size_t fftSize = std::min(maxFftSize, std::max(n, kMinFftSize));
    const size_t used = std::min(available, fftSize);

    std::vector<double> window(fftSize, 0.0);
    double windowSum = 0.0;
    for (size_t i = 0; i < fftSize; ++i) {
        const double w = 0.5 - 0.5 * std::cos(kTwoPi * static_cast<double>(i) /
                                              static_cast<double>(fftSize - 1));
        window[i] = w;
        windowSum += w;
    }

    std::vector<std::complex<double>> bins(fftSize);
    for (size_t i = 0; i < fftSize; ++i) {
        const double value = i < used ? static_cast<double>(samples[first + i]) : 0.0;
        bins[i] = std::complex<double>(value * window[i], 0.0);
    }
    fftInPlace(bins);

    const size_t half = fftSize / 2;
    result.freqHz.resize(half + 1);
    result.dbv.resize(half + 1);
    result.resolutionHz = sampleRate / static_cast<double>(fftSize);
    for (size_t k = 0; k <= half; ++k) {
        const double magnitude = std::abs(bins[k]) / windowSum;
        double amplitude = magnitude;
        if (k > 0 && k < half) {
            amplitude *= 2.0;
        }
        const double rms = std::max(amplitude / std::sqrt(2.0), 1e-12);
        result.freqHz[k] = static_cast<float>(static_cast<double>(k) * result.resolutionHz);
        result.dbv[k] = static_cast<float>(20.0 * std::log10(rms));
    }
    result.valid = true;
    result.fftSize = fftSize;
    result.usedSamples = used;
    result.sampleRate = sampleRate;

    // Peak search with parabolic interpolation on the dB magnitude.
    size_t peakIndex = 1;
    double peakValue = -std::numeric_limits<double>::infinity();
    for (size_t k = 1; k < half; ++k) {
        if (result.dbv[k] > peakValue) {
            peakValue = result.dbv[k];
            peakIndex = k;
        }
    }
    double delta = 0.0;
    double interpolated = peakValue;
    if (peakIndex > 1 && peakIndex + 1 < half) {
        const double y0 = result.dbv[peakIndex - 1];
        const double y1 = result.dbv[peakIndex];
        const double y2 = result.dbv[peakIndex + 1];
        const double denominator = y0 - 2.0 * y1 + y2;
        if (std::fabs(denominator) > 1e-12) {
            delta = std::clamp(0.5 * (y0 - y2) / denominator, -0.5, 0.5);
            interpolated = y1 - 0.25 * (y0 - y2) * delta;
        }
    }
    result.peakFrequency = (static_cast<double>(peakIndex) + delta) * result.resolutionHz;
    result.peakDbv = interpolated;

    // Median bin level as a simple noise-floor indicator.
    std::vector<float> binsCopy(result.dbv.begin() + 1, result.dbv.begin() + static_cast<long>(half));
    if (!binsCopy.empty()) {
        const size_t mid = binsCopy.size() / 2;
        std::nth_element(binsCopy.begin(), binsCopy.begin() + static_cast<long>(mid), binsCopy.end());
        result.noiseFloorDbv = binsCopy[mid];
    }
    return result;
}

} // namespace sv
