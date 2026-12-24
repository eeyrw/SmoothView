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

enum class SpectrumWindow : uint8_t {
    Hann = 0,
    Hamming,
    Blackman,
    Rectangular,
};

/// Short display name, e.g. "Hann".
const char* spectrumWindowName(SpectrumWindow window);

struct SpectrumPeak {
    double frequencyHz = 0.0;
    double dbv = 0.0;
};

struct SpectrumResult {
    bool valid = false;
    size_t fftSize = 0;
    size_t usedSamples = 0;
    double sampleRate = 0.0;
    double resolutionHz = 0.0;        // bin spacing = sampleRate / fftSize
    double windowResolutionHz = 0.0;  // true window resolution = sampleRate / usedSamples
    double peakFrequency = 0.0;
    double peakDbv = 0.0;
    double noiseFloorDbv = 0.0;
    SpectrumWindow window = SpectrumWindow::Hann;
    std::vector<float> freqHz; // 0 .. Nyquist, size fftSize/2 + 1
    std::vector<float> dbv;    // dBV (RMS) per bin
    std::vector<SpectrumPeak> peaks; // strongest local maxima, strongest first
};

/// Computes a single-sided windowed FFT of the visible part of a channel.
/// All visible samples up to maxFftSize are used (FFTW3 builds use the largest
/// fast smooth length; the fallback uses power-of-two zero padding). The result
/// is normalised to dBV RMS and includes the strongest spectral peaks.
SpectrumResult computeSpectrum(const Channel& channel, double sampleRate, double xMin, double xMax,
                               size_t maxFftSize = 2'097'152,
                               SpectrumWindow window = SpectrumWindow::Hann);

/// Recomputes peak/noise-floor summaries after spectrum data was modified.
void summarizeSpectrum(SpectrumResult& spectrum);

/// Exponentially averages a fresh spectrum into `accumulated` using mean power.
/// Returns false (and leaves `accumulated` untouched) when the two spectra are
/// not compatible (different bin count, sample rate, window or resolution).
bool averageSpectrum(SpectrumResult& accumulated, const SpectrumResult& fresh,
                     double newWeight = 0.25);

} // namespace sv
