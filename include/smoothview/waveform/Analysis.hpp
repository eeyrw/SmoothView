#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "smoothview/waveform/Waveform.hpp"

namespace sv {

enum class MathOp : uint8_t {
    Off = 0,
    Add,       // A + B
    Subtract,  // A - B
    Multiply,  // A * B
    Divide,    // A / B
};

/// Short operator name, e.g. "A+B".
const char* mathOpLabel(MathOp op);
/// Subtitle for the generated math channel, e.g. "CH0 + CH1".
std::string mathOpSubtitle(MathOp op);

/// Computes sample-wise math between channels A and B. Divide guards against
/// near-zero denominators and clamps the result to a finite +/-10 V range.
bool computeMathSamples(MathOp op, const std::vector<float>& a, const std::vector<float>& b,
                        std::vector<float>& out);

struct SpectrumResult {
    bool valid = false;
    size_t fftSize = 0;
    size_t usedSamples = 0;
    double sampleRate = 0.0;
    double resolutionHz = 0.0;
    double peakFrequency = 0.0;
    double peakDbv = 0.0;
    double noiseFloorDbv = 0.0;
    std::vector<float> freqHz; // 0 .. Nyquist, size fftSize/2 + 1
    std::vector<float> dbv;    // dBV (RMS) per bin
};

/// Computes a single-sided Hann-windowed FFT of the visible part of a channel.
/// Only samples inside [xMin, xMax] are considered; the largest power-of-two
/// block up to maxFftSize is used (at least 256 points, zero-padded if needed).
SpectrumResult computeSpectrum(const Channel& channel, double sampleRate, double xMin, double xMax,
                               size_t maxFftSize = 65536);

} // namespace sv
