#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "smoothview/core/Types.hpp"

namespace sv {

struct Channel {
    std::string name;
    std::string subtitle;
    Color color;
    bool enabled = true;

    /// Vertical display offset in volts. Sample data itself is stored without offset.
    double offset = 0.0;

    /// Hardware ADC input-range over-range indicators, following DSView's
    /// raw-code reference window [ref_min=10, ref_max=245]. Low raw codes are
    /// the positive/high rail; high raw codes are the negative/low rail.
    bool outOfRangeHigh = false;
    bool outOfRangeLow = false;
    /// Voltages corresponding to DSView's usable ADC window boundaries
    /// (raw=ref_min/ref_max) for this capture, when known from hardware.
    bool inputRangeKnown = false;
    float inputLimitHighVolts = 0.0f;
    float inputLimitLowVolts = 0.0f;

    /// Hardware FPGA measurement results from the DSO status block
    /// (`measure_valid` + per-channel min/max/cycle counters). Used by the
    /// closed-loop Auto state machine and diagnostics.
    bool hardwareValid = false;
    uint8_t hardwareMinRaw = 0;
    uint8_t hardwareMaxRaw = 0;
    uint8_t hardwareHighLevel = 0;
    uint8_t hardwareLowLevel = 0;
    bool hardwareLevelValid = false;
    bool hardwarePulseLevel = false;
    uint32_t hardwareCycleCount = 0;
    uint32_t hardwareCycleTotalSamples = 0;
    uint32_t hardwareCyclePulseSamples = 0;
    uint32_t hardwareCycleLowSamples = 0;
    double hardwarePeriodSeconds = 0.0;
    double hardwareCycles = 0.0;

    /// Sample values in volts.
    std::vector<float> samples;
};

struct Capture {
    uint64_t id = 0;
    std::string sourceName = "Capture";
    double sampleRate = 1.0;
    std::vector<Channel> channels;

    size_t sampleCount() const {
        size_t count = 0;
        for (const auto& channel : channels) {
            count = std::max(count, channel.samples.size());
        }
        return count;
    }

    /// Duration covered by the capture. N samples at sampleRate span N periods.
    double duration() const {
        const size_t n = sampleCount();
        if (n < 2 || sampleRate <= 0.0) {
            return 0.0;
        }
        return static_cast<double>(n) / sampleRate;
    }
};

struct Viewport {
    double xMin = -0.005;
    double xMax = 0.005;
    double yMin = -4.0;
    double yMax = 4.0;

    double spanX() const { return xMax - xMin; }
    double spanY() const { return yMax - yMin; }

    double voltageAtY(double y, const Rect& plot) const {
        if (plot.h <= 0.0f) {
            return 0.0;
        }
        const double t = (static_cast<double>(y) - plot.y) / plot.h;
        return yMax - t * spanY();
    }

    double timeAtX(double x, const Rect& plot) const {
        if (plot.w <= 0.0f) {
            return 0.0;
        }
        const double t = (static_cast<double>(x) - plot.x) / plot.w;
        return xMin + t * spanX();
    }

    double yForVoltage(double voltage, const Rect& plot) const {
        if (spanY() <= 0.0) {
            return plot.centerY();
        }
        return plot.y + (yMax - voltage) / spanY() * plot.h;
    }

    double xForTime(double time, const Rect& plot) const {
        if (spanX() <= 0.0) {
            return plot.centerX();
        }
        return plot.x + (time - xMin) / spanX() * plot.w;
    }
};

using TracePoint = Vec2;

struct TraceGeometry {
    /// Continuous mean / raw-sample polyline for smooth waveform trends.
    std::vector<Vec2> polyline;
    /// Independent vertical min→max segments, stored as consecutive endpoint
    /// pairs (x,minY, x,maxY). Dense columns are never connected into one
    /// polyline, avoiding diagonals, folds and apparent gaps between columns.
    std::vector<Vec2> envelopeSegments;
};

/// Builds a display geometry for one channel.
/// - Sparse data: individual samples as a continuous polyline.
/// - Dense data: a per-column mean polyline plus independent vertical min/max
///   envelope segments for columns with significant vertical excursion.
TraceGeometry buildTraceGeometry(const Channel& channel,
                                 const Viewport& viewport,
                                 const Rect& plot,
                                 double sampleRate,
                                 float clampMargin = 96.0f);

/// Converts a channel into a screen-space polyline (mean/raw trace only).
std::vector<TracePoint> buildTrace(const Channel& channel,
                                   const Viewport& viewport,
                                   const Rect& plot,
                                   double sampleRate,
                                   float clampMargin = 96.0f);

struct VerticalSpan {
    bool valid = false;
    float top = 0.0f;
    float bottom = 0.0f;
};

/// Screen-space vertical span occupied by a channel inside one pixel column
/// around `x`. Used for direct waveform picking.
VerticalSpan traceSpanAtX(const Channel& channel,
                          const Viewport& viewport,
                          const Rect& plot,
                          double sampleRate,
                          float x);

struct Measurements {
    bool valid = false;
    double minimum = 0.0;
    double maximum = 0.0;
    double vpp = 0.0;
    double mean = 0.0;
    double rms = 0.0;
    double frequency = 0.0;
};

/// Measures the visible part of a channel in signal volts. Display offset is
/// deliberately excluded: moving a trace is a view operation and must not
/// change Vpp, RMS, mean or frequency.
Measurements measureVisible(const Channel& channel,
                            double sampleRate,
                            double xMin,
                            double xMax);

} // namespace sv
