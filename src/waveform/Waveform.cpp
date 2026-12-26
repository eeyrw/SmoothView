#include "smoothview/waveform/Waveform.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace sv {
namespace {

// Dense mode switches from connected samples to peak-detect columns once a
// physical pixel spans more than this many samples.
constexpr double kPolylineSamplesPerPixel = 8.0;

inline float mapScreenY(double value, double offset, const Viewport& viewport,
                        const Rect& plot, float clampMargin) {
    const double y = viewport.yForVoltage(value + offset, plot);
    const double low = static_cast<double>(plot.y) - clampMargin;
    const double high = static_cast<double>(plot.bottom()) + clampMargin;
    return static_cast<float>(std::clamp(y, low, high));
}

} // namespace

void MinMaxTree::build(const std::vector<float>& samples) {
    data_ = samples.data();
    sampleCount_ = samples.size();
    blockCount_ = (sampleCount_ + kBlockSize - 1) / kBlockSize;
    leafBase_ = 1;
    while (leafBase_ < blockCount_) {
        leafBase_ <<= 1;
    }
    const float inf = std::numeric_limits<float>::infinity();
    treeMin_.assign(leafBase_ * 2, inf);
    treeMax_.assign(leafBase_ * 2, -inf);
    for (size_t block = 0; block < blockCount_; ++block) {
        const size_t begin = block * kBlockSize;
        const size_t end = std::min(sampleCount_, begin + kBlockSize);
        float minimum = inf;
        float maximum = -inf;
        for (size_t i = begin; i < end; ++i) {
            const float value = samples[i];
            minimum = std::min(minimum, value);
            maximum = std::max(maximum, value);
        }
        treeMin_[leafBase_ + block] = minimum;
        treeMax_[leafBase_ + block] = maximum;
    }
    for (size_t node = leafBase_ - 1; node > 0; --node) {
        treeMin_[node] = std::min(treeMin_[node * 2], treeMin_[node * 2 + 1]);
        treeMax_[node] = std::max(treeMax_[node * 2], treeMax_[node * 2 + 1]);
    }
}

void MinMaxTree::clear() {
    data_ = nullptr;
    sampleCount_ = 0;
    blockCount_ = 0;
    leafBase_ = 1;
    treeMin_.clear();
    treeMax_.clear();
}

bool MinMaxTree::validFor(const std::vector<float>& samples) const {
    return data_ == samples.data() && sampleCount_ == samples.size() && leafBase_ > 0;
}

void MinMaxTree::query(const std::vector<float>& samples, size_t begin, size_t endInclusive,
                       float& minimum, float& maximum) const {
    minimum = std::numeric_limits<float>::infinity();
    maximum = -std::numeric_limits<float>::infinity();
    if (samples.empty() || begin > endInclusive) {
        return;
    }
    endInclusive = std::min(endInclusive, samples.size() - 1);
    auto update = [&](float value) {
        minimum = std::min(minimum, value);
        maximum = std::max(maximum, value);
    };
    if (!validFor(samples)) {
        for (size_t i = begin; i <= endInclusive; ++i) {
            update(samples[i]);
        }
        return;
    }
    const size_t firstFullBlock = (begin + kBlockSize - 1) / kBlockSize;
    const size_t lastFullBlockExclusive = (endInclusive + 1) / kBlockSize;
    const size_t prefixEnd = std::min(endInclusive + 1, firstFullBlock * kBlockSize);
    for (size_t i = begin; i < prefixEnd; ++i) {
        update(samples[i]);
    }
    if (firstFullBlock < lastFullBlockExclusive) {
        size_t left = leafBase_ + firstFullBlock;
        size_t right = leafBase_ + lastFullBlockExclusive;
        while (left < right) {
            if (left & 1u) {
                minimum = std::min(minimum, treeMin_[left]);
                maximum = std::max(maximum, treeMax_[left]);
                ++left;
            }
            if (right & 1u) {
                --right;
                minimum = std::min(minimum, treeMin_[right]);
                maximum = std::max(maximum, treeMax_[right]);
            }
            left >>= 1;
            right >>= 1;
        }
    }
    const size_t suffixStart =
        std::max(prefixEnd, lastFullBlockExclusive * kBlockSize);
    for (size_t i = suffixStart; i <= endInclusive; ++i) {
        update(samples[i]);
    }
}

TraceGeometry buildTraceGeometry(const Channel& channel, const Viewport& viewport,
                                 const Rect& plot, double sampleRate, float clampMargin,
                                 float pixelScale, const MinMaxTree* minMaxCache) {
    TraceGeometry geometry;
    const auto& samples = channel.samples;
    const size_t n = samples.size();
    if (n < 2 || plot.w <= 0.0f || plot.h <= 0.0f || sampleRate <= 0.0 ||
        viewport.spanX() <= 0.0 || viewport.spanY() <= 0.0) {
        return geometry;
    }
    pixelScale = std::max(0.25f, pixelScale);

    const double dataEnd = static_cast<double>(n - 1) / sampleRate;
    const double visibleT0 = std::max(0.0, viewport.xMin);
    const double visibleT1 = std::min(dataEnd, viewport.xMax);
    if (visibleT1 < visibleT0) {
        return geometry;
    }

    const long long firstSample =
        std::clamp(static_cast<long long>(std::floor(visibleT0 * sampleRate)), 0LL,
                   static_cast<long long>(n - 1));
    const long long lastSample = std::clamp(
        static_cast<long long>(std::ceil(visibleT1 * sampleRate)), 0LL,
        static_cast<long long>(n - 1));
    if (lastSample <= firstSample) {
        return geometry;
    }

    const int columns = std::max(1, static_cast<int>(std::ceil(
                                       static_cast<double>(plot.w) * pixelScale)));
    const double samplesPerPixel =
        static_cast<double>(lastSample - firstSample + 1) / static_cast<double>(columns);

    auto mapX = [&](double time) {
        return static_cast<float>(viewport.xForTime(time, plot));
    };
    auto mapY = [&](double value) {
        return mapScreenY(value, channel.offset, viewport, plot, clampMargin);
    };

    if (samplesPerPixel <= kPolylineSamplesPerPixel) {
        geometry.polyline.reserve(static_cast<size_t>(lastSample - firstSample + 1));
        for (long long i = firstSample; i <= lastSample; ++i) {
            geometry.polyline.push_back(
                {mapX(static_cast<double>(i) / sampleRate),
                 mapY(samples[static_cast<size_t>(i)])});
        }
        return geometry;
    }

    const double span = viewport.spanX();
    int firstColumn = static_cast<int>(
        std::floor((visibleT0 - viewport.xMin) / span * static_cast<double>(columns)));
    int lastColumn = static_cast<int>(
        std::ceil((visibleT1 - viewport.xMin) / span * static_cast<double>(columns))) - 1;
    firstColumn = std::clamp(firstColumn, 0, columns - 1);
    lastColumn = std::clamp(lastColumn, firstColumn, columns - 1);
    geometry.envelopeColumnWidth = plot.w / static_cast<float>(columns);
    geometry.envelopeSegments.reserve(
        static_cast<size_t>(lastColumn - firstColumn + 1) * 2);
    const float minBarHeight = 1.0f / pixelScale;

    for (int column = firstColumn; column <= lastColumn; ++column) {
        const double time0 =
            viewport.xMin + static_cast<double>(column) / columns * span;
        const double time1 =
            viewport.xMin + static_cast<double>(column + 1) / columns * span;
        long long start = std::clamp(
            static_cast<long long>(std::floor(time0 * sampleRate)), 0LL,
            static_cast<long long>(n - 1));
        long long end = std::clamp(
            static_cast<long long>(std::floor(time1 * sampleRate)), 0LL,
            static_cast<long long>(n - 1));
        if (end < start) {
            // Adjacent column boundary rounding can only produce an empty
            // column outside the data region; keep the sample overlap at least.
            end = start;
        }
        // Adjacent columns both include floor(timeBoundary*rate), matching the
        // 1-sample overlap used by oscilloscope peak-detect implementations so
        // single-sample edges never fall between columns.
        if (column == columns - 1) {
            end = std::min(static_cast<long long>(n - 1), end + 1);
        }

        float minimum = std::numeric_limits<float>::infinity();
        float maximum = -std::numeric_limits<float>::infinity();
        if (minMaxCache) {
            minMaxCache->query(samples, static_cast<size_t>(start),
                               static_cast<size_t>(end), minimum, maximum);
        } else {
            for (long long i = start; i <= end; ++i) {
                const float value = samples[static_cast<size_t>(i)];
                minimum = std::min(minimum, value);
                maximum = std::max(maximum, value);
            }
        }
        if (!std::isfinite(minimum) || !std::isfinite(maximum)) {
            continue;
        }

        const float x = static_cast<float>(
            plot.x + (static_cast<double>(column) + 0.5) / columns * plot.w);
        float highY = mapY(maximum);
        float lowY = mapY(minimum);
        if (highY > lowY) {
            std::swap(highY, lowY);
        }
        if (lowY - highY < minBarHeight) {
            const float center = (lowY + highY) * 0.5f;
            highY = center - minBarHeight * 0.5f;
            lowY = center + minBarHeight * 0.5f;
        }
        geometry.envelopeSegments.push_back({x, highY});
        geometry.envelopeSegments.push_back({x, lowY});
    }

    return geometry;
}

std::vector<TracePoint> buildTrace(const Channel& channel, const Viewport& viewport,
                                   const Rect& plot, double sampleRate, float clampMargin) {
    return buildTraceGeometry(channel, viewport, plot, sampleRate, clampMargin).polyline;
}

VerticalSpan traceSpanAtX(const Channel& channel, const Viewport& viewport,
                          const Rect& plot, double sampleRate, float x) {
    VerticalSpan span;
    const auto& samples = channel.samples;
    const size_t n = samples.size();
    if (n == 0 || plot.w <= 0.0f || plot.h <= 0.0f || sampleRate <= 0.0 ||
        viewport.spanX() <= 0.0 || viewport.spanY() <= 0.0 || x < plot.x ||
        x > plot.right()) {
        return span;
    }

    const double halfPixelTime = viewport.spanX() / plot.w * 0.5;
    const double centerTime = viewport.timeAtX(x, plot);
    const double time0 = centerTime - halfPixelTime;
    const double time1 = centerTime + halfPixelTime;
    const double dataEnd = static_cast<double>(n - 1) / sampleRate;
    if (time1 < 0.0 || time0 > dataEnd) {
        return span;
    }

    long long start = static_cast<long long>(std::floor(std::max(0.0, time0) * sampleRate));
    long long end = static_cast<long long>(std::floor(std::min(dataEnd, time1) * sampleRate));
    start = std::clamp(start, 0LL, static_cast<long long>(n - 1));
    end = std::clamp(end, 0LL, static_cast<long long>(n - 1));

    if (end < start) {
        // Zoomed in beyond one sample per pixel: pick the nearest sample.
        const long long nearest = std::clamp(
            static_cast<long long>(std::llround(centerTime * sampleRate)), 0LL,
            static_cast<long long>(n - 1));
        start = end = nearest;
    }

    float minimum = std::numeric_limits<float>::infinity();
    float maximum = -std::numeric_limits<float>::infinity();
    for (long long i = start; i <= end; ++i) {
        const float value = samples[static_cast<size_t>(i)];
        minimum = std::min(minimum, value);
        maximum = std::max(maximum, value);
    }
    if (!std::isfinite(minimum) || !std::isfinite(maximum)) {
        return span;
    }

    const double yTop = viewport.yForVoltage(static_cast<double>(maximum) + channel.offset, plot);
    const double yBottom = viewport.yForVoltage(static_cast<double>(minimum) + channel.offset, plot);
    span.valid = true;
    span.top = static_cast<float>(yTop);
    span.bottom = static_cast<float>(yBottom);
    return span;
}

Measurements measureVisible(const Channel& channel, double sampleRate, double xMin, double xMax) {
    Measurements result;
    const auto& samples = channel.samples;
    const size_t n = samples.size();
    if (n < 4 || sampleRate <= 0.0) {
        return result;
    }

    const double dataEnd = static_cast<double>(n - 1) / sampleRate;
    const double t0 = std::max(0.0, xMin);
    const double t1 = std::min(dataEnd, xMax);
    if (t1 <= t0) {
        return result;
    }

    long long first = static_cast<long long>(std::ceil(t0 * sampleRate));
    long long last = static_cast<long long>(std::floor(t1 * sampleRate));
    first = std::clamp(first, 0LL, static_cast<long long>(n - 1));
    last = std::clamp(last, 0LL, static_cast<long long>(n - 1));
    if (last - first < 3) {
        return result;
    }

    double rawMin = std::numeric_limits<double>::infinity();
    double rawMax = -std::numeric_limits<double>::infinity();
    double sum = 0.0;
    double sumSquares = 0.0;
    for (long long i = first; i <= last; ++i) {
        const double value = static_cast<double>(samples[static_cast<size_t>(i)]);
        rawMin = std::min(rawMin, value);
        rawMax = std::max(rawMax, value);
        sum += value;
        sumSquares += value * value;
    }
    const double count = static_cast<double>(last - first + 1);
    const double rawMean = sum / count;

    result.valid = true;
    result.minimum = rawMin;
    result.maximum = rawMax;
    result.vpp = rawMax - rawMin;
    result.mean = rawMean;
    result.rms = std::sqrt(sumSquares / count);

    // Frequency estimation: count hysteresis-qualified rising crossings of the
    // mid level and average the period between the first and last crossing.
    if (rawMax - rawMin > 1e-9) {
        const double mid = (rawMin + rawMax) * 0.5;
        const double hysteresis = (rawMax - rawMin) * 0.12;
        int state = samples[static_cast<size_t>(first)] >= mid ? 1 : 0;
        long long lastBelow = first;
        double firstCrossing = 0.0;
        double lastCrossing = 0.0;
        int crossings = 0;

        for (long long i = first + 1; i <= last; ++i) {
            const double value = static_cast<double>(samples[static_cast<size_t>(i)]);
            if (state == 0) {
                if (value > mid + hysteresis) {
                    const double a = static_cast<double>(samples[static_cast<size_t>(lastBelow)]);
                    double fraction = 0.0;
                    if (value > a) {
                        fraction = std::clamp((mid - a) / (value - a), 0.0, 1.0);
                    }
                    const double crossing =
                        static_cast<double>(lastBelow) + fraction * static_cast<double>(i - lastBelow);
                    if (crossings == 0) {
                        firstCrossing = crossing;
                    }
                    lastCrossing = crossing;
                    ++crossings;
                    state = 1;
                } else if (value < mid) {
                    lastBelow = i;
                }
            } else if (value < mid - hysteresis) {
                state = 0;
                lastBelow = i;
            }
        }

        if (crossings >= 2 && lastCrossing > firstCrossing) {
            const double averagePeriod =
                (lastCrossing - firstCrossing) / static_cast<double>(crossings - 1);
            if (averagePeriod > 0.0) {
                result.frequency = sampleRate / averagePeriod;
            }
        }
    }

    return result;
}

} // namespace sv
