#include "smoothview/waveform/Analysis.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <limits>

#ifdef SMOOTHVIEW_HAVE_FFTW3
#include <fftw3.h>
#endif

namespace sv {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 2.0 * kPi;
constexpr size_t kMinFftSize = 256;
constexpr size_t kMaxStoredPeaks = 6;

#ifndef SMOOTHVIEW_HAVE_FFTW3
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
#endif

// Largest 5-smooth (2^a * 3^b * 5^c) length <= limit. FFTW handles these
// lengths with its fast mixed-radix codelets.
size_t largestSmoothFftSize(size_t limit) {
    size_t best = 1;
    for (size_t p5 = 1; p5 <= limit;) {
        for (size_t p35 = p5; p35 <= limit;) {
            size_t value = p35;
            while (value <= limit / 2) {
                value *= 2;
            }
            best = std::max(best, value);
            if (p35 > limit / 3) {
                break;
            }
            p35 *= 3;
        }
        if (p5 > limit / 5) {
            break;
        }
        p5 *= 5;
    }
    return best;
}

#ifndef SMOOTHVIEW_HAVE_FFTW3
size_t largestPowerOfTwo(size_t limit) {
    size_t value = 1;
    while (value <= limit / 2) {
        value *= 2;
    }
    return value;
}
#endif

float windowCoefficient(SpectrumWindow window, size_t i, size_t n) {
    if (window == SpectrumWindow::Rectangular || n <= 1) {
        return 1.0f;
    }
    const double x = kTwoPi * static_cast<double>(i) / static_cast<double>(n - 1);
    switch (window) {
    case SpectrumWindow::Hamming:
        return static_cast<float>(0.54 - 0.46 * std::cos(x));
    case SpectrumWindow::Blackman:
        return static_cast<float>(0.42 - 0.5 * std::cos(x) + 0.08 * std::cos(2.0 * x));
    case SpectrumWindow::Hann:
    default:
        return static_cast<float>(0.5 - 0.5 * std::cos(x));
    }
}

SpectrumPeak interpolatedPeak(const SpectrumResult& spectrum, size_t index) {
    const size_t half = spectrum.fftSize / 2;
    double delta = 0.0;
    double value = spectrum.dbv[index];
    if (index > 1 && index + 1 < half) {
        const double y0 = spectrum.dbv[index - 1];
        const double y1 = spectrum.dbv[index];
        const double y2 = spectrum.dbv[index + 1];
        const double denominator = y0 - 2.0 * y1 + y2;
        if (std::fabs(denominator) > 1e-12) {
            delta = std::clamp(0.5 * (y0 - y2) / denominator, -0.5, 0.5);
            value = y1 - 0.25 * (y0 - y2) * delta;
        }
    }
    SpectrumPeak peak;
    peak.frequencyHz =
        (static_cast<double>(index) + delta) * spectrum.resolutionHz;
    peak.dbv = value;
    return peak;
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

const char* spectrumWindowName(SpectrumWindow window) {
    switch (window) {
    case SpectrumWindow::Hamming: return "Hamming";
    case SpectrumWindow::Blackman: return "Blackman";
    case SpectrumWindow::Rectangular: return "Rect";
    case SpectrumWindow::Hann:
    default: return "Hann";
    }
}

void summarizeSpectrum(SpectrumResult& result) {
    if (!result.valid || result.fftSize < 4 || result.dbv.size() < 4) {
        return;
    }
    const size_t half = result.fftSize / 2;
    const size_t availableBins = std::min(half, result.dbv.size() - 1);

    size_t peakIndex = 1;
    double peakValue = -std::numeric_limits<double>::infinity();
    for (size_t k = 1; k <= availableBins; ++k) {
        if (result.dbv[k] > peakValue) {
            peakValue = result.dbv[k];
            peakIndex = k;
        }
    }
    const SpectrumPeak peak = interpolatedPeak(result, peakIndex);
    result.peakFrequency = peak.frequencyHz;
    result.peakDbv = peak.dbv;

    std::vector<float> binsCopy(result.dbv.begin() + 1,
                                result.dbv.begin() + static_cast<long>(availableBins) + 1);
    if (!binsCopy.empty()) {
        const size_t mid = binsCopy.size() / 2;
        std::nth_element(binsCopy.begin(), binsCopy.begin() + static_cast<long>(mid),
                         binsCopy.end());
        result.noiseFloorDbv = binsCopy[mid];
    }

    std::vector<SpectrumPeak> peaks;
    peaks.reserve(kMaxStoredPeaks + 1);
    for (size_t k = 2; k < availableBins; ++k) {
        const float value = result.dbv[k];
        if (value <= result.dbv[k - 1] || value < result.dbv[k + 1]) {
            continue;
        }
        const SpectrumPeak local = interpolatedPeak(result, k);
        if (peaks.size() < kMaxStoredPeaks) {
            peaks.push_back(local);
        } else {
            auto smallest = std::min_element(
                peaks.begin(), peaks.end(),
                [](const SpectrumPeak& a, const SpectrumPeak& b) { return a.dbv < b.dbv; });
            if (smallest != peaks.end() && local.dbv > smallest->dbv) {
                *smallest = local;
            }
        }
    }
    std::sort(peaks.begin(), peaks.end(),
              [](const SpectrumPeak& a, const SpectrumPeak& b) { return a.dbv > b.dbv; });
    // Suppress sidelobe maxima next to a stronger peak (window main-lobe width).
    const double minSeparation =
        result.resolutionHz * (result.window == SpectrumWindow::Rectangular ? 2.0 : 3.0);
    std::vector<SpectrumPeak> filtered;
    filtered.reserve(peaks.size());
    for (const SpectrumPeak& candidate : peaks) {
        bool tooClose = false;
        for (const SpectrumPeak& kept : filtered) {
            if (std::fabs(candidate.frequencyHz - kept.frequencyHz) < minSeparation) {
                tooClose = true;
                break;
            }
        }
        if (!tooClose) {
            filtered.push_back(candidate);
        }
    }
    result.peaks = std::move(filtered);
}

bool averageSpectrum(SpectrumResult& accumulated, const SpectrumResult& fresh,
                     double newWeight) {
    if (!accumulated.valid || !fresh.valid || accumulated.fftSize != fresh.fftSize ||
        accumulated.sampleRate != fresh.sampleRate || accumulated.window != fresh.window ||
        accumulated.dbv.size() != fresh.dbv.size()) {
        return false;
    }
    const double weight = std::clamp(newWeight, 0.0, 1.0);
    const double oldWeight = 1.0 - weight;
    for (size_t i = 0; i < accumulated.dbv.size(); ++i) {
        const double oldPower = std::pow(10.0, static_cast<double>(accumulated.dbv[i]) / 10.0);
        const double newPower = std::pow(10.0, static_cast<double>(fresh.dbv[i]) / 10.0);
        const double blended = std::max(oldWeight * oldPower + weight * newPower, 1e-24);
        accumulated.dbv[i] = static_cast<float>(10.0 * std::log10(blended));
    }
    accumulated.freqHz = fresh.freqHz;
    accumulated.usedSamples = fresh.usedSamples;
    accumulated.resolutionHz = fresh.resolutionHz;
    accumulated.windowResolutionHz = fresh.windowResolutionHz;
    summarizeSpectrum(accumulated);
    return true;
}

SpectrumResult computeSpectrum(const Channel& channel, double sampleRate, double xMin, double xMax,
                               size_t maxFftSize, SpectrumWindow window) {
    SpectrumResult result;
    result.window = window;
    const auto& samples = channel.samples;
    if (samples.size() < 8 || !(sampleRate > 0.0) || !(xMax > xMin) ||
        maxFftSize < kMinFftSize) {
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

    const size_t capped = std::min(available, maxFftSize);
#ifdef SMOOTHVIEW_HAVE_FFTW3
    const size_t fftSize = std::max(largestSmoothFftSize(capped), kMinFftSize);
#else
    const size_t fftSize = std::max(largestPowerOfTwo(capped), kMinFftSize);
#endif
    const size_t used = std::min(available, fftSize);
    const size_t half = fftSize / 2;

    std::vector<float> windowValues(fftSize, 0.0f);
    double windowSum = 0.0;
    for (size_t i = 0; i < fftSize; ++i) {
        const float w = windowCoefficient(window, i, fftSize);
        windowValues[i] = w;
        if (i < used) {
            windowSum += static_cast<double>(w);
        }
    }
    if (!(windowSum > 1e-12)) {
        windowSum = 1.0;
    }

    std::vector<float> magnitudes(half + 1, 0.0f);
#ifdef SMOOTHVIEW_HAVE_FFTW3
    std::vector<float> input(fftSize, 0.0f);
    for (size_t i = 0; i < used; ++i) {
        input[i] = static_cast<float>(samples[first + i]) * windowValues[i];
    }
    std::vector<fftwf_complex> output(half + 1);
    fftwf_plan plan =
        fftwf_plan_dft_r2c_1d(static_cast<int>(fftSize), input.data(), output.data(),
                              FFTW_ESTIMATE);
    if (!plan) {
        return result;
    }
    fftwf_execute(plan);
    fftwf_destroy_plan(plan);
    for (size_t k = 0; k <= half; ++k) {
        const double re = output[k][0];
        const double im = output[k][1];
        double amplitude = std::sqrt(re * re + im * im) / windowSum;
        if (k > 0 && k < half) {
            amplitude *= 2.0;
        }
        // DC (bin 0) is already an RMS/DC value; only AC components divide by
        // sqrt(2) when converting amplitude to RMS. Nyquist is likewise a
        // single-sided bin whose amplitude already represents the component.
        const double rms = std::max(k == 0 ? amplitude : amplitude / std::sqrt(2.0), 1e-12);
        magnitudes[k] = static_cast<float>(20.0 * std::log10(rms));
    }
#else
    std::vector<std::complex<double>> bins(fftSize);
    for (size_t i = 0; i < fftSize; ++i) {
        const double value =
            i < used ? static_cast<double>(samples[first + i]) * windowValues[i] : 0.0;
        bins[i] = std::complex<double>(value, 0.0);
    }
    fftInPlace(bins);
    for (size_t k = 0; k <= half; ++k) {
        double amplitude = std::abs(bins[k]) / windowSum;
        if (k > 0 && k < half) {
            amplitude *= 2.0;
        }
        const double rms = std::max(k == 0 ? amplitude : amplitude / std::sqrt(2.0), 1e-12);
        magnitudes[k] = static_cast<float>(20.0 * std::log10(rms));
    }
#endif

    result.valid = true;
    result.fftSize = fftSize;
    result.usedSamples = used;
    result.sampleRate = sampleRate;
    result.resolutionHz = sampleRate / static_cast<double>(fftSize);
    result.windowResolutionHz = sampleRate / static_cast<double>(used);
    result.freqHz.resize(half + 1);
    result.dbv.resize(half + 1);
    for (size_t k = 0; k <= half; ++k) {
        result.freqHz[k] = static_cast<float>(static_cast<double>(k) * result.resolutionHz);
        result.dbv[k] = magnitudes[k];
    }
    summarizeSpectrum(result);
    return result;
}

} // namespace sv
