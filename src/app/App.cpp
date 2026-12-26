#include "app/App.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

#include "app/Theme.hpp"

namespace sv {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 2.0f * kPi;

float readableFontSize(float size) {
    if (size <= 0.0f) {
        return size;
    }
    if (size < 8.5f) {
        return size + 1.4f;
    }
    if (size < 10.5f) {
        return size + 1.5f;
    }
    if (size < 12.0f) {
        return size + 1.3f;
    }
    if (size < 14.0f) {
        return size + 1.0f;
    }
    return size;
}

constexpr uint64_t kAutoTimebaseDebounceNs = 80'000'000ULL;
// Zooming in keeps surrounding context around the visible window so the
// overview minimap still has a smaller, draggable viewport after a smart
// timebase recapture. Zooming out captures only the visible span: extra
// context on a long window would multiply the real hardware acquisition time.
constexpr double kAutoTimebaseContextFactor = 2.0;

struct AutoTimebasePlan {
    uint64_t sampleRateHz = 1'000'000;
    uint64_t samplesPerChannel = 8192;
};

bool isSupportedSampleRate(uint64_t rate) {
    for (uint64_t candidate : kCaptureSampleRateChoicesHz) {
        if (candidate == rate) {
            return true;
        }
    }
    return false;
}

uint64_t autoTimebaseMaxSamples(uint8_t channelMask) {
    return (channelMask == 0x01 || channelMask == 0x02)
               ? kCaptureSingleMaxSamplesPerChannel
               : kCaptureMaxSamplesPerChannel;
}

uint64_t autoTimebaseMaxRate(uint8_t channelMask) {
    return (channelMask == 0x01 || channelMask == 0x02) ? 200'000'000ULL
                                                         : 100'000'000ULL;
}

AutoTimebasePlan planAutoTimebase(double durationSeconds, uint8_t channelMask) {
    AutoTimebasePlan plan;
    const double duration =
        std::clamp(durationSeconds, 1e-9, kCaptureMaxSnapshotDurationSeconds);
    const uint64_t maxRate = autoTimebaseMaxRate(channelMask);
    const uint64_t sampleLimit = autoTimebaseMaxSamples(channelMask);
    // Highest supported sample rate whose record still fits in hardware memory.
    // A tiny tolerance avoids dropping a rate step for a sub-1024-sample
    // alignment difference (for example 100 MSa/s × 10 ms = 1,000,000 pts).
    const double maxSamples = static_cast<double>(sampleLimit) * 1.001;
    plan.sampleRateHz = kCaptureSampleRateChoicesHz[0];
    for (uint64_t rate : kCaptureSampleRateChoicesHz) {
        if (rate > maxRate) {
            break;
        }
        if (static_cast<double>(rate) * duration <= maxSamples) {
            plan.sampleRateHz = rate;
        } else {
            break;
        }
    }
    const double rawSamples = static_cast<double>(plan.sampleRateHz) * duration;
    uint64_t samples =
        static_cast<uint64_t>(std::ceil(rawSamples / 1024.0)) * 1024ULL;
    samples = std::clamp<uint64_t>(samples, 1024ULL, sampleLimit);
    plan.samplesPerChannel = samples;
    return plan;
}

struct AxisTicks {
    double majorStep = 1.0;
    double minorStep = 0.2;
    std::vector<double> major;
    std::vector<double> minor;
};

double niceStep(double raw) {
    if (!(raw > 0.0) || !std::isfinite(raw)) {
        return 1.0;
    }
    const double exponent = std::floor(std::log10(raw));
    const double base = raw / std::pow(10.0, exponent);
    double nice = 10.0;
    if (base < 1.5) {
        nice = 1.0;
    } else if (base < 3.5) {
        nice = 2.0;
    } else if (base < 7.5) {
        nice = 5.0;
    }
    return nice * std::pow(10.0, exponent);
}

double niceCeil(double raw) {
    if (!(raw > 0.0) || !std::isfinite(raw)) {
        return 1.0;
    }
    const double exponent = std::floor(std::log10(raw));
    const double base = raw / std::pow(10.0, exponent);
    double nice = 10.0;
    if (base <= 1.0 + 1e-9) {
        nice = 1.0;
    } else if (base <= 2.0 + 1e-9) {
        nice = 2.0;
    } else if (base <= 5.0 + 1e-9) {
        nice = 5.0;
    }
    return nice * std::pow(10.0, exponent);
}

double niceFloor(double raw) {
    if (!(raw > 0.0) || !std::isfinite(raw)) {
        return 1.0;
    }
    const double exponent = std::floor(std::log10(raw) + 1e-9);
    const double base = raw / std::pow(10.0, exponent);
    double nice = 1.0;
    if (base >= 5.0 - 1e-9) {
        nice = 5.0;
    } else if (base >= 2.0 - 1e-9) {
        nice = 2.0;
    }
    return nice * std::pow(10.0, exponent);
}

std::string formatFixedVoltage(double value, int decimals, bool showSign) {
    const double threshold = 0.5 * std::pow(10.0, -decimals);
    const double cleaned = std::fabs(value) < threshold ? 0.0 : value;
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%.*f", std::clamp(decimals, 0, 9), cleaned);
    std::string number = buffer;
    if (cleaned == 0.0) {
        number = "0";
        if (decimals > 0) {
            number += ".";
            number.append(static_cast<size_t>(decimals), '0');
        }
    }
    if (showSign && cleaned > 0.0) {
        number.insert(number.begin(), '+');
    }
    return number + " V";
}

int decimalsForStep(double step);

std::string formatDbValue(double db, int decimals = 1, bool showSign = true) {
    if (!std::isfinite(db)) {
        return "\xE2\x80\x94";
    }
    const double threshold = 0.5 * std::pow(10.0, -decimals);
    const double cleaned = std::fabs(db) < threshold ? 0.0 : db;
    char buffer[64];
    if (showSign && cleaned > 0.0) {
        std::snprintf(buffer, sizeof(buffer), "+%.*f dBV", decimals, cleaned);
    } else {
        std::snprintf(buffer, sizeof(buffer), "%.*f dBV", decimals, cleaned);
    }
    return buffer;
}

std::string formatFrequencyTick(double value, double step, double maxAbs) {
    double scale = 1.0;
    const char* unit = "Hz";
    const double magnitude = std::max(std::fabs(maxAbs), 1e-300);
    if (magnitude >= 1e6) {
        scale = 1e6;
        unit = "MHz";
    } else if (magnitude >= 1e3) {
        scale = 1e3;
        unit = "kHz";
    }
    const int decimals = std::clamp(decimalsForStep(step / scale), 0, 4);
    const double scaled = std::fabs(value) < step * 1e-6 ? 0.0 : value / scale;
    char buffer[80];
    std::snprintf(buffer, sizeof(buffer), "%.*f %s", decimals, scaled, unit);
    return buffer;
}

std::string formatDbTick(double value, double step) {
    const int decimals = std::clamp(decimalsForStep(step), 0, 2);
    const double cleaned = std::fabs(value) < step * 1e-6 ? 0.0 : value;
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%.*f dBV", decimals, cleaned);
    return buffer;
}

int decimalsForStep(double step) {
    if (!(step > 0.0)) {
        return 0;
    }
    return std::clamp(static_cast<int>(std::ceil(-std::log10(step) - 1e-9)), 0, 6);
}

AxisTicks makeTicks(double minimum, double maximum, int targetCount) {
    AxisTicks ticks;
    if (!(maximum > minimum) || targetCount <= 0) {
        return ticks;
    }
    const double span = maximum - minimum;
    ticks.majorStep = niceStep(span / static_cast<double>(targetCount));
    const double exponent = std::floor(std::log10(ticks.majorStep) + 1e-9);
    const double mantissa = ticks.majorStep / std::pow(10.0, exponent);
    const int subdivisions = std::abs(mantissa - 2.0) < 0.05 ? 4 : 5;
    ticks.minorStep = ticks.majorStep / static_cast<double>(subdivisions);

    const long long firstMajor =
        static_cast<long long>(std::ceil(minimum / ticks.majorStep - 1e-9));
    const long long lastMajor =
        static_cast<long long>(std::floor(maximum / ticks.majorStep + 1e-9));
    for (long long k = firstMajor; k <= lastMajor && ticks.major.size() < 96; ++k) {
        ticks.major.push_back(static_cast<double>(k) * ticks.majorStep);
    }

    const long long firstMinor =
        static_cast<long long>(std::ceil(minimum / ticks.minorStep - 1e-9));
    const long long lastMinor =
        static_cast<long long>(std::floor(maximum / ticks.minorStep + 1e-9));
    if (lastMinor - firstMinor > 1200) {
        return ticks;
    }
    for (long long k = firstMinor; k <= lastMinor && ticks.minor.size() < 512; ++k) {
        const double value = static_cast<double>(k) * ticks.minorStep;
        const double ratio = value / ticks.majorStep;
        if (std::abs(ratio - std::round(ratio)) < 1e-6) {
            continue;
        }
        ticks.minor.push_back(value);
    }
    return ticks;
}

std::string formatTickValue(double value, double step, double maxAbs, bool timeAxis) {
    std::string prefix;
    double scale = 1.0;
    const double magnitude = std::max(std::fabs(maxAbs), 1e-300);

    if (timeAxis) {
        if (magnitude >= 1.0) {
            prefix.clear();
            scale = 1.0;
        } else if (magnitude >= 1e-3) {
            prefix = "m";
            scale = 1e-3;
        } else if (magnitude >= 1e-6) {
            prefix = "\xC2\xB5";
            scale = 1e-6;
        } else {
            prefix = "n";
            scale = 1e-9;
        }
    } else {
        if (magnitude >= 1.0) {
            prefix.clear();
            scale = 1.0;
        } else if (magnitude >= 1e-3) {
            prefix = "m";
            scale = 1e-3;
        } else {
            prefix = "\xC2\xB5";
            scale = 1e-6;
        }
    }

    const double scaledStep = step / scale;
    const int decimals = std::clamp(std::max(timeAxis ? 0 : 1, decimalsForStep(scaledStep)), 0, 6);
    const double scaledValue = std::fabs(value) < step * 1e-6 ? 0.0 : value / scale;
    char buffer[80];
    std::snprintf(buffer, sizeof(buffer), "%.*f %s%s", decimals, scaledValue, prefix.c_str(),
                  timeAxis ? "s" : "V");
    return buffer;
}

struct VoltageTickFormat {
    const char* prefix = "";
    const char* unit = "V";
    double scale = 1.0;
};

VoltageTickFormat voltageTickFormat(double maxAbs) {
    VoltageTickFormat format;
    const double magnitude = std::max(std::fabs(maxAbs), 1e-300);
    if (magnitude >= 1.0) {
        format.prefix = "";
        format.unit = "V";
        format.scale = 1.0;
    } else if (magnitude >= 1e-3) {
        format.prefix = "m";
        format.unit = "mV";
        format.scale = 1e-3;
    } else {
        format.prefix = "\xC2\xB5";
        format.unit = "\xC2\xB5V";
        format.scale = 1e-6;
    }
    return format;
}

std::string formatChannelTickValue(double value, double step, double maxAbs) {
    const VoltageTickFormat format = voltageTickFormat(maxAbs);
    const double scaledStep = step / format.scale;
    const int decimals = std::clamp(std::max(1, decimalsForStep(scaledStep)), 0, 6);
    const double scaledValue =
        std::fabs(value) < step * 1e-6 ? 0.0 : value / format.scale;
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%.*f", decimals, scaledValue);
    return buffer;
}

std::string formatCount(size_t count) {
    char buffer[64];
    if (count >= 1'000'000) {
        std::snprintf(buffer, sizeof(buffer), "%.2f Mpts", static_cast<double>(count) / 1e6);
    } else if (count >= 1'000) {
        std::snprintf(buffer, sizeof(buffer), "%.0f kpts", static_cast<double>(count) / 1e3);
    } else {
        std::snprintf(buffer, sizeof(buffer), "%zu pts", count);
    }
    return buffer;
}

Color alpha(Color c, float a) { return c.withAlpha(a); }

std::string formatHardwareInputRange(uint16_t vdivMv) {
    // Hardware vdiv spans 10 vertical divisions full-scale, i.e. +/-5*vdiv.
    const double halfRange = static_cast<double>(vdivMv) / 200.0;
    char buffer[40];
    if (halfRange >= 1.0) {
        std::snprintf(buffer, sizeof(buffer), "INPUT \xC2\xB1%.2f V", halfRange);
    } else {
        std::snprintf(buffer, sizeof(buffer), "INPUT \xC2\xB1%.0f mV", halfRange * 1000.0);
    }
    return buffer;
}

} // namespace

App::App(RenderBackend& backend, SDL_Window* window, AppOptions options)
    : backend_(backend), window_(window), options_(std::move(options)) {
    captureSource_ = options_.captureSource;
    if (!captureSource_) {
        throw std::runtime_error("SmoothView requires a capture source");
    }
    request_ = options_.captureRequest;
    if (request_.vdivMv == 0) {
        request_.vdivMv = 1000;
    }
    for (ChannelSettings& channel : request_.channels) {
        if (channel.vdivMv == 0) {
            channel.vdivMv = request_.vdivMv;
        }
    }
    capture_ = options_.initialCapture;
    if (!capture_) {
        std::string error;
        capture_ = captureSource_->acquire(request_, &error);
        if (!capture_) {
            throw std::runtime_error("Initial capture failed: " +
                                     (error.empty() ? std::string("unknown error") : error));
        }
    }
    startCaptureWorker();
    running_ = !options_.startPaused;
    selected_ = capture_ && !capture_->channels.empty() ? 0 : -1;
    view_ = defaultView();
    lastAutoTimebaseSpanX_ = view_.spanX();
    statsDirty_ = true;
    spectrumDirty_ = true;
    fftAutoView_ = true;

    cursors_[static_cast<int>(CursorKind::Default)] =
        SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_DEFAULT);
    cursors_[static_cast<int>(CursorKind::Pointer)] =
        SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_POINTER);
    cursors_[static_cast<int>(CursorKind::Grab)] =
        SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_MOVE);
    cursors_[static_cast<int>(CursorKind::NSResize)] =
        SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_NS_RESIZE);
    cursors_[static_cast<int>(CursorKind::EWResize)] =
        SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_EW_RESIZE);
    cursors_[static_cast<int>(CursorKind::Crosshair)] =
        SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_CROSSHAIR);
    cursorKind_ = CursorKind::Default;
    if (cursors_[0]) {
        SDL_SetCursor(cursors_[0]);
    }
}

App::~App() {
    stopCaptureWorker();
    for (SDL_Cursor*& cursor : cursors_) {
        if (cursor) {
            SDL_DestroyCursor(cursor);
            cursor = nullptr;
        }
    }
}

AppDebugState App::debugState() const {
    AppDebugState state;
    state.view = view_;
    state.selected = selected_;
    state.hoveredChannel = hoveredChannel_;
    state.dragging = dragMode_ != DragMode::None;
    state.running = running_;
    state.captureId = capture_ ? capture_->id : 0;
    state.sampleRate = capture_ ? capture_->sampleRate : 0.0;
    state.captureDuration = capture_ ? capture_->duration() : 0.0;
    state.captureSamples = capture_ ? capture_->sampleCount() : 0;
    if (capture_) {
        state.channelOffsets.reserve(capture_->channels.size());
        state.channelEnabled.reserve(capture_->channels.size());
        state.channelNames.reserve(capture_->channels.size());
        state.channelOutOfRangeHigh.reserve(capture_->channels.size());
        state.channelOutOfRangeLow.reserve(capture_->channels.size());
        for (const Channel& channel : capture_->channels) {
            state.channelOffsets.push_back(channel.offset);
            state.channelEnabled.push_back(channel.enabled);
            state.channelNames.push_back(channel.name);
            state.channelOutOfRangeHigh.push_back(channel.outOfRangeHigh);
            state.channelOutOfRangeLow.push_back(channel.outOfRangeLow);
        }
        state.channelMeasurements = channelMeasurements_;
    }
    state.plot = hasLayout_ ? lastLayout_.plot : computeLayout().plot;
    const Layout layout = hasLayout_ ? lastLayout_ : computeLayout();
    const std::vector<int> rulers = rulerChannelIndices();
    state.rulerRects.reserve(rulers.size());
    state.rulerCenterVoltages.reserve(rulers.size());
    for (size_t i = 0; i < rulers.size(); ++i) {
        state.rulerRects.push_back(rulerColumnRect(layout, i, rulers.size()));
        const Channel& channel =
            capture_->channels[static_cast<size_t>(rulers[i])];
        state.rulerCenterVoltages.push_back(
            view_.voltageAtY(layout.plot.centerY(), layout.plot) - channel.offset);
    }
    state.shiftDown = shiftDown_;
    state.ctrlDown = ctrlDown_;
    state.request = request_;
    state.mathOp = mathOpLabel(mathOp_);
    state.fftMode = plotMode_ == PlotMode::Fft;
    state.fftView = fftView_;
    state.spectrumValid = spectrum_.valid;
    state.peakFrequency = spectrum_.peakFrequency;
    state.peakDbv = spectrum_.peakDbv;
    state.fftWindow = spectrumWindowName(fftWindow_);
    state.fftAverage = fftAverage_;
    state.fftSize = spectrum_.fftSize;
    state.triggerWaiting = triggerWaiting_;
    state.sourceError = sourceError_;
    state.autoActive = autoActive_;
    state.autoHorizontal = autoHorizontal_;
    state.autoVertical = autoVertical_;
    state.autoSteps = static_cast<int>(autoStepCount_);
    state.triggerChannel = triggerChannelIndex();
    state.triggerDragActive =
        dragMode_ == DragMode::TriggerLevel || dragMode_ == DragMode::TriggerPosition;
    return state;
}

int App::run() {
    const uint64_t started = SDL_GetTicksNS();
    startNs_ = started;
    previousFrameNs_ = started;
    nextAcquireNs_ = started + 30'000'000ULL;
    lastAcquireNs_ = started;

    const bool screenshotMode = !options_.screenshotPath.empty();
    const bool realtimeScreenshot = screenshotMode && options_.screenshotDelayMs > 0;
    const uint64_t screenshotDelayNs =
        static_cast<uint64_t>(std::max(0, options_.screenshotDelayMs)) * 1'000'000ULL;
    const int wantedFrames = std::max(1, options_.screenshotFrames + 1);

    while (!quit_) {
        for (const ScheduledInput& input : options_.scheduledInputs) {
            if (input.frame == frameCounter_) {
                SDL_Event copy = input.event;
                SDL_PushEvent(&copy);
            }
        }

        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            handleEvent(event);
        }
        if (quit_) {
            break;
        }

        const uint64_t frameStart = SDL_GetTicksNS();
        update(frameStart);
        drawFrame(frameStart);
        ++frameCounter_;

        if (screenshotMode && !screenshotTaken_ && frameCounter_ >= wantedFrames &&
            (!realtimeScreenshot || frameStart - started >= screenshotDelayNs)) {
            std::string error;
            if (!backend_.saveScreenshot(options_.screenshotPath, &error)) {
                SDL_Log("SmoothView: screenshot failed: %s", error.c_str());
                backend_.endFrame();
                return 1;
            }
            screenshotTaken_ = true;
            quit_ = true;
        }

        backend_.endFrame();

        if (!screenshotMode || realtimeScreenshot) {
            const uint64_t afterPresent = SDL_GetTicksNS();
            const double interval = static_cast<double>(frameStart - previousFrameNs_) / 1e9;
            if (interval > 1e-5 && interval < 0.5) {
                fps_ = fps_ * 0.9 + 0.1 / interval;
            }
            constexpr uint64_t kTargetFrameNs = 16'000'000ULL;
            const uint64_t elapsed = afterPresent - frameStart;
            if (elapsed < kTargetFrameNs) {
                SDL_DelayNS(kTargetFrameNs - elapsed);
            }
        }
        previousFrameNs_ = frameStart;
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Layout
// ---------------------------------------------------------------------------

std::vector<int> App::rulerChannelIndices() const {
    std::vector<int> indices;
    if (!capture_) {
        return indices;
    }
    for (int i = 0; i < static_cast<int>(capture_->channels.size()); ++i) {
        if (capture_->channels[static_cast<size_t>(i)].enabled) {
            indices.push_back(i);
        }
    }
    return indices;
}

Rect App::rulerColumnRect(const Layout& layout, size_t rulerIndex, size_t rulerCount) const {
    const float count = static_cast<float>(std::max<size_t>(1, rulerCount));
    const float width = layout.yAxis.w / count;
    return {layout.yAxis.x + static_cast<float>(rulerIndex) * width, layout.yAxis.y, width,
            layout.yAxis.h};
}

int App::rulerChannelAt(const Layout& layout, Vec2 point) const {
    if (!capture_ || plotMode_ != PlotMode::Time || !layout.yAxis.contains(point)) {
        return -1;
    }
    const std::vector<int> rulers = rulerChannelIndices();
    if (rulers.empty()) {
        return -1;
    }
    const float width = layout.yAxis.w / static_cast<float>(rulers.size());
    if (!(width > 0.0f)) {
        return -1;
    }
    const int column = static_cast<int>((point.x - layout.yAxis.x) / width);
    if (column < 0 || static_cast<size_t>(column) >= rulers.size()) {
        return -1;
    }
    return rulers[static_cast<size_t>(column)];
}

App::Layout App::computeLayout() const {
    Layout layout;
    SDL_GetWindowSize(window_, &layout.windowW, &layout.windowH);
    const float w = static_cast<float>(std::max(1, layout.windowW));
    const float h = static_cast<float>(std::max(1, layout.windowH));

    layout.topBar = {0.0f, 0.0f, w, 58.0f};
    layout.statusBar = {0.0f, h - 28.0f, w, 28.0f};

    const float sidebarW = w < 1240.0f ? 280.0f : 308.0f;
    layout.sidebar = {0.0f, layout.topBar.bottom(), sidebarW,
                      std::max(240.0f, h - layout.topBar.h - layout.statusBar.h)};

    const float canvasX = sidebarW + 20.0f;
    const float contentTop = layout.topBar.bottom() + 16.0f;
    const float contentBottom = layout.statusBar.y - 14.0f;
    const float contentH = std::max(260.0f, contentBottom - contentTop);
    layout.canvasCard = {canvasX, contentTop, std::max(360.0f, w - canvasX - 20.0f), contentH};

    const float headerH = 44.0f;
    const float bottomArea = 112.0f;
    // One colour-coded vertical ruler per visible channel. Wide layout still
    // leaves the waveform area dominant at the minimum supported window size.
    const size_t rulerCount =
        std::max<size_t>(1, rulerChannelIndices().size());
    const float rightAxisW =
        rulerCount <= 1 ? 74.0f : std::max(74.0f, 58.0f * static_cast<float>(rulerCount) + 6.0f);
    const float plotW = std::max(180.0f, layout.canvasCard.w - rightAxisW);
    const float plotH = std::max(140.0f, layout.canvasCard.h - headerH - bottomArea);
    layout.plot = {layout.canvasCard.x, layout.canvasCard.y + headerH, plotW, plotH};
    layout.xAxis = {layout.plot.x, layout.plot.bottom(), layout.plot.w, 22.0f};
    layout.yAxis = {layout.plot.right(), layout.plot.y, rightAxisW, layout.plot.h};
    layout.overviewHeader = {layout.plot.x, layout.plot.bottom() + 26.0f, layout.plot.w, 14.0f};
    layout.overview = {layout.plot.x, layout.plot.bottom() + 44.0f, layout.plot.w, 50.0f};

    layout.compactChannels = layout.sidebar.h < 780.0f;
    layout.channelCardH = layout.compactChannels ? 68.0f : 82.0f;
    layout.channelGap = 0.0f;
    layout.metricsCardH = layout.compactChannels ? 126.0f : 146.0f;

    const float channelCount = static_cast<float>(capture_ ? capture_->channels.size() : 2);
    const float afterChannels = layout.sidebar.y + 42.0f + channelCount * layout.channelCardH;
    layout.mathRow = {layout.sidebar.x + 18.0f, afterChannels, layout.sidebar.w - 36.0f,
                      layout.compactChannels ? 34.0f : 40.0f};
    layout.triggerPanel = {layout.sidebar.x + 16.0f, layout.mathRow.bottom() + 2.0f,
                           layout.sidebar.w - 32.0f, 116.0f};
    const float metricsTop = layout.triggerPanel.bottom() + 28.0f;
    const size_t measurementChannels = rulerChannelIndices().size();
    if (measurementChannels > 1) {
        const float desired =
            18.0f + static_cast<float>(measurementChannels) * 64.0f;
        const float maxAvailable =
            std::max(layout.metricsCardH, layout.sidebar.bottom() - metricsTop - 12.0f);
        layout.metricsCardH = std::clamp(desired, layout.metricsCardH, maxAvailable);
    }
    layout.metricsCard = {layout.sidebar.x + 16.0f, metricsTop, layout.sidebar.w - 32.0f,
                          layout.metricsCardH};

    const float controlsTop = layout.metricsCard.bottom() + 18.0f;
    const float remaining = layout.sidebar.bottom() - controlsTop;
    layout.showControls = remaining >= 170.0f;
    layout.controlsCard = {layout.sidebar.x + 20.0f, controlsTop, layout.sidebar.w - 40.0f,
                           std::max(0.0f, remaining)};
    return layout;
}

// ---------------------------------------------------------------------------
// Frame loop
// ---------------------------------------------------------------------------

void App::update(uint64_t nowNs) {
    pollCaptureResult(nowNs);
    if (autoActive_ && nowNs >= autoDeadlineNs_) {
        SDL_Log("SmoothView: auto range timed out");
        autoActive_ = false;
        autoHorizontal_ = false;
        autoVertical_ = false;
        autoVerticalOver_[0] = autoVerticalOver_[1] = false;
        autoOverCount_[0] = autoOverCount_[1] = 0;
        autoDeadlineNs_ = 0;
    }
    if (autoTimebasePending_ && nowNs >= autoTimebaseDeadlineNs_ &&
        dragMode_ == DragMode::None && !mouseDown_ && !isCaptureBusy()) {
        // Wait for any in-flight frame to finish before reconfiguring, but
        // retry on every UI tick so the new timebase is applied immediately
        // once the worker is free (no extra polling delay).
        applyAutoTimebase();
    }
    if (running_ && capture_) {
        if (dragMode_ == DragMode::None && !mouseDown_ && !autoTimebasePending_) {
            if (nowNs >= nextAcquireNs_ && !isCaptureBusy()) {
                // Back-to-back acquisition: the next frame starts immediately
                // when the previous one is applied (hardware transfer rate is
                // the only refresh limiter). While a zoom debounce is pending
                // do not start another stale-configuration frame that would
                // block the new timebase capture.
                requestHardwareCapture();
                nextAcquireNs_ = nowNs;
            }
        } else if (dragMode_ != DragMode::None || mouseDown_) {
            nextAcquireNs_ = nowNs + 80'000'000ULL;
        }
    } else if (forceRecapture_ && dragMode_ == DragMode::None && !mouseDown_) {
        if (!isCaptureBusy() && (!triggerWaiting_ || nowNs >= nextAcquireNs_)) {
            requestHardwareCapture();
        }
    }
    if (statsDirty_) {
        recomputeMeasurements();
    }
    if (plotMode_ == PlotMode::Fft && spectrumDirty_) {
        recomputeSpectrum();
    }
}

void App::drawFrame(uint64_t nowNs) {
    Layout layout = computeLayout();
    if (layout.windowW <= 0 || layout.windowH <= 0) {
        return;
    }
    int pixelW = 0;
    int pixelH = 0;
    SDL_GetWindowSizeInPixels(window_, &pixelW, &pixelH);
    const float scale = pixelW > 0 && layout.windowW > 0
                            ? static_cast<float>(pixelW) / static_cast<float>(layout.windowW)
                            : 1.0f;

    backend_.beginFrame(layout.windowW, layout.windowH, std::max(0.25f, scale));
    pixelScale_ = std::max(0.25f, scale);
    hitTargets_.clear();
    triggerLevelHit_ = Rect{};
    triggerPositionHit_ = Rect{};

    if (dragMode_ == DragMode::None && !mouseDown_) {
        if (plotMode_ == PlotMode::Time && layout.plot.contains(mouse_)) {
            hoveredChannel_ = hitTestChannel(mouse_);
        } else if (plotMode_ == PlotMode::Time && layout.yAxis.contains(mouse_)) {
            hoveredChannel_ = rulerChannelAt(layout, mouse_);
        } else {
            hoveredChannel_ = -1;
        }
    } else if (dragMode_ != DragMode::MoveChannel) {
        hoveredChannel_ = -1;
    }

    drawBackground();
    drawTopBar(layout, nowNs);
    drawSidebar(layout);
    drawCanvas(layout, nowNs);
    drawStatusBar(layout, nowNs);

    lastLayout_ = layout;
    hasLayout_ = true;
    updateCursor();
}

// ---------------------------------------------------------------------------
// Text helpers
// ---------------------------------------------------------------------------

TextStyle App::sans(float size, Color color, FontWeight weight, HAlign hAlign,
                    VAlign vAlign) const {
    TextStyle style;
    style.face = FontFace::Sans;
    style.weight = weight;
    style.size = readableFontSize(size);
    style.color = color;
    style.hAlign = hAlign;
    style.vAlign = vAlign;
    return style;
}

TextStyle App::mono(float size, Color color, FontWeight weight, HAlign hAlign,
                    VAlign vAlign) const {
    TextStyle style;
    style.face = FontFace::Mono;
    style.weight = weight;
    style.size = readableFontSize(size);
    style.color = color;
    style.hAlign = hAlign;
    style.vAlign = vAlign;
    return style;
}

float App::capsWidth(std::string_view text, float size, FontWeight weight, float spacing) const {
    const float scaled = readableFontSize(size);
    TextStyle style;
    style.face = FontFace::Sans;
    style.weight = weight;
    style.size = scaled;
    style.color = theme::text;
    style.hAlign = HAlign::Left;
    style.vAlign = VAlign::Top;
    float width = 0.0f;
    for (char c : text) {
        if (c == ' ') {
            width += scaled * 0.34f;
        } else {
            const char buffer[2] = {c, '\0'};
            width += backend_.measureText(std::string_view(buffer, 1), style).x;
        }
    }
    if (text.size() > 1) {
        width += spacing * static_cast<float>(text.size() - 1);
    }
    return width;
}

void App::drawCaps(std::string_view text, float x, float y, float size, Color color,
                   FontWeight weight, HAlign hAlign, VAlign vAlign, float spacing) {
    const float scaled = readableFontSize(size);
    const float total = capsWidth(text, size, weight, spacing);
    float cursor = x;
    if (hAlign == HAlign::Center) {
        cursor -= total * 0.5f;
    } else if (hAlign == HAlign::Right) {
        cursor -= total;
    }
    TextStyle capStyle;
    capStyle.face = FontFace::Sans;
    capStyle.weight = weight;
    capStyle.size = scaled;
    capStyle.color = color;
    capStyle.hAlign = HAlign::Left;
    capStyle.vAlign = vAlign;
    const TextStyle& style = capStyle;
    for (char c : text) {
        if (c == ' ') {
            cursor += scaled * 0.34f + spacing;
            continue;
        }
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
        const char buffer[2] = {c, '\0'};
        backend_.drawText(std::string_view(buffer, 1), {cursor, y}, style);
        cursor += backend_.measureText(std::string_view(buffer, 1), style).x + spacing;
    }
}

void App::drawText(std::string_view text, float x, float y, const TextStyle& style) {
    backend_.drawText(text, {x, y}, style);
}

// ---------------------------------------------------------------------------
// Background, logo and small icons
// ---------------------------------------------------------------------------

void App::drawBackground() {
    const Layout layout = computeLayout();
    const Rect full{0.0f, 0.0f, static_cast<float>(layout.windowW),
                    static_cast<float>(layout.windowH)};
    backend_.fillVerticalGradient(full, 0.0f, theme::bgTop, theme::bg);
    // A very quiet atmospheric lift behind the plot; no panels or cards.
    const Rect mainArea{layout.sidebar.right(), layout.topBar.bottom(),
                        full.w - layout.sidebar.right(), full.h - layout.topBar.h};
    backend_.fillVerticalGradient(mainArea, 0.0f, Color(0x1B, 0x4A, 0x6E, 12),
                                  Color(0x1B, 0x4A, 0x6E, 0));
}

void App::drawLogo(Vec2 center, float size) {
    const Rect box{center.x - size * 0.5f, center.y - size * 0.5f, size, size};
    backend_.fillVerticalGradient(box, size * 0.22f, Color::fromHex(0x163B56),
                                  Color::fromHex(0x0B1E31));
    backend_.strokeRoundedRect(box, size * 0.22f, alpha(theme::accent, 0.42f), 1.0f);

    std::vector<Vec2> wave;
    const int segments = 26;
    for (int i = 0; i <= segments; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(segments);
        wave.push_back({center.x - size * 0.30f + t * size * 0.60f,
                        center.y + std::sin(t * kTwoPi * 1.25f) * size * 0.14f});
    }
    backend_.drawPolyline(wave, alpha(theme::accent, 0.20f), 4.0f);
    backend_.drawPolyline(wave, theme::accent, 1.75f);
    backend_.fillCircle({box.right() - size * 0.24f, box.y + size * 0.25f}, 1.7f,
                        Color::fromHex(0xFFE38A));
}

void App::drawEyeIcon(Vec2 center, Color color, bool enabled, bool hovered) {
    const float halfW = 8.2f;
    const float halfH = 4.9f;
    std::vector<Vec2> upper;
    std::vector<Vec2> lower;
    constexpr int kSegments = 12;
    for (int i = 0; i <= kSegments; ++i) {
        const float t = -1.0f + 2.0f * static_cast<float>(i) / static_cast<float>(kSegments);
        const float y = halfH * (1.0f - t * t);
        upper.push_back({center.x + t * halfW, center.y - y});
        lower.push_back({center.x + t * halfW, center.y + y});
    }
    const Color stroke = color.withAlpha(hovered ? 1.0f : (enabled ? 0.88f : 0.58f));
    backend_.drawPolyline(upper, stroke, 1.45f);
    backend_.drawPolyline(lower, stroke, 1.45f);
    if (enabled) {
        backend_.fillCircle(center, 2.45f, stroke);
        backend_.fillCircle({center.x - 0.7f, center.y - 0.8f}, 0.7f,
                            Color(255, 255, 255, 150));
    } else {
        backend_.drawLine({center.x - 5.6f, center.y + 6.4f},
                          {center.x + 5.6f, center.y - 6.4f}, color.withAlpha(0.78f), 1.5f);
    }
}

void App::drawGrip(Vec2 center, Color color) {
    for (int col = 0; col < 2; ++col) {
        for (int row = 0; row < 3; ++row) {
            backend_.fillCircle({center.x + (static_cast<float>(col) - 0.5f) * 4.4f,
                                 center.y + (static_cast<float>(row) - 1.0f) * 4.4f},
                                1.05f, color);
        }
    }
}

void App::drawPlayIcon(Vec2 center, Color color) {
    backend_.fillTriangle({center.x - 3.6f, center.y - 5.4f},
                          {center.x + 5.2f, center.y},
                          {center.x - 3.6f, center.y + 5.4f}, color);
}

void App::drawPauseIcon(Vec2 center, Color color) {
    const float w = 3.6f;
    const float h = 10.6f;
    backend_.fillRoundedRect({center.x - 5.2f, center.y - h * 0.5f, w, h}, 1.1f, color);
    backend_.fillRoundedRect({center.x + 1.6f, center.y - h * 0.5f, w, h}, 1.1f, color);
}

void App::drawSingleIcon(Vec2 center, Color color) {
    backend_.strokeCircle(center, 5.2f, color, 1.4f);
    backend_.fillCircle(center, 1.9f, color);
}

// ---------------------------------------------------------------------------
// Top bar
// ---------------------------------------------------------------------------

void App::drawTopBar(const Layout& layout, uint64_t nowNs) {
    const float w = layout.topBar.w;
    backend_.fillRect(layout.topBar, theme::topBar);
    backend_.fillRect({0.0f, layout.topBar.bottom() - 1.0f, w, 1.0f}, theme::borderSoft);
    backend_.fillVerticalGradient(Rect{0.0f, layout.topBar.bottom() - 2.0f, 170.0f, 1.5f},
                                  0.0f, alpha(theme::accent, 0.5f), alpha(theme::accent, 0.0f));

    const float cy = layout.topBar.centerY();
    drawLogo({29.0f, cy}, 28.0f);
    drawText("SmoothView", 51.0f, cy - 4.5f, sans(18.5f, theme::text, FontWeight::SemiBold,
                                                  HAlign::Left, VAlign::Middle));
    drawCaps("SIGNAL WORKSPACE", 52.0f, cy + 10.0f, 7.4f, theme::textFaint, FontWeight::SemiBold,
             HAlign::Left, VAlign::Middle, 1.4f);

    const float dividerX = 170.0f;
    backend_.drawLine({dividerX, cy - 12.0f}, {dividerX, cy + 12.0f}, theme::border, 1.0f);

    const bool hasSourceError = !sourceError_.empty();
    const bool triggerWaiting = triggerWaiting_ && !hasSourceError;
    const bool running = running_ && !hasSourceError;
    const bool hardwareBusy =
        captureSource_ && !hasSourceError && (isCaptureBusy() || forceRecapture_);
    const bool activeStatus = running || hardwareBusy;
    const Color statusColor = hasSourceError ? theme::danger
                                             : (triggerWaiting ? theme::warning
                                                               : ((autoActive_ || activeStatus)
                                                                      ? theme::positive
                                                                      : theme::warning));
    float pulse = 0.5f + 0.5f * std::sin(static_cast<float>(nowNs - startNs_) * 0.0042f);
    if (activeStatus) {
        const float sinceCapture = static_cast<float>(nowNs - lastAcquireNs_) / 1e9f;
        if (sinceCapture < 0.45f) {
            pulse = std::max(pulse, 1.0f - sinceCapture / 0.45f);
        }
        backend_.fillCircle({190.0f, cy}, 5.2f + pulse * 2.4f,
                            alpha(statusColor, 0.10f + pulse * 0.14f));
    }
    backend_.fillCircle({190.0f, cy}, 3.1f, statusColor);
    const char* statusLabel =
        hasSourceError ? "HW ERROR"
                       : (triggerWaiting
                              ? "WAITING"
                              : (autoActive_
                                     ? "AUTO"
                                     : (hardwareBusy && !running ? "ACQUIRING"
                                                                 : (running ? "RUNNING"
                                                                            : "STOPPED"))));
    drawCaps(statusLabel, 201.0f, cy + 0.5f, 9.2f, statusColor, FontWeight::Bold, HAlign::Left,
             VAlign::Middle, 1.05f);

    const float sourceX = 276.0f;
    const std::string sourceName = capture_ ? capture_->sourceName : std::string("No source");
    drawText(sourceName, sourceX, cy - 8.0f, sans(12.0f, theme::textSecondary, FontWeight::Medium,
                                                  HAlign::Left, VAlign::Middle));
    if (capture_) {
        const std::string detail = formatSi(capture_->sampleRate, "Sa/s", 0) + "  \xC2\xB7  " +
                                   formatCount(capture_->sampleCount()) + "  \xC2\xB7  " +
                                   formatSi(capture_->duration(), "s", 1);
        drawText(detail, sourceX, cy + 8.5f, mono(10.2f, theme::textMuted, FontWeight::Medium,
                                                  HAlign::Left, VAlign::Middle));
    }

    // Hardware capture mode selector: dual channel or single-channel 2 Mpts.
    const float acqLabelX = 590.0f;
    const float acqChipY = cy - 11.0f;
    drawCaps("ACQ", acqLabelX, cy + 0.5f, 8.4f, theme::textMuted, FontWeight::SemiBold,
             HAlign::Left, VAlign::Middle, 1.0f);
    const uint8_t currentMask = request_.channelMask ? request_.channelMask : 0x03u;
    const Rect dualChip{acqLabelX + 34.0f, acqChipY, 40.0f, 22.0f};
    const Rect ch0Chip{dualChip.right() + 4.0f, acqChipY, 44.0f, 22.0f};
    const Rect ch1Chip{ch0Chip.right() + 4.0f, acqChipY, 44.0f, 22.0f};
    drawChoiceChip(dualChip, "2CH", currentMask == 0x03u, Action::SetCaptureMode, 0x03,
                   theme::accent);
    drawChoiceChip(ch0Chip, "CH0", currentMask == 0x01u, Action::SetCaptureMode, 0x01,
                   theme::accent);
    drawChoiceChip(ch1Chip, "CH1", currentMask == 0x02u, Action::SetCaptureMode, 0x02,
                   theme::accent);

    const Rect runRect{w - 20.0f - 88.0f, cy - 15.0f, 88.0f, 30.0f};
    const Rect singleRect{runRect.x - 8.0f - 82.0f, cy - 15.0f, 82.0f, 30.0f};

    {
        const ButtonVisual visual = buttonVisual(singleRect, Action::SingleShot);
        const Color fill = visual.pressed ? theme::buttonPressed
                                          : (visual.hovered ? theme::buttonHover : theme::button);
        backend_.fillRoundedRect(singleRect, 3.5f, fill);
        const Color content = visual.hovered ? theme::text : theme::textSecondary;
        const TextStyle labelStyle = mono(10.8f, content, FontWeight::SemiBold, HAlign::Left,
                                          VAlign::Middle);
        const std::string_view label = "Single";
        const float labelW = backend_.measureText(label, labelStyle).x;
        const float groupW = 12.0f + 7.0f + labelW;
        const float startX = singleRect.centerX() - groupW * 0.5f;
        drawSingleIcon({startX + 6.0f, singleRect.centerY()}, content);
        drawText(label, startX + 19.0f, singleRect.centerY() + 0.4f, labelStyle);
        addTarget(Action::SingleShot, singleRect);
    }

    {
        const ButtonVisual visual = buttonVisual(runRect, Action::RunToggle);
        const bool primary = !running;
        Color fill;
        Color contentColor;
        if (primary) {
            fill = visual.pressed ? theme::accentStrong
                                  : (visual.hovered
                                         ? mix(theme::accent, Color(255, 255, 255), 0.15f)
                                         : theme::accent);
            contentColor = theme::accentInk;
        } else {
            fill = visual.pressed ? theme::buttonPressed
                                  : (visual.hovered ? theme::buttonHover : theme::button);
            contentColor = visual.hovered ? theme::text : theme::textSecondary;
        }
        backend_.fillRoundedRect(runRect, 3.5f, fill);
        const std::string_view label = running ? "Pause" : "Run";
        const TextStyle labelStyle = sans(11.8f, contentColor, FontWeight::SemiBold, HAlign::Left,
                                          VAlign::Middle);
        const float labelW = backend_.measureText(label, labelStyle).x;
        const float groupW = 12.0f + 7.0f + labelW;
        const float startX = runRect.centerX() - groupW * 0.5f;
        if (running) {
            drawPauseIcon({startX + 6.0f, runRect.centerY()}, contentColor);
        } else {
            drawPlayIcon({startX + 6.0f, runRect.centerY()}, contentColor);
        }
        drawText(label, startX + 19.0f, runRect.centerY() + 0.4f, labelStyle);
        addTarget(Action::RunToggle, runRect);
    }
}

// ---------------------------------------------------------------------------
// Sidebar
// ---------------------------------------------------------------------------

void App::drawSidebar(const Layout& layout) {
    if (!capture_) {
        return;
    }
    backend_.fillRect(layout.sidebar, theme::sidebar);
    backend_.fillRect({layout.sidebar.right() - 1.0f, layout.sidebar.y, 1.0f, layout.sidebar.h},
                      theme::borderSoft);

    const float x = layout.sidebar.x + 18.0f;
    const float right = layout.sidebar.right() - 16.0f;

    int enabledCount = 0;
    for (const auto& channel : capture_->channels) {
        if (channel.enabled) {
            ++enabledCount;
        }
    }

    drawCaps("CHANNELS", x, layout.sidebar.y + 21.0f, 9.4f, theme::textMuted,
             FontWeight::SemiBold, HAlign::Left, VAlign::Middle, 1.35f);
    const Rect autoRangeRect{right - 88.0f, layout.sidebar.y + 10.0f, 88.0f, 22.0f};
    const std::string countText = std::to_string(enabledCount) + " / " +
                                  std::to_string(capture_->channels.size()) + " VISIBLE";
    drawCaps(countText, autoRangeRect.x - 8.0f, layout.sidebar.y + 21.0f, 8.6f, theme::textFaint,
             FontWeight::SemiBold, HAlign::Right, VAlign::Middle, 1.0f);
    drawTextButton(autoRangeRect, "AUTO RANGE", Action::AutoSet, true);
    backend_.fillRect({layout.sidebar.x, layout.sidebar.y + 41.0f, layout.sidebar.w, 1.0f},
                      theme::borderSoft);

    float y = layout.sidebar.y + 42.0f;
    for (size_t i = 0; i < capture_->channels.size(); ++i) {
        const Rect row{layout.sidebar.x, y, layout.sidebar.w, layout.channelCardH};
        drawChannelCard(layout, static_cast<int>(i), row, SDL_GetTicksNS());
        y += layout.channelCardH;
    }
    drawMathRow(layout);
    drawTriggerPanel(layout);

    // Measurements header
    const float headerY = layout.metricsCard.y - 14.0f;
    drawCaps("MEASUREMENTS", x, headerY, 9.4f, theme::textMuted, FontWeight::SemiBold,
             HAlign::Left, VAlign::Middle, 1.35f);
    if (plotMode_ == PlotMode::Time) {
        const std::vector<int> visibleMeasureChannels = rulerChannelIndices();
        if (visibleMeasureChannels.size() > 1) {
            drawCaps(std::to_string(visibleMeasureChannels.size()) + " CHANNELS", right,
                     headerY, 8.6f, theme::textMuted, FontWeight::SemiBold, HAlign::Right,
                     VAlign::Middle, 1.0f);
        } else if (visibleMeasureChannels.size() == 1) {
            const Channel& channel =
                capture_->channels[static_cast<size_t>(visibleMeasureChannels[0])];
            const float nameW = backend_.measureText(
                channel.name, mono(9.4f, theme::textSecondary, FontWeight::SemiBold,
                                   HAlign::Right, VAlign::Middle)).x;
            backend_.fillRect({right - nameW - 14.0f, headerY - 1.0f, 9.0f, 2.0f},
                              channel.color);
            drawText(channel.name, right, headerY,
                     mono(9.4f, theme::textSecondary, FontWeight::SemiBold, HAlign::Right,
                          VAlign::Middle));
        } else {
            drawCaps("NO VISIBLE CHANNEL", right, headerY, 8.6f, theme::textFaint,
                     FontWeight::SemiBold, HAlign::Right, VAlign::Middle, 1.0f);
        }
    } else if (selected_ >= 0 && static_cast<size_t>(selected_) < capture_->channels.size()) {
        const Channel& channel = capture_->channels[static_cast<size_t>(selected_)];
        const std::string name = channel.name;
        const TextStyle nameStyle = mono(9.4f, theme::textSecondary, FontWeight::SemiBold,
                                         HAlign::Right, VAlign::Middle);
        const float nameW = backend_.measureText(name, nameStyle).x;
        backend_.fillRect({right - nameW - 14.0f, headerY - 1.0f, 9.0f, 2.0f},
                          channel.enabled ? channel.color : theme::textFaint);
        drawText(name, right, headerY, nameStyle);
    } else {
        drawCaps("NO SELECTION", right, headerY, 8.6f, theme::textFaint, FontWeight::SemiBold,
                 HAlign::Right, VAlign::Middle, 1.0f);
    }

    drawMeasurements(layout);
    if (layout.showControls) {
        drawQuickControls(layout);
    }
}

void App::drawChannelCard(const Layout& layout, int index, const Rect& row, uint64_t /*nowNs*/) {
    if (!capture_ || index < 0 || static_cast<size_t>(index) >= capture_->channels.size()) {
        return;
    }
    Channel& channel = capture_->channels[static_cast<size_t>(index)];
    const bool selected = selected_ == index;
    const bool enabled = channel.enabled;
    const bool hovered = mouseIn(row) && dragMode_ == DragMode::None && !mouseDown_;
    const bool compact = layout.compactChannels;
    const Color channelColor = enabled ? channel.color : mix(channel.color, theme::textFaint, 0.68f);

    addTarget(Action::SelectChannel, row, index);

    if (selected) {
        backend_.fillVerticalGradient(row, 0.0f, theme::rowSelectedTop, theme::rowSelectedBottom);
        backend_.fillRect({row.x, row.y, 2.5f, row.h},
                          channelColor.withAlpha(enabled ? 1.0f : 0.45f));
    } else if (hovered) {
        backend_.fillRect(row, theme::rowHover);
    }

    const float titleCy = row.y + (compact ? 24.0f : 25.0f);
    const float bottomCy = row.y + row.h - (compact ? 17.0f : 23.0f);

    // Eye toggle: icon only, no enclosing box.
    const Rect eyeRect{row.x + 9.0f, titleCy - 17.0f, 34.0f, 34.0f};
    const bool eyeHovered = mouseIn(eyeRect) && dragMode_ == DragMode::None && !mouseDown_;
    drawEyeIcon({row.x + 26.0f, titleCy}, channelColor, enabled, eyeHovered);
    addTarget(Action::ToggleChannel, eyeRect, index);

    // Thin channel color swatch.
    backend_.fillRect({row.x + 48.0f, titleCy - 10.0f, 2.5f, 20.0f}, channelColor);

    // Name
    const float titleX = row.x + 60.0f;
    const TextStyle titleStyle = sans(14.6f, enabled ? theme::text : theme::textMuted,
                                      FontWeight::SemiBold, HAlign::Left, VAlign::Middle);
    const std::string& name = channel.name;
    drawText(name, titleX, titleCy, titleStyle);
    const float nameW = backend_.measureText(name, titleStyle).x;

    if (enabled && (channel.outOfRangeHigh || channel.outOfRangeLow) &&
        titleX + nameW + 42.0f < row.right() - 16.0f) {
        drawCaps("CLIP", titleX + nameW + 8.0f, titleCy + 0.5f, 7.4f, theme::danger,
                 FontWeight::Bold, HAlign::Left, VAlign::Middle, 0.8f);
    }

    const int hardwareChannel = channel.name == "CH0" ? 0
                                : (channel.name == "CH1" ? 1 : -1);
    if (hardwareChannel >= 0) {
        // Per-channel hardware input range (ADC gain / clipping window). The
        // +/- controls step the front-end gain; this is intentionally labeled
        // as input range rather than display-grid V/div.
        const float controlStart = row.right() - 16.0f - 156.0f;
        const TextStyle subStyle = sans(10.1f, enabled ? theme::textMuted : alpha(theme::textFaint, 0.8f),
                                        FontWeight::Regular, HAlign::Left, VAlign::Middle);
        const float subtitleX = titleX + nameW + 8.0f;
        if (!channel.subtitle.empty()) {
            const float subtitleW = backend_.measureText(channel.subtitle, subStyle).x;
            if (subtitleX + subtitleW <= controlStart - 8.0f) {
                drawText(channel.subtitle, subtitleX, titleCy + 0.5f, subStyle);
            }
        }

        uint16_t vdivMv = request_.channels[hardwareChannel].vdivMv;
        if (vdivMv == 0) {
            vdivMv = request_.vdivMv ? request_.vdivMv : 1000;
        }
        bool canDown = false;
        bool canUp = false;
        for (uint16_t choice : kCaptureVdivChoicesMv) {
            if (choice < vdivMv) {
                canDown = true;
            } else if (choice > vdivMv) {
                canUp = true;
            }
        }
        const Rect minusRect{controlStart, titleCy - 12.0f, 24.0f, 24.0f};
        const Rect valueRect{controlStart + 28.0f, titleCy - 12.0f, 100.0f, 24.0f};
        const Rect plusRect{controlStart + 132.0f, titleCy - 12.0f, 24.0f, 24.0f};
        auto drawStepButton = [&](const Rect& rect, const char* label, Action action,
                                  bool stepEnabled) {
            const ButtonVisual visual = buttonVisual(rect, action, hardwareChannel);
            const Color fill = !stepEnabled
                                   ? theme::button
                                   : (visual.pressed
                                          ? theme::buttonPressed
                                          : (visual.hovered ? theme::buttonHover : theme::button));
            const Color ink = !stepEnabled
                                  ? theme::textFaint
                                  : (visual.hovered ? theme::text : theme::textSecondary);
            backend_.fillRoundedRect(rect, 3.0f, fill);
            drawText(label, rect.centerX(), rect.centerY() + 0.2f,
                     sans(14.0f, ink, FontWeight::Bold, HAlign::Center, VAlign::Middle));
            if (stepEnabled) {
                addTarget(action, rect, hardwareChannel);
            }
        };
        drawStepButton(minusRect, "-", Action::VdivDown, canDown);
        backend_.fillRoundedRect(valueRect, 3.0f, theme::button);
        drawText(formatHardwareInputRange(vdivMv), valueRect.centerX(), titleCy + 0.5f,
                 mono(8.7f, enabled ? theme::text : theme::textMuted, FontWeight::SemiBold,
                      HAlign::Center, VAlign::Middle));
        drawStepButton(plusRect, "+", Action::VdivUp, canUp);
    } else {
        drawText(channel.subtitle, titleX + nameW + 8.0f, titleCy + 0.5f,
                 sans(10.1f, enabled ? theme::textMuted : alpha(theme::textFaint, 0.8f),
                      FontWeight::Regular, HAlign::Left, VAlign::Middle));
    }

    // Offset line
    drawCaps("OFFSET", titleX, bottomCy, 8.2f, theme::textFaint, FontWeight::SemiBold,
             HAlign::Left, VAlign::Middle, 1.2f);
    const float offsetLabelW = capsWidth("OFFSET", 8.2f, FontWeight::SemiBold, 1.2f);
    const std::string offsetText = formatFixedVoltage(channel.offset, 3, true);
    drawText(offsetText, titleX + offsetLabelW + 9.0f, bottomCy,
             mono(10.6f, enabled ? theme::textSecondary : theme::textFaint, FontWeight::Medium,
                  HAlign::Left, VAlign::Middle));

    if (hardwareChannel >= 0) {
        // Hardware coupling selector: DC / AC. Dragging the channel row still
        // changes display offset; the chip is a separate hit target. Map by
        // channel name so single-channel CH1 (capture channel index 0) still
        // toggles hardware channel 1.
        const bool ac = request_.channels[hardwareChannel].acCoupling;
        const Rect chip{row.right() - 16.0f - 34.0f, bottomCy - 10.0f, 34.0f, 20.0f};
        drawChoiceChip(chip, ac ? "AC" : "DC", ac, Action::ToggleCoupling, hardwareChannel,
                       channel.color);
    } else if (!compact) {
        if (selected) {
            drawCaps("DRAG TRACE", row.right() - 16.0f, bottomCy, 7.8f,
                     enabled ? alpha(channel.color, 0.9f) : theme::textFaint,
                     FontWeight::SemiBold, HAlign::Right, VAlign::Middle, 0.9f);
        } else if (!enabled) {
            drawCaps("HIDDEN", row.right() - 16.0f, bottomCy, 7.8f, theme::textFaint,
                     FontWeight::SemiBold, HAlign::Right, VAlign::Middle, 0.9f);
        }
    }

    backend_.fillRect({row.x + 18.0f, row.bottom() - 1.0f, row.w - 34.0f, 1.0f},
                      theme::borderSoft);
}

void App::drawMathRow(const Layout& layout) {
    const Rect area = layout.mathRow;
    if (!capture_) {
        return;
    }
    const float cy = area.centerY();
    drawCaps("MATH", area.x + 2.0f, cy, 8.8f, theme::textMuted, FontWeight::SemiBold,
             HAlign::Left, VAlign::Middle, 1.25f);
    const float startX = area.x + 40.0f;
    const float chipH = 24.0f;
    const float gap = 4.0f;
    const MathOp ops[5] = {MathOp::Off, MathOp::Add, MathOp::Subtract, MathOp::Multiply,
                           MathOp::Divide};
    const char* labels[5] = {"OFF", "A+B", "A-B", "A*B", "A/B"};
    const float widths[5] = {30.0f, 40.0f, 40.0f, 40.0f, 40.0f};
    float chipX = startX;
    for (int i = 0; i < 5; ++i) {
        const Rect chip{chipX, cy - chipH * 0.5f, widths[i], chipH};
        drawChoiceChip(chip, labels[i], mathOp_ == ops[i], Action::SetMathOp, static_cast<int>(i),
                       Color::fromHex(0xB58CFF));
        chipX += widths[i] + gap;
    }
    backend_.fillRect({area.x, area.bottom() - 1.0f, area.w, 1.0f}, theme::borderSoft);
}

void App::drawTriggerPanel(const Layout& layout) {
    const Rect area = layout.triggerPanel;
    const float x = area.x;
    const float width = area.w;

    backend_.fillRect({area.x, area.y, area.w, 1.0f}, theme::borderSoft);
    const float headerY = area.y + 12.0f;
    drawCaps("TRIGGER", x + 2.0f, headerY, 8.8f, theme::textMuted, FontWeight::SemiBold,
             HAlign::Left, VAlign::Middle, 1.25f);
    const Rect autoLevelRect{x + width - 68.0f, area.y + 2.0f, 66.0f, 20.0f};
    drawChoiceChip(autoLevelRect, "AUTO LVL", false, Action::AutoTriggerLevel, 0,
                   theme::accent);

    const float gap = 4.0f;
    const float chipH = 24.0f;
    // Source row
    const char* sourceLabels[5] = {"AUTO", "CH0", "CH1", "C0&C1", "C0|C1"};
    const float sourceWidths[5] = {44.0f, 40.0f, 40.0f, 44.0f, 44.0f};
    float cx = x + 2.0f;
    const float sourceY = area.y + 42.0f;
    for (int i = 0; i < 5; ++i) {
        const Rect chip{cx, sourceY - chipH * 0.5f, sourceWidths[i], chipH};
        const bool usable = triggerSourceUsable(static_cast<TriggerSource>(i));
        drawChoiceChip(chip, sourceLabels[i], static_cast<int>(request_.trigger.source) == i,
                       Action::SetTriggerSource, i, theme::accent, usable);
        cx += sourceWidths[i] + gap;
    }

    // Slope row + interactive trigger-level stepper (dragging the trigger line
    // on the canvas also adjusts the same level).
    const float slopeY = area.y + 72.0f;
    const Rect riseChip{x + 2.0f, slopeY - chipH * 0.5f, 58.0f, chipH};
    const Rect fallChip{x + 2.0f + 58.0f + gap, slopeY - chipH * 0.5f, 58.0f, chipH};
    const Color slopeAccent = triggerChannelIndex() == 1 && capture_ &&
                                      capture_->channels.size() > 1
                                  ? capture_->channels[1].color
                                  : theme::accent;
    drawChoiceChip(riseChip, "RISE", !request_.trigger.falling, Action::SetTriggerSlope, 0,
                   slopeAccent);
    drawChoiceChip(fallChip, "FALL", request_.trigger.falling, Action::SetTriggerSlope, 1,
                   slopeAccent);

    float levelX = x + 132.0f;
    drawCaps("LVL", levelX, slopeY, 7.8f, theme::textMuted, FontWeight::SemiBold, HAlign::Left,
             VAlign::Middle, 1.0f);
    levelX += 20.0f;
    drawChoiceChip({levelX, slopeY - 10.0f, 20.0f, 20.0f}, "-", false, Action::AdjustTriggerLevel,
                   -1, theme::accent);
    levelX += 22.0f;
    drawText(formatFixedVoltage(request_.trigger.levelVolts, 2, true), levelX + 24.0f,
             slopeY + 0.5f, mono(9.4f, theme::textSecondary, FontWeight::Medium, HAlign::Center,
                                 VAlign::Middle));
    levelX += 50.0f;
    drawChoiceChip({levelX, slopeY - 10.0f, 20.0f, 20.0f}, "+", false, Action::AdjustTriggerLevel,
                   1, theme::accent);

    // Third row: trigger holdoff and noise margin steppers.
    const float row3Y = area.bottom() - 15.0f;
    const float stepH = 20.0f;
    const float smallW = 20.0f;
    float cx2 = x + 2.0f;
    drawCaps("HOLD", cx2, row3Y, 7.8f, theme::textMuted, FontWeight::SemiBold, HAlign::Left,
             VAlign::Middle, 1.0f);
    cx2 += capsWidth("HOLD", 7.8f, FontWeight::SemiBold, 1.0f) + 5.0f;
    drawChoiceChip({cx2, row3Y - stepH * 0.5f, smallW, stepH}, "-", false, Action::AdjustHoldoff,
                   -1, theme::accent);
    cx2 += smallW + 2.0f;
    drawText(formatSi(static_cast<double>(request_.trigger.holdoffNs), "s", 1), cx2 + 24.0f,
             row3Y + 0.5f, mono(9.2f, theme::textSecondary, FontWeight::Medium, HAlign::Center,
                                VAlign::Middle));
    cx2 += 48.0f + 2.0f;
    drawChoiceChip({cx2, row3Y - stepH * 0.5f, smallW, stepH}, "+", false, Action::AdjustHoldoff,
                   1, theme::accent);
    cx2 += smallW + 10.0f;
    drawCaps("NOISE", cx2, row3Y, 7.8f, theme::textMuted, FontWeight::SemiBold, HAlign::Left,
             VAlign::Middle, 1.0f);
    cx2 += capsWidth("NOISE", 7.8f, FontWeight::SemiBold, 1.0f) + 5.0f;
    drawChoiceChip({cx2, row3Y - stepH * 0.5f, smallW, stepH}, "-", false, Action::AdjustMargin,
                   -1, theme::accent);
    cx2 += smallW + 2.0f;
    drawText(std::to_string(request_.trigger.margin), cx2 + 12.0f, row3Y + 0.5f,
             mono(9.6f, theme::textSecondary, FontWeight::Medium, HAlign::Center, VAlign::Middle));
    cx2 += 24.0f + 2.0f;
    drawChoiceChip({cx2, row3Y - stepH * 0.5f, smallW, stepH}, "+", false, Action::AdjustMargin,
                   1, theme::accent);

    backend_.fillRect({area.x, area.bottom(), area.w, 1.0f}, theme::borderSoft);
}

void App::drawMeasurements(const Layout& layout) {
    const Rect area = layout.metricsCard;
    backend_.fillRect({area.x, area.y, area.w, 1.0f}, theme::border);
    backend_.fillRect({area.x, area.bottom() - 1.0f, area.w, 1.0f}, theme::border);

    const bool fftMode = plotMode_ == PlotMode::Fft;
    auto drawEmpty = [&](const char* title, const char* hint) {
        drawText(title, area.x + 2.0f, area.centerY() - 9.0f,
                 sans(11.5f, theme::textSecondary, FontWeight::Medium, HAlign::Left,
                      VAlign::Middle));
        drawText(hint, area.x + 2.0f, area.centerY() + 10.0f,
                 sans(10.0f, theme::textFaint, FontWeight::Regular, HAlign::Left,
                      VAlign::Middle));
    };

    auto timeMetrics = [this](const Measurements& m, std::string values[4],
                              const char* labels[4]) {
        values[0] = formatSi(m.vpp, "V", 2);
        values[1] = formatSi(m.rms, "V", 2);
        values[2] = m.frequency > 0.0 ? formatSi(m.frequency, "Hz", 2)
                                      : std::string("\xE2\x80\x94");
        values[3] = formatSi(m.mean, "V", 3, true);
        labels[0] = "VPP";
        labels[1] = "RMS";
        labels[2] = "FREQUENCY";
        labels[3] = "MEAN";
    };

    if (fftMode) {
        const bool haveChannel =
            selected_ >= 0 && capture_ &&
            static_cast<size_t>(selected_) < capture_->channels.size();
        if (!haveChannel || !spectrum_.valid) {
            drawEmpty("No spectrum available", "Select a channel with visible samples");
            return;
        }
        const Channel& channel = capture_->channels[static_cast<size_t>(selected_)];
        const float halfW = area.w * 0.5f;
        const float halfH = area.h * 0.5f;
        backend_.fillRect({area.centerX() - 0.5f, area.y + 12.0f, 1.0f, area.h - 24.0f},
                          theme::borderSoft);
        backend_.fillRect({area.x, area.centerY() - 0.5f, area.w, 1.0f}, theme::borderSoft);
        std::string values[4] = {
            formatSi(spectrum_.peakFrequency, "Hz", 2),
            formatDbValue(spectrum_.peakDbv, 1, true),
            formatSi(spectrum_.resolutionHz, "Hz", 2),
            spectrumWindowName(spectrum_.window)};
        const char* labels[4] = {"PEAK FREQ", "PEAK LEVEL", "RESOLUTION", "WINDOW"};
        for (int cell = 0; cell < 4; ++cell) {
            const int column = cell % 2;
            const int rowIndex = cell / 2;
            const float cellX =
                area.x + static_cast<float>(column) * halfW + (column == 0 ? 2.0f : 14.0f);
            const float cellY = area.y + static_cast<float>(rowIndex) * halfH;
            const float labelY = cellY + halfH * 0.28f;
            const float valueY = cellY + halfH * 0.66f;
            backend_.fillRect({cellX, labelY - 1.0f, 8.0f, 2.0f}, channel.color);
            drawCaps(labels[cell], cellX + 14.0f, labelY, 8.4f, theme::textMuted,
                     FontWeight::SemiBold, HAlign::Left, VAlign::Middle, 1.15f);
            const float valueW = backend_.measureText(
                values[cell], mono(18.0f, theme::text, FontWeight::SemiBold, HAlign::Left,
                                   VAlign::Middle)).x;
            const float maxValueW = halfW - 22.0f;
            float fontSize = 18.0f;
            if (valueW > maxValueW && valueW > 0.0f) {
                fontSize = std::max(11.0f, fontSize * maxValueW / valueW);
            }
            drawText(values[cell], cellX, valueY,
                     mono(fontSize, theme::text, FontWeight::SemiBold, HAlign::Left,
                          VAlign::Middle));
        }
        return;
    }

    const std::vector<int> visibleChannels = rulerChannelIndices();
    if (visibleChannels.empty()) {
        drawEmpty("No visible channel", "Enable a channel to see its measurements");
        return;
    }

    if (visibleChannels.size() == 1) {
        const int index = visibleChannels[0];
        const Channel& channel = capture_->channels[static_cast<size_t>(index)];
        if (index < 0 || static_cast<size_t>(index) >= channelMeasurements_.size() ||
            !channelMeasurements_[static_cast<size_t>(index)].valid) {
            drawEmpty("No visible samples", "Move the time window onto captured data");
            return;
        }
        const Measurements& m = channelMeasurements_[static_cast<size_t>(index)];
        std::string values[4];
        const char* labels[4];
        timeMetrics(m, values, labels);
        const float halfW = area.w * 0.5f;
        const float halfH = area.h * 0.5f;
        backend_.fillRect({area.centerX() - 0.5f, area.y + 12.0f, 1.0f, area.h - 24.0f},
                          theme::borderSoft);
        backend_.fillRect({area.x, area.centerY() - 0.5f, area.w, 1.0f}, theme::borderSoft);
        for (int cell = 0; cell < 4; ++cell) {
            const int column = cell % 2;
            const int rowIndex = cell / 2;
            const float cellX =
                area.x + static_cast<float>(column) * halfW + (column == 0 ? 2.0f : 14.0f);
            const float cellY = area.y + static_cast<float>(rowIndex) * halfH;
            const float labelY = cellY + halfH * 0.28f;
            const float valueY = cellY + halfH * 0.66f;
            backend_.fillRect({cellX, labelY - 1.0f, 8.0f, 2.0f}, channel.color);
            drawCaps(labels[cell], cellX + 14.0f, labelY, 8.4f, theme::textMuted,
                     FontWeight::SemiBold, HAlign::Left, VAlign::Middle, 1.15f);
            const float valueW = backend_.measureText(
                values[cell], mono(18.0f, theme::text, FontWeight::SemiBold, HAlign::Left,
                                   VAlign::Middle)).x;
            const float maxValueW = halfW - 22.0f;
            float fontSize = 18.0f;
            if (valueW > maxValueW && valueW > 0.0f) {
                fontSize = std::max(11.0f, fontSize * maxValueW / valueW);
            }
            drawText(values[cell], cellX, valueY,
                     mono(fontSize, theme::text, FontWeight::SemiBold, HAlign::Left,
                          VAlign::Middle));
        }
        return;
    }

    // Multiple visible channels: one compact measurement block per channel so
    // every channel's VPP/RMS/FREQUENCY/MEAN is shown simultaneously.
    const float count = static_cast<float>(visibleChannels.size());
    const float blockH = area.h / count;
    const float halfW = area.w * 0.5f;
    const float headerH = std::clamp(blockH * 0.24f, 14.0f, 18.0f);
    for (size_t blockIndex = 0; blockIndex < visibleChannels.size(); ++blockIndex) {
        const int index = visibleChannels[blockIndex];
        const Channel& channel = capture_->channels[static_cast<size_t>(index)];
        const float blockY = area.y + static_cast<float>(blockIndex) * blockH;
        if (blockIndex > 0) {
            backend_.fillRect({area.x, blockY, area.w, 1.0f}, theme::borderSoft);
        }

        backend_.fillRect({area.x + 2.0f, blockY + 8.0f, 8.0f, 2.0f}, channel.color);
        drawText(channel.name, area.x + 15.0f, blockY + headerH * 0.56f,
                 mono(9.4f, channel.color,
                      index == selected_ ? FontWeight::Bold : FontWeight::SemiBold,
                      HAlign::Left, VAlign::Middle));

        const bool valid =
            index >= 0 && static_cast<size_t>(index) < channelMeasurements_.size() &&
            channelMeasurements_[static_cast<size_t>(index)].valid;
        std::string values[4];
        const char* labels[4];
        if (valid) {
            timeMetrics(channelMeasurements_[static_cast<size_t>(index)], values, labels);
        } else {
            for (std::string& value : values) {
                value = "\xE2\x80\x94";
            }
            labels[0] = "VPP";
            labels[1] = "RMS";
            labels[2] = "FREQUENCY";
            labels[3] = "MEAN";
        }

        const float gridTop = blockY + headerH;
        const float rowH = (blockH - headerH) * 0.5f;
        const float baseFont = std::clamp(rowH * 0.46f, 9.5f, 13.0f);
        for (int cell = 0; cell < 4; ++cell) {
            const int column = cell % 2;
            const int rowIndex = cell / 2;
            const float cellX =
                area.x + static_cast<float>(column) * halfW + (column == 0 ? 2.0f : 10.0f);
            const float cellY = gridTop + static_cast<float>(rowIndex) * rowH;
            const float labelY = cellY + rowH * 0.28f;
            const float valueY = cellY + rowH * 0.70f;
            drawCaps(labels[cell], cellX, labelY, 7.8f, theme::textMuted, FontWeight::SemiBold,
                     HAlign::Left, VAlign::Middle, 1.0f);
            const float maxValueW = halfW - 18.0f;
            const float valueW = backend_.measureText(
                values[cell], mono(baseFont, theme::text, FontWeight::SemiBold, HAlign::Left,
                                   VAlign::Middle)).x;
            float fontSize = baseFont;
            if (valueW > maxValueW && valueW > 0.0f) {
                fontSize = std::max(8.8f, fontSize * maxValueW / valueW);
            }
            drawText(values[cell], cellX, valueY,
                     mono(fontSize, theme::text, FontWeight::SemiBold, HAlign::Left,
                          VAlign::Middle));
        }
    }
}

void App::drawQuickControls(const Layout& layout) {
    const Rect area = layout.controlsCard;
    drawCaps("QUICK CONTROLS", area.x, area.y + 7.0f, 8.6f, theme::textMuted,
             FontWeight::SemiBold, HAlign::Left, VAlign::Middle, 1.3f);
    backend_.fillRect({area.x, area.y + 19.0f, area.w, 1.0f}, theme::borderSoft);

    struct Row {
        const char* key;
        const char* description;
    };
    const Row rows[] = {
        {"WHEEL", "Zoom time / frequency"},
        {"SHIFT + WHEEL", "Zoom voltage / dB"},
        {"DRAG CANVAS", "Pan the active view"},
        {"DRAG TRACE", "Move channel + ruler"},
        {"DOUBLE-CLICK", "Reset view"},
        {"A / AUTO", "Auto range time + voltage"},
        {"F", "Toggle FFT spectrum"},
        {"SPACE / S", "Run / pause / single"},
        {"X / Y / R", "Fit X / fit Y / reset"},
        {"1-4 / ESC", "Select / deselect channel"},
    };
    const int rowCount = static_cast<int>(sizeof(rows) / sizeof(rows[0]));
    const float top = area.y + 24.0f;
    const float rowH = std::clamp((area.h - 26.0f) / static_cast<float>(rowCount), 18.0f, 28.0f);
    const float firstCenter = top + rowH * 0.5f;

    for (int i = 0; i < rowCount; ++i) {
        const float cy = firstCenter + static_cast<float>(i) * rowH;
        drawCaps(rows[i].key, area.x, cy, 8.2f, theme::textSecondary, FontWeight::SemiBold,
                 HAlign::Left, VAlign::Middle, 0.85f);
        drawText(rows[i].description, area.x + 98.0f, cy + 0.5f,
                 sans(10.4f, theme::textMuted, FontWeight::Regular, HAlign::Left, VAlign::Middle));
    }
}

// ---------------------------------------------------------------------------
// Canvas card and plot
// ---------------------------------------------------------------------------

void App::drawCanvas(const Layout& layout, uint64_t /*nowNs*/) {
    ensureMinMaxCache();
    const Rect area = layout.canvasCard;
    const float cy = area.y + 20.0f;
    const float titleX = area.x;
    const bool fftMode = plotMode_ == PlotMode::Fft;
    const TextStyle titleStyle = sans(15.5f, theme::text, FontWeight::SemiBold, HAlign::Left,
                                      VAlign::Middle);
    drawText(fftMode ? "Spectrum" : "Waveform", titleX, cy, titleStyle);
    float cursorX = titleX +
                    backend_.measureText(fftMode ? "Spectrum" : "Waveform", titleStyle).x + 16.0f;
    backend_.drawLine({cursorX - 8.0f, cy - 8.0f}, {cursorX - 8.0f, cy + 8.0f}, theme::border, 1.0f);

    if (capture_) {
        const TextStyle readoutStyle = mono(10.0f, theme::textSecondary, FontWeight::Medium,
                                            HAlign::Left, VAlign::Middle);
        std::string xReadout;
        std::string yReadout;
        if (fftMode) {
            const std::string selectedName =
                selected_ >= 0 && static_cast<size_t>(selected_) < capture_->channels.size()
                    ? capture_->channels[static_cast<size_t>(selected_)].name
                    : std::string("--");
            xReadout = "FFT  " + selectedName + " \xC2\xB7 " +
                       (spectrum_.valid ? std::to_string(spectrum_.usedSamples) + " pts" : "--");
            yReadout = fftMode && spectrum_.valid
                           ? "Peak " + formatSi(spectrum_.peakFrequency, "Hz", 2) + "  " +
                                 formatDbValue(spectrum_.peakDbv, 1, true)
                           : "Hann";
        } else {
            // Report the actual major-grid spacing, not span/10 or span/8:
            // makeTicks snaps major lines to clean 1/2/5 steps. Minor lines are
            // 1/4 (step 2×10^n) or 1/5 of this major division.
            const AxisTicks xt = makeTicks(view_.xMin, view_.xMax, 10);
            const AxisTicks yt = makeTicks(view_.yMin, view_.yMax, 8);
            xReadout = "X " + formatSi(xt.majorStep, "s", 3) + " / div (major)";
            yReadout = "VIEW Y " + formatSi(yt.majorStep, "V", 3) + " / div (major)";
        }
        drawText(xReadout, cursorX, cy + 0.5f, readoutStyle);
        cursorX += backend_.measureText(xReadout, readoutStyle).x + 16.0f;
        drawText(yReadout, cursorX, cy + 0.5f, readoutStyle);
    }

    // Flat header actions aligned to the right edge.
    const float bh = 26.0f;
    const float by = cy - bh * 0.5f;
    const Rect resetRect{area.right() - 58.0f, by, 58.0f, bh};
    const Rect fitYRect{resetRect.x - 4.0f - 52.0f, by, 52.0f, bh};
    const Rect fitXRect{fitYRect.x - 4.0f - 52.0f, by, 52.0f, bh};
    const Rect fftRect{fitXRect.x - 8.0f - 54.0f, by, 54.0f, bh};
    const Rect autoRect{fftRect.x - 8.0f - 58.0f, by, 58.0f, bh};
    drawTextButton(autoRect, "AUTO", Action::AutoSet, true);
    drawTextButton(fftRect, fftMode ? "TIME" : "FFT", Action::ToggleFft, fftMode);
    drawTextButton(fitXRect, "FIT X", Action::FitX, false);
    drawTextButton(fitYRect, "FIT Y", Action::FitY, false);
    drawTextButton(resetRect, "RESET", Action::ResetView, false);

    backend_.fillRect({area.x, area.y + 43.0f, area.w, 1.0f}, theme::borderSoft);

    drawPlot(layout);
    drawOverview(layout);
}

void App::drawAxesAndGrid(const Layout& layout) {
    const Rect& plot = layout.plot;
    const AxisTicks xt = makeTicks(view_.xMin, view_.xMax, 10);
    const AxisTicks yt = makeTicks(view_.yMin, view_.yMax, 8);
    const std::vector<int> rulers = rulerChannelIndices();

    // Minor grid
    for (double t : xt.minor) {
        const float x = std::round(static_cast<float>(view_.xForTime(t, plot))) + 0.5f;
        if (x > plot.x + 1.0f && x < plot.right() - 1.0f) {
            backend_.drawLine({x, plot.y + 1.5f}, {x, plot.bottom() - 1.5f}, theme::gridMinor, 1.0f);
        }
    }
    for (double v : yt.minor) {
        const float y = std::round(static_cast<float>(view_.yForVoltage(v, plot))) + 0.5f;
        if (y > plot.y + 1.0f && y < plot.bottom() - 1.0f) {
            backend_.drawLine({plot.x + 1.5f, y}, {plot.right() - 1.5f, y}, theme::gridMinor, 1.0f);
        }
    }

    // Major grid
    for (double t : xt.major) {
        const float x = std::round(static_cast<float>(view_.xForTime(t, plot))) + 0.5f;
        if (x < plot.x + 1.0f || x > plot.right() - 1.0f) {
            continue;
        }
        const bool isZero = std::fabs(t) < xt.majorStep * 1e-6;
        backend_.drawLine({x, plot.y + 1.5f}, {x, plot.bottom() - 1.5f},
                          isZero ? theme::gridZero : theme::gridMajor, 1.0f);
    }
    for (double v : yt.major) {
        const float y = std::round(static_cast<float>(view_.yForVoltage(v, plot))) + 0.5f;
        if (y < plot.y + 1.0f || y > plot.bottom() - 1.0f) {
            continue;
        }
        const bool isZero = rulers.empty() && std::fabs(v) < yt.majorStep * 1e-6;
        backend_.drawLine({plot.x + 1.5f, y}, {plot.right() - 1.5f, y},
                          isZero ? theme::gridZero : theme::gridMajor, 1.0f);
    }

    // Per-channel zero reference lines (drawn in each channel's colour).
    for (int index : rulers) {
        const Channel& channel = capture_->channels[static_cast<size_t>(index)];
        const float zeroY = static_cast<float>(view_.yForVoltage(channel.offset, plot));
        if (zeroY <= plot.y + 1.0f || zeroY >= plot.bottom() - 1.0f) {
            continue;
        }
        const bool emphasized = index == selected_ || index == hoveredChannel_;
        backend_.drawDashedLine({plot.x + 1.5f, zeroY}, {plot.right() - 1.5f, zeroY},
                                channel.color.withAlpha(emphasized ? 0.34f : 0.16f), 1.0f,
                                5.0f, 5.0f);
    }

    // Tick marks and labels: time axis.
    const float timeMaxAbs = std::max(std::fabs(view_.xMin), std::fabs(view_.xMax));
    for (double t : xt.major) {
        const float x = static_cast<float>(view_.xForTime(t, plot));
        if (x < plot.x - 1.0f || x > plot.right() + 1.0f) {
            continue;
        }
        backend_.drawLine({x, plot.bottom()}, {x, plot.bottom() + 4.0f}, theme::borderStrong, 1.0f);
        const std::string label = formatTickValue(t, xt.majorStep, timeMaxAbs, true);
        drawText(label, x, plot.bottom() + 11.5f,
                 mono(10.0f, theme::textMuted, FontWeight::Medium, HAlign::Center, VAlign::Middle));
    }

    if (rulers.empty()) {
        // No visible channel: keep a neutral display-coordinate ruler.
        const double voltageMaxAbs = std::max(std::fabs(view_.yMin), std::fabs(view_.yMax));
        for (double v : yt.major) {
            const float y = static_cast<float>(view_.yForVoltage(v, plot));
            if (y < plot.y - 1.0f || y > plot.bottom() + 1.0f) {
                continue;
            }
            backend_.drawLine({plot.right(), y}, {plot.right() + 4.0f, y}, theme::borderStrong,
                              1.0f);
            const bool isZero = std::fabs(v) < yt.majorStep * 1e-6;
            const std::string label = formatTickValue(v, yt.majorStep, voltageMaxAbs, false);
            drawText(label, plot.right() + 11.0f, y,
                     mono(10.0f, isZero ? theme::textSecondary : theme::textMuted,
                          FontWeight::Medium, HAlign::Left, VAlign::Middle));
        }
        return;
    }

    // One independent ruler per visible channel. Tick marks align with the
    // actual major horizontal grid lines; each label is converted into that
    // channel's own voltage (grid voltage minus channel offset), so the top
    // Y .../div (major) applies to every ruler while the readings stay true.
    const size_t rulerCount = rulers.size();
    for (size_t ruler = 0; ruler < rulerCount; ++ruler) {
        const int index = rulers[ruler];
        if (!capture_ || index < 0 ||
            static_cast<size_t>(index) >= capture_->channels.size()) {
            continue;
        }
        const Channel& channel = capture_->channels[static_cast<size_t>(index)];
        const Rect column = rulerColumnRect(layout, ruler, rulerCount);
        const bool emphasized = index == selected_ || index == hoveredChannel_;
        if (ruler > 0) {
            backend_.drawLine({column.x, plot.y}, {column.x, plot.bottom()}, theme::borderSoft,
                              1.0f);
        }

        backend_.fillRect({column.x + 6.0f, plot.y + 3.0f,
                           std::max(8.0f, column.w - 12.0f), 1.5f},
                          channel.color.withAlpha(0.72f));
        const double channelMin = view_.yMin - channel.offset;
        const double channelMax = view_.yMax - channel.offset;
        const double channelMaxAbs =
            std::max(std::fabs(channelMin), std::fabs(channelMax));
        const VoltageTickFormat unitFormat = voltageTickFormat(channelMaxAbs);
        const std::string rulerTitle =
            channel.name + " \xC2\xB7 " + unitFormat.unit;
        drawText(rulerTitle, column.x + 7.0f, plot.y + 13.5f,
                 sans(9.2f, channel.color, FontWeight::Bold, HAlign::Left, VAlign::Middle));
        const float zeroY = static_cast<float>(view_.yForVoltage(channel.offset, plot));
        const bool zeroInLabelArea =
            zeroY > plot.y + 25.0f && zeroY <= plot.bottom() + 1.0f;
        const double nearestMajorIndex = std::round(channel.offset / yt.majorStep);
        const double nearestGridVoltage = nearestMajorIndex * yt.majorStep;
        const bool zeroOnGrid =
            std::fabs(channel.offset - nearestGridVoltage) < yt.majorStep * 1e-6;
        const float nearestGridY =
            static_cast<float>(view_.yForVoltage(nearestGridVoltage, plot));
        const bool zeroNeedsMarker = !zeroOnGrid && zeroInLabelArea;
        const bool replaceNearGridLabel =
            zeroNeedsMarker && std::fabs(nearestGridY - zeroY) < 18.0f;
        bool zeroLabelDrawn = false;
        for (double gridVoltage : yt.major) {
            const float y = static_cast<float>(view_.yForVoltage(gridVoltage, plot));
            if (y < plot.y - 1.0f || y > plot.bottom() + 1.0f) {
                continue;
            }
            const double channelVoltage = gridVoltage - channel.offset;
            const bool isZero = std::fabs(channelVoltage) < yt.majorStep * 1e-6;
            backend_.drawLine({column.x, y}, {column.x + 4.5f, y},
                              channel.color.withAlpha(emphasized ? 0.85f : 0.55f), 1.0f);
            if (y < plot.y + 25.0f) {
                continue; // channel header occupies the top of the ruler
            }
            if (replaceNearGridLabel &&
                std::fabs(gridVoltage - nearestGridVoltage) < yt.majorStep * 1e-6) {
                continue;
            }
            const std::string label =
                formatChannelTickValue(channelVoltage, yt.majorStep, channelMaxAbs);
            const Color labelColor = isZero ? channel.color
                                            : channel.color.withAlpha(emphasized ? 0.92f : 0.74f);
            drawText(label, column.x + 7.0f, y,
                     mono(9.4f, labelColor, isZero ? FontWeight::Bold : FontWeight::Medium,
                          HAlign::Left, VAlign::Middle));
            zeroLabelDrawn = zeroLabelDrawn || isZero;
        }

        // Offset is usually not an exact multiple of the major grid step; add
        // an explicit coloured 0 V marker so the zero reference stays visible.
        if (zeroNeedsMarker && !zeroLabelDrawn) {
            backend_.drawLine({column.x, zeroY}, {column.x + 6.0f, zeroY}, channel.color, 1.5f);
            drawText("0", column.x + 7.0f, zeroY,
                     mono(9.4f, channel.color, FontWeight::Bold, HAlign::Left, VAlign::Middle));
        }
    }
}

void App::drawPlot(const Layout& layout) {
    if (plotMode_ == PlotMode::Fft) {
        drawFftPlot(layout);
        return;
    }
    const Rect& plot = layout.plot;
    backend_.fillVerticalGradient(plot, 3.0f, theme::plotTop, theme::plotBottom);
    drawAxesAndGrid(layout);

    backend_.pushClip(plot.inset(1.0f));
    drawWaveforms(layout);
    drawRangeWarnings(layout);
    drawTriggerOverlay(layout);
    drawHoverOverlay(layout);
    backend_.popClip();

    backend_.strokeRoundedRect(plot, 3.0f, theme::plotBorder, 1.0f);
}

void App::drawWaveforms(const Layout& layout) {
    if (!capture_) {
        return;
    }
    const Rect& plot = layout.plot;
    const double sampleRate = capture_->sampleRate;
    const bool hasSelection =
        selected_ >= 0 && static_cast<size_t>(selected_) < capture_->channels.size() &&
        capture_->channels[static_cast<size_t>(selected_)].enabled;

    auto drawOne = [&](int index, bool selected, bool hovered) {
        const Channel& channel = capture_->channels[static_cast<size_t>(index)];
        if (!channel.enabled) {
            return;
        }
        const MinMaxTree* tree =
            index >= 0 && static_cast<size_t>(index) < minMaxCache_.size()
                ? &minMaxCache_[static_cast<size_t>(index)]
                : nullptr;
        const TraceGeometry trace = buildTraceGeometry(
            channel, view_, plot, sampleRate, 96.0f, pixelScale_, tree);
        if (trace.polyline.size() < 2 && trace.envelopeSegments.empty()) {
            return;
        }
        const Color color = channel.color;
        if (!trace.envelopeSegments.empty()) {
            // Standard oscilloscope peak-detect mode: independent solid
            // vertical min/max bars per physical pixel column, no feathering
            // and no cross-column connections.
            const float barThickness =
                std::max(trace.envelopeColumnWidth * 1.05f + 0.02f, 1.0f / pixelScale_);
            const float alpha = selected ? 1.0f
                                         : (hovered ? 1.0f : (hasSelection ? 0.86f : 0.96f));
            backend_.drawLineSegments(trace.envelopeSegments, color.withAlpha(alpha),
                                      barThickness);
            return;
        }
        if (trace.polyline.size() < 2) {
            return;
        }
        if (selected) {
            backend_.drawPolyline(trace.polyline, color.withAlpha(0.09f), 8.0f);
            backend_.drawPolyline(trace.polyline, color.withAlpha(0.19f), 4.2f);
            backend_.drawPolyline(trace.polyline, color, 2.2f);
        } else {
            const float coreAlpha = hovered ? 1.0f : (hasSelection ? 0.84f : 0.96f);
            if (hovered) {
                backend_.drawPolyline(trace.polyline, color.withAlpha(0.11f), 6.2f);
            }
            backend_.drawPolyline(trace.polyline, color.withAlpha(coreAlpha),
                                  hovered ? 2.0f : 1.65f);
        }
    };

    // Pass 1: everything that is neither selected nor hovered.
    for (int i = 0; i < static_cast<int>(capture_->channels.size()); ++i) {
        if (i == selected_ || i == hoveredChannel_) {
            continue;
        }
        drawOne(i, false, false);
    }
    // Pass 2: hovered trace (unless it is already the selected trace).
    if (hoveredChannel_ >= 0 && hoveredChannel_ != selected_) {
        drawOne(hoveredChannel_, false, true);
    }
    // Pass 3: selected trace on top.
    if (selected_ >= 0 && selected_ < static_cast<int>(capture_->channels.size())) {
        drawOne(selected_, true, hoveredChannel_ == selected_);
    }
}

void App::drawRangeWarnings(const Layout& layout) {
    if (!capture_ || plotMode_ != PlotMode::Time) {
        return;
    }
    const Rect& plot = layout.plot;
    const float minBandH = std::max(22.0f, plot.h * 0.038f);
    std::vector<std::string> highNames;
    std::vector<std::string> lowNames;
    bool highCanIncrease = false;
    bool lowCanIncrease = false;
    bool highHasBoundary = false;
    bool lowHasBoundary = false;
    float highBoundaryY = plot.y + 1.0f + minBandH;
    float lowBoundaryY = plot.bottom() - 1.0f - minBandH;
    constexpr uint16_t kMaxVdiv = kCaptureVdivChoicesMv[
        sizeof(kCaptureVdivChoicesMv) / sizeof(kCaptureVdivChoicesMv[0]) - 1];
    for (const Channel& channel : capture_->channels) {
        if (!channel.enabled || (!channel.outOfRangeHigh && !channel.outOfRangeLow)) {
            continue;
        }
        const int hw = channel.name == "CH0" ? 0 : (channel.name == "CH1" ? 1 : -1);
        uint16_t vdiv = 0;
        if (hw >= 0) {
            vdiv = request_.channels[hw].vdivMv;
            if (vdiv == 0) {
                vdiv = request_.vdivMv ? request_.vdivMv : 1000;
            }
        }
        const bool canIncrease = hw >= 0 && vdiv < kMaxVdiv;
        if (channel.outOfRangeHigh) {
            highNames.push_back(channel.name);
            highCanIncrease = highCanIncrease || canIncrease;
            if (channel.inputRangeKnown) {
                const float y = static_cast<float>(
                    view_.yForVoltage(channel.inputLimitHighVolts + channel.offset, plot));
                if (std::isfinite(y)) {
                    highBoundaryY = highHasBoundary ? std::max(highBoundaryY, y) : y;
                    highHasBoundary = true;
                }
            }
        }
        if (channel.outOfRangeLow) {
            lowNames.push_back(channel.name);
            lowCanIncrease = lowCanIncrease || canIncrease;
            if (channel.inputRangeKnown) {
                const float y = static_cast<float>(
                    view_.yForVoltage(channel.inputLimitLowVolts + channel.offset, plot));
                if (std::isfinite(y)) {
                    lowBoundaryY = lowHasBoundary ? std::min(lowBoundaryY, y) : y;
                    lowHasBoundary = true;
                }
            }
        }
    }
    if (highNames.empty() && lowNames.empty()) {
        return;
    }

    auto drawBand = [&](bool highSide, const std::vector<std::string>& names,
                        bool canIncrease, bool hasBoundary, float boundaryY) {
        if (names.empty()) {
            return;
        }
        // Extend the warning over the whole out-of-range region: from the plot
        // edge down/up to the actual ADC usable-range boundary (clipping level).
        float bandTop = plot.y + 1.0f;
        float bandBottom = plot.bottom() - 1.0f;
        if (highSide) {
            const float limit = hasBoundary ? boundaryY : plot.y + 1.0f + minBandH;
            bandBottom = std::clamp(limit, plot.y + 1.0f + minBandH, plot.bottom() - 1.0f);
        } else {
            const float limit = hasBoundary ? boundaryY : plot.bottom() - 1.0f - minBandH;
            bandTop = std::clamp(limit, plot.y + 1.0f, plot.bottom() - 1.0f - minBandH);
        }
        const Rect band{plot.x + 1.0f, bandTop, plot.w - 2.0f, std::max(1.0f, bandBottom - bandTop)};
        backend_.fillRect(band, theme::danger.withAlpha(0.16f));
        backend_.fillRect({band.x,
                           highSide ? band.bottom() - 1.0f : band.y,
                           band.w, 1.0f},
                          theme::danger.withAlpha(0.55f));

        std::string joined;
        for (size_t i = 0; i < names.size(); ++i) {
            if (i > 0) {
                joined += ", ";
            }
            joined += names[i];
        }
        std::string label = joined + (highSide ? " HIGH" : " LOW") + " OUT OF RANGE";
        if (canIncrease) {
            label += "  \xC2\xB7  CLICK TO RAISE INPUT RANGE";
        } else {
            label += "  \xC2\xB7  AT MAX INPUT RANGE";
        }
        const TextStyle style = mono(9.4f, Color::fromHex(0xFFB0B0), FontWeight::SemiBold,
                                     HAlign::Left, VAlign::Middle);
        const float textW = backend_.measureText(label, style).x;
        const float pillW = textW + 16.0f;
        const float pillH = 18.0f;
        const float inset = std::min(4.0f, std::max(0.0f, (band.h - pillH) * 0.5f));
        const Rect pill{plot.right() - 10.0f - pillW,
                        highSide ? band.y + inset : band.bottom() - pillH - inset,
                        pillW, pillH};
        backend_.fillRoundedRect(pill, 3.0f, Color::fromHex(0x16080A, 245));
        drawText(label, pill.x + 8.0f, pill.centerY() + 0.5f, style);
        if (canIncrease) {
            addTarget(Action::FixClippedRange, pill);
        }
    };
    drawBand(true, highNames, highCanIncrease, highHasBoundary, highBoundaryY);
    drawBand(false, lowNames, lowCanIncrease, lowHasBoundary, lowBoundaryY);
}

void App::drawTriggerOverlay(const Layout& layout) {
    triggerLevelHit_ = Rect{};
    triggerPositionHit_ = Rect{};
    if (!capture_ || capture_->channels.empty() || plotMode_ != PlotMode::Time) {
        return;
    }
    const Rect& plot = layout.plot;
    const int trigIndex = std::clamp(triggerChannelIndex(), 0,
                                     static_cast<int>(capture_->channels.size()) - 1);
    const Color color = capture_->channels[static_cast<size_t>(trigIndex)].color;
    const bool autoMode = request_.trigger.source == TriggerSource::Auto;

    const double duration = capture_->duration();
    const double triggerTime = duration * static_cast<double>(request_.trigger.positionPercent) / 100.0;
    const float markerX = static_cast<float>(view_.xForTime(triggerTime, plot));
    if (markerX >= plot.x - 1.0f && markerX <= plot.right() + 1.0f) {
        const float x = std::clamp(markerX, plot.x + 1.0f, plot.right() - 1.0f);
        backend_.drawDashedLine({x, plot.y + 2.0f}, {x, plot.bottom() - 2.0f},
                                color.withAlpha(autoMode ? 0.14f : 0.24f), 1.0f, 3.0f, 5.0f);
        backend_.fillTriangle({x - 5.0f, plot.y + 1.0f}, {x + 5.0f, plot.y + 1.0f},
                              {x, plot.y + 9.0f}, color.withAlpha(autoMode ? 0.65f : 0.95f));
        triggerPositionHit_ = Rect{x - 7.0f, plot.y, 14.0f, 18.0f};
    }

    const double displayedLevel = request_.trigger.levelVolts + triggerChannelOffset();
    const float lineY = static_cast<float>(view_.yForVoltage(displayedLevel, plot));
    if (lineY >= plot.y + 2.0f && lineY <= plot.bottom() - 2.0f) {
        backend_.drawDashedLine({plot.x + 1.0f, lineY}, {plot.right() - 1.0f, lineY},
                                color.withAlpha(autoMode ? 0.45f : 0.75f), 1.2f, 6.0f, 4.0f);
        const std::string text = "T " + formatFixedVoltage(request_.trigger.levelVolts, 2, true);
        const TextStyle style = mono(9.4f, color.withAlpha(0.95f), FontWeight::SemiBold,
                                     HAlign::Left, VAlign::Middle);
        const float textW = backend_.measureText(text, style).x;
        const float tx = plot.x + 9.0f;
        float ty = lineY - 10.0f;
        if (ty < plot.y + 14.0f) {
            ty = lineY + 12.0f;
        }
        backend_.fillRect({tx - 3.0f, ty - 7.0f, textW + 8.0f, 14.0f},
                          Color::fromHex(0x0A111D, 220));
        drawText(text, tx + 1.0f, ty, style);
        triggerLevelHit_ = Rect{plot.x + 1.0f, lineY - 6.0f, plot.w - 2.0f, 12.0f};
    } else {
        // Trigger level is outside the current Y range: keep a visible pill at
        // the top/bottom edge; clicking it jumps the level to the signal's
        // visible midpoint so the line can be found and dragged again.
        const bool above = lineY < plot.y;
        const std::string text =
            "T " + formatFixedVoltage(request_.trigger.levelVolts, 2, true) +
            "  \xC2\xB7  CLICK TO FIT SIGNAL";
        const TextStyle style = mono(9.6f, color, FontWeight::SemiBold, HAlign::Left,
                                     VAlign::Middle);
        const float textW = backend_.measureText(text, style).x;
        const float pillW = textW + 34.0f;
        const float pillH = 20.0f;
        const Rect pill{plot.x + 10.0f, above ? plot.y + 6.0f : plot.bottom() - pillH - 6.0f,
                        pillW, pillH};
        backend_.fillRoundedRect(pill, 3.0f, Color::fromHex(0x0A111D, 245));
        backend_.fillRect({pill.x, pill.y, 2.5f, pill.h}, color);
        const float arrowY = pill.centerY();
        if (above) {
            backend_.fillTriangle({pill.x + 9.0f, arrowY - 3.5f},
                                  {pill.x + 19.0f, arrowY - 3.5f},
                                  {pill.x + 14.0f, arrowY + 4.0f}, color);
        } else {
            backend_.fillTriangle({pill.x + 9.0f, arrowY + 3.5f},
                                  {pill.x + 19.0f, arrowY + 3.5f},
                                  {pill.x + 14.0f, arrowY - 4.0f}, color);
        }
        drawText(text, pill.x + 25.0f, pill.centerY() + 0.5f, style);
        addTarget(Action::AutoTriggerLevel, pill);
    }
}

void App::drawHoverOverlay(const Layout& layout) {
    if (!capture_ || capture_->channels.empty()) {
        return;
    }
    const Rect& plot = layout.plot;

    if (dragMode_ == DragMode::MoveChannel && dragChannel_ >= 0 &&
        static_cast<size_t>(dragChannel_) < capture_->channels.size()) {
        const Channel& channel = capture_->channels[static_cast<size_t>(dragChannel_)];
        const float baseY = static_cast<float>(view_.yForVoltage(channel.offset, plot));
        if (baseY > plot.y && baseY < plot.bottom()) {
            backend_.drawDashedLine({plot.x + 2.0f, baseY}, {plot.right() - 2.0f, baseY},
                                    channel.color.withAlpha(0.32f), 1.0f, 5.0f, 5.0f);
        }

        const std::string label = channel.name + "   OFFSET " +
                                  formatFixedVoltage(channel.offset, 3, true);
        const TextStyle style = mono(10.4f, theme::text, FontWeight::Medium, HAlign::Left,
                                     VAlign::Middle);
        const Vec2 size = backend_.measureText(label, style);
        const float boxW = 14.0f + 9.0f + 4.5f + size.x + 13.0f;
        const float boxH = 27.0f;
        float bx = mouse_.x + 18.0f;
        if (bx + boxW > plot.right() - 8.0f) {
            bx = mouse_.x - 18.0f - boxW;
        }
        bx = std::clamp(bx, plot.x + 8.0f, std::max(plot.x + 8.0f, plot.right() - 8.0f - boxW));
        float by = mouse_.y - 42.0f;
        if (by < plot.y + 8.0f) {
            by = mouse_.y + 20.0f;
        }
        by = std::clamp(by, plot.y + 8.0f, std::max(plot.y + 8.0f, plot.bottom() - 8.0f - boxH));
        backend_.fillRoundedRect({bx, by, boxW, boxH}, 3.5f, Color::fromHex(0x0B1421, 250));
        backend_.strokeRoundedRect({bx, by, boxW, boxH}, 3.5f, channel.color.withAlpha(0.62f), 1.0f);
        backend_.fillCircle({bx + 15.0f, by + boxH * 0.5f}, 3.6f, channel.color);
        drawText(label, bx + 25.0f, by + boxH * 0.5f + 0.5f, style);
        return;
    }

    if (dragMode_ != DragMode::None || !plot.contains(mouse_)) {
        return;
    }

    const double duration = capture_->duration();
    const double time = view_.timeAtX(mouse_.x, plot);
    if (time < 0.0 || time > duration) {
        return;
    }
    const size_t sampleCount = capture_->sampleCount();
    if (sampleCount == 0) {
        return;
    }
    const double sampleRate = capture_->sampleRate;
    const long long sampleIndex = std::clamp(
        static_cast<long long>(std::llround(time * sampleRate)), 0LL,
        static_cast<long long>(sampleCount - 1));
    const double snappedTime = static_cast<double>(sampleIndex) / sampleRate;
    const float sx = static_cast<float>(view_.xForTime(snappedTime, plot));

    backend_.drawDashedLine({sx, plot.y + 2.0f}, {sx, plot.bottom() - 2.0f},
                            Color(255, 255, 255, 38), 1.0f, 4.0f, 4.0f);

    struct Row {
        int channel = -1;
        float screenY = 0.0f;
        bool inside = false;
        std::string name;
        std::string value;
        double voltage = 0.0;
    };
    std::vector<Row> rows;
    rows.reserve(capture_->channels.size());
    float maxNameW = 0.0f;
    float maxValueW = 0.0f;
    const TextStyle nameStyle = sans(10.6f, theme::textSecondary, FontWeight::Medium, HAlign::Left,
                                     VAlign::Middle);
    const TextStyle valueStyle = mono(10.4f, theme::text, FontWeight::Medium, HAlign::Right,
                                      VAlign::Middle);
    for (size_t i = 0; i < capture_->channels.size(); ++i) {
        const Channel& channel = capture_->channels[i];
        if (!channel.enabled || static_cast<size_t>(sampleIndex) >= channel.samples.size()) {
            continue;
        }
        const double voltage =
            static_cast<double>(channel.samples[static_cast<size_t>(sampleIndex)]);
        const float sy = static_cast<float>(view_.yForVoltage(voltage + channel.offset, plot));
        Row row;
        row.channel = static_cast<int>(i);
        row.screenY = sy;
        row.inside = sy >= plot.y && sy <= plot.bottom();
        row.name = channel.name;
        row.value = formatSi(voltage, "V", 3, true);
        row.voltage = voltage;
        maxNameW = std::max(maxNameW, backend_.measureText(row.name, nameStyle).x);
        maxValueW = std::max(maxValueW, backend_.measureText(row.value, valueStyle).x);
        rows.push_back(std::move(row));
    }

    // Markers on every visible trace at the inspected sample.
    for (const Row& row : rows) {
        if (!row.inside) {
            continue;
        }
        const Channel& channel = capture_->channels[static_cast<size_t>(row.channel)];
        const bool emphasized = row.channel == hoveredChannel_ || row.channel == selected_;
        backend_.fillCircle({sx, row.screenY}, emphasized ? 5.0f : 4.3f,
                            Color::fromHex(0x0A111D, 255));
        backend_.strokeCircle({sx, row.screenY}, emphasized ? 4.1f : 3.5f, channel.color,
                              emphasized ? 1.8f : 1.5f);
        backend_.fillCircle({sx, row.screenY}, emphasized ? 1.9f : 1.5f, channel.color);
    }

    const std::string header = "t = " + formatSi(snappedTime, "s", 3);
    const TextStyle headerStyle = mono(10.4f, theme::textSecondary, FontWeight::SemiBold,
                                       HAlign::Left, VAlign::Middle);
    const float headerW = backend_.measureText(header, headerStyle).x;
    const float rowH = 17.5f;
    const float boxW = std::max(headerW + 28.0f,
                                14.0f + 7.0f + maxNameW + 18.0f + maxValueW + 14.0f);
    const float boxH = 34.0f + static_cast<float>(rows.size()) * rowH + 4.0f;

    float bx = mouse_.x + 18.0f;
    if (bx + boxW > plot.right() - 8.0f) {
        bx = mouse_.x - 18.0f - boxW;
    }
    bx = std::clamp(bx, plot.x + 8.0f, std::max(plot.x + 8.0f, plot.right() - 8.0f - boxW));
    float by = mouse_.y - boxH - 16.0f;
    if (by < plot.y + 8.0f) {
        by = mouse_.y + 20.0f;
    }
    by = std::clamp(by, plot.y + 8.0f, std::max(plot.y + 8.0f, plot.bottom() - 8.0f - boxH));

    const Rect box{bx, by, boxW, boxH};
    backend_.fillRoundedRect(box, 3.5f, Color::fromHex(0x0B1421, 250));
    backend_.strokeRoundedRect(box, 3.5f, theme::borderStrong, 1.0f);
    backend_.fillRect({box.x + 1.0f, box.y + 1.0f, 34.0f, 1.5f}, alpha(theme::accent, 0.8f));
    drawText(header, bx + 14.0f, by + 17.0f, headerStyle);
    backend_.drawLine({bx + 12.0f, by + 29.5f}, {bx + boxW - 12.0f, by + 29.5f},
                      Color(255, 255, 255, 16), 1.0f);

    float rowY = by + 39.0f;
    for (const Row& row : rows) {
        const Channel& channel = capture_->channels[static_cast<size_t>(row.channel)];
        backend_.fillCircle({bx + 17.5f, rowY}, 2.7f, channel.color);
        drawText(row.name, bx + 25.0f, rowY,
                 row.channel == hoveredChannel_
                     ? sans(10.6f, theme::text, FontWeight::SemiBold, HAlign::Left, VAlign::Middle)
                     : nameStyle);
        drawText(row.value, bx + boxW - 14.0f, rowY + 0.5f, valueStyle);
        rowY += rowH;
    }
}

void App::drawFftAxesAndGrid(const Layout& layout) {
    const Rect& plot = layout.plot;
    const Viewport& vp = fftView_;
    const AxisTicks xt = makeTicks(vp.xMin, vp.xMax, 8);
    const AxisTicks yt = makeTicks(vp.yMin, vp.yMax, 8);

    for (double f : xt.minor) {
        const float x = std::round(static_cast<float>(vp.xForTime(f, plot))) + 0.5f;
        if (x > plot.x + 1.0f && x < plot.right() - 1.0f) {
            backend_.drawLine({x, plot.y + 1.5f}, {x, plot.bottom() - 1.5f}, theme::gridMinor, 1.0f);
        }
    }
    for (double db : yt.minor) {
        const float y = std::round(static_cast<float>(vp.yForVoltage(db, plot))) + 0.5f;
        if (y > plot.y + 1.0f && y < plot.bottom() - 1.0f) {
            backend_.drawLine({plot.x + 1.5f, y}, {plot.right() - 1.5f, y}, theme::gridMinor, 1.0f);
        }
    }
    for (double f : xt.major) {
        const float x = std::round(static_cast<float>(vp.xForTime(f, plot))) + 0.5f;
        if (x < plot.x + 1.0f || x > plot.right() - 1.0f) {
            continue;
        }
        backend_.drawLine({x, plot.y + 1.5f}, {x, plot.bottom() - 1.5f}, theme::gridMajor, 1.0f);
    }
    for (double db : yt.major) {
        const float y = std::round(static_cast<float>(vp.yForVoltage(db, plot))) + 0.5f;
        if (y < plot.y + 1.0f || y > plot.bottom() - 1.0f) {
            continue;
        }
        const bool isZero = std::fabs(db) < yt.majorStep * 1e-6;
        backend_.drawLine({plot.x + 1.5f, y}, {plot.right() - 1.5f, y},
                          isZero ? theme::gridZero : theme::gridMajor, 1.0f);
    }

    const float freqMaxAbs = static_cast<float>(std::max(std::fabs(vp.xMin), std::fabs(vp.xMax)));
    for (double f : xt.major) {
        const float x = static_cast<float>(vp.xForTime(f, plot));
        if (x < plot.x - 1.0f || x > plot.right() + 1.0f) {
            continue;
        }
        backend_.drawLine({x, plot.bottom()}, {x, plot.bottom() + 4.0f}, theme::borderStrong, 1.0f);
        const std::string label = formatFrequencyTick(f, xt.majorStep, freqMaxAbs);
        drawText(label, x, plot.bottom() + 11.5f,
                 mono(10.0f, theme::textMuted, FontWeight::Medium, HAlign::Center, VAlign::Middle));
    }
    for (double db : yt.major) {
        const float y = static_cast<float>(vp.yForVoltage(db, plot));
        if (y < plot.y - 1.0f || y > plot.bottom() + 1.0f) {
            continue;
        }
        backend_.drawLine({plot.right(), y}, {plot.right() + 4.0f, y}, theme::borderStrong, 1.0f);
        const bool isZero = std::fabs(db) < yt.majorStep * 1e-6;
        drawText(formatDbTick(db, yt.majorStep), plot.right() + 11.0f, y,
                 mono(10.0f, isZero ? theme::textSecondary : theme::textMuted, FontWeight::Medium,
                      HAlign::Left, VAlign::Middle));
    }
}

void App::drawFftPlot(const Layout& layout) {
    const Rect& plot = layout.plot;
    backend_.fillVerticalGradient(plot, 3.0f, theme::plotTop, theme::plotBottom);
    drawFftAxesAndGrid(layout);
    backend_.pushClip(plot.inset(1.0f));

    if (spectrum_.valid && capture_ && selected_ >= 0 &&
        static_cast<size_t>(selected_) < capture_->channels.size()) {
        const Channel& channel = capture_->channels[static_cast<size_t>(selected_)];
        const Color color = channel.enabled ? channel.color : theme::textFaint;
        const Viewport& vp = fftView_;
        const auto& freqs = spectrum_.freqHz;
        const auto& dbv = spectrum_.dbv;
        auto mapY = [&](double db) {
            const double y = vp.yForVoltage(db, plot);
            return static_cast<float>(std::clamp(y, static_cast<double>(plot.y) - 96.0,
                                                 static_cast<double>(plot.bottom()) + 96.0));
        };

        auto lo = std::lower_bound(freqs.begin(), freqs.end(), static_cast<float>(vp.xMin));
        auto hi = std::upper_bound(freqs.begin(), freqs.end(), static_cast<float>(vp.xMax));
        size_t first = static_cast<size_t>(lo - freqs.begin());
        size_t last = static_cast<size_t>(hi - freqs.begin());
        if (last > first) {
            std::vector<Vec2> points;
            const size_t count = last - first;
            if (count <= static_cast<size_t>(plot.w * 2.0f)) {
                points.reserve(count);
                for (size_t i = first; i < last; ++i) {
                    points.push_back({static_cast<float>(vp.xForTime(freqs[i], plot)),
                                      mapY(dbv[i])});
                }
            } else {
                const int columns = std::max(1, static_cast<int>(std::ceil(plot.w)));
                points.reserve(static_cast<size_t>(columns));
                const double resolution = std::max(spectrum_.resolutionHz, 1e-9);
                for (int col = 0; col < columns; ++col) {
                    const double f0 = vp.xMin + vp.spanX() * col / columns;
                    const double f1 = vp.xMin + vp.spanX() * (col + 1) / columns;
                    const size_t k0 = std::clamp(static_cast<size_t>(std::floor(f0 / resolution)),
                                                 first, last);
                    const size_t k1 = std::clamp(
                        static_cast<size_t>(std::ceil(f1 / resolution)) + 1, first, last);
                    if (k0 >= k1) {
                        continue;
                    }
                    float peak = dbv[k0];
                    for (size_t k = k0 + 1; k < k1; ++k) {
                        peak = std::max(peak, dbv[k]);
                    }
                    points.push_back(
                        {static_cast<float>(plot.x + (col + 0.5) / columns * plot.w),
                         mapY(peak)});
                }
            }
            if (points.size() >= 2) {
                backend_.drawPolyline(points, color.withAlpha(0.10f), 6.5f);
                backend_.drawPolyline(points, color.withAlpha(0.22f), 3.2f);
                backend_.drawPolyline(points, color, 1.9f);
            }
        }

        // Peak marker and label when the peak is inside the current frequency window.
        if (spectrum_.peakFrequency >= vp.xMin && spectrum_.peakFrequency <= vp.xMax) {
            const float px = static_cast<float>(vp.xForTime(spectrum_.peakFrequency, plot));
            const float py = static_cast<float>(vp.yForVoltage(spectrum_.peakDbv, plot));
            if (py >= plot.y && py <= plot.bottom()) {
                backend_.fillCircle({px, py}, 4.6f, Color::fromHex(0x0A111D, 255));
                backend_.strokeCircle({px, py}, 3.6f, color, 1.7f);
                backend_.fillCircle({px, py}, 1.6f, color);
                const std::string label =
                    formatSi(spectrum_.peakFrequency, "Hz", 2) + "  " +
                    formatDbValue(spectrum_.peakDbv, 1, true);
                const TextStyle style = mono(9.8f, theme::text, FontWeight::Medium, HAlign::Left,
                                             VAlign::Middle);
                const float textW = backend_.measureText(label, style).x;
                float bx = px + 12.0f;
                if (bx + textW + 14.0f > plot.right() - 6.0f) {
                    bx = px - 12.0f - textW - 14.0f;
                }
                bx = std::clamp(bx, plot.x + 6.0f,
                                std::max(plot.x + 6.0f, plot.right() - textW - 20.0f));
                float by = py - 26.0f;
                if (by < plot.y + 8.0f) {
                    by = py + 12.0f;
                }
                const Rect labelBox{bx, by, textW + 14.0f, 20.0f};
                backend_.fillRoundedRect(labelBox, 3.5f, Color::fromHex(0x0B1421, 245));
                backend_.strokeRoundedRect(labelBox, 3.5f, color.withAlpha(0.5f), 1.0f);
                drawText(label, bx + 7.0f, by + 10.5f, style);
            }
        }

        // Secondary spectral peaks (for example harmonics): compact markers so
        // the display is useful without needing a separate peak table.
        int secondary = 0;
        float lastLabelX = -1e9f;
        float lastLabelY = -1e9f;
        for (const SpectrumPeak& peak : spectrum_.peaks) {
            if (secondary >= 3) {
                break;
            }
            if (std::fabs(peak.frequencyHz - spectrum_.peakFrequency) <=
                std::max(spectrum_.resolutionHz * 1.5, 1e-9)) {
                continue;
            }
            if (peak.frequencyHz < vp.xMin || peak.frequencyHz > vp.xMax) {
                continue;
            }
            const float px = static_cast<float>(vp.xForTime(peak.frequencyHz, plot));
            const float py = static_cast<float>(vp.yForVoltage(peak.dbv, plot));
            if (py < plot.y + 4.0f || py > plot.bottom() - 4.0f ||
                px < plot.x + 6.0f || px > plot.right() - 6.0f) {
                continue;
            }
            backend_.drawDashedLine({px, py + 4.0f}, {px, plot.bottom() - 2.0f},
                                    color.withAlpha(0.14f), 1.0f, 3.0f, 5.0f);
            backend_.fillCircle({px, py}, 3.0f, Color::fromHex(0x0A111D, 255));
            backend_.strokeCircle({px, py}, 2.4f, color.withAlpha(0.84f), 1.25f);
            const std::string label = formatSi(peak.frequencyHz, "Hz", 2);
            const TextStyle style = mono(9.2f, color.withAlpha(0.88f), FontWeight::Medium,
                                         HAlign::Left, VAlign::Middle);
            const float textW = backend_.measureText(label, style).x;
            float bx = px + 8.0f;
            if (bx + textW + 10.0f > plot.right() - 6.0f) {
                bx = px - 8.0f - textW - 10.0f;
            }
            float by = py - 17.0f;
            if (by < plot.y + 6.0f) {
                by = py + 6.0f;
            }
            if (std::fabs(bx - lastLabelX) < 34.0f &&
                std::fabs(by - lastLabelY) < 16.0f) {
                by = lastLabelY + 18.0f;
                if (by + 17.0f > plot.bottom() - 4.0f) {
                    continue;
                }
            }
            lastLabelX = bx;
            lastLabelY = by;
            const Rect box{bx, by, textW + 10.0f, 17.0f};
            backend_.fillRoundedRect(box, 2.5f, Color::fromHex(0x0B1421, 210));
            drawText(label, bx + 5.0f, by + 8.5f, style);
            ++secondary;
        }
    } else {
        drawText("No spectrum data — select a channel with visible samples", plot.centerX(),
                 plot.centerY(),
                 sans(11.5f, theme::textMuted, FontWeight::Regular, HAlign::Center,
                      VAlign::Middle));
    }

    // FFT option chips: window function cycle and live spectrum averaging.
    {
        static const char* windowLabels[] = {"HANN", "HAMM", "BLACK", "RECT"};
        const int windowIndex = std::clamp(static_cast<int>(fftWindow_), 0, 3);
        const float chipH = 24.0f;
        const Rect avgChip{plot.right() - 12.0f - 48.0f, plot.y + 10.0f, 48.0f, chipH};
        const Rect winChip{avgChip.x - 6.0f - 64.0f, plot.y + 10.0f, 64.0f, chipH};
        drawChoiceChip(winChip, windowLabels[windowIndex], false, Action::CycleFftWindow, 0,
                       theme::accent);
        drawChoiceChip(avgChip, "AVG", fftAverage_, Action::ToggleFftAverage, 0, theme::accent);
    }
    backend_.popClip();
    backend_.strokeRoundedRect(plot, 3.0f, theme::plotBorder, 1.0f);
}

// ---------------------------------------------------------------------------
// Overview minimap
// ---------------------------------------------------------------------------

void App::drawFftOverview(const Layout& layout) {
    const Rect& box = layout.overview;
    const float hy = layout.overviewHeader.centerY();
    drawCaps("SPECTRUM", box.x + 2.0f, hy, 9.0f, theme::textMuted, FontWeight::SemiBold,
             HAlign::Left, VAlign::Middle, 1.3f);
    const float labelW = capsWidth("SPECTRUM", 9.0f, FontWeight::SemiBold, 1.3f);
    drawText("Wheel: zoom frequency  \xC2\xB7  Shift+wheel: level  \xC2\xB7  Drag: pan",
             box.x + 2.0f + labelW + 14.0f, hy,
             sans(10.2f, theme::textFaint, FontWeight::Regular, HAlign::Left, VAlign::Middle));
    if (spectrum_.valid) {
        std::string info = std::string(spectrumWindowName(spectrum_.window));
        if (fftAverage_) {
            info += " \xC2\xB7 AVG";
        }
        info += "  \xC2\xB7  " + std::to_string(spectrum_.usedSamples) + " pts  \xC2\xB7  bin " +
                formatSi(spectrum_.resolutionHz, "Hz", 2);
        drawText(info, box.right() - 2.0f, hy,
                 mono(9.6f, theme::textMuted, FontWeight::Medium, HAlign::Right, VAlign::Middle));
    }

    backend_.fillVerticalGradient(box, 2.5f, theme::overviewTop, theme::overviewBottom);
    backend_.strokeRoundedRect(box, 2.5f, theme::border, 1.0f);
    if (!spectrum_.valid || spectrum_.freqHz.size() < 2) {
        return;
    }

    const Rect inner = box.inset(2.0f);
    const double nyquist = static_cast<double>(spectrum_.freqHz.back());
    double minDb = -160.0;
    for (float v : spectrum_.dbv) {
        minDb = std::min(minDb, static_cast<double>(v));
    }
    const double maxDb = std::max(10.0, spectrum_.peakDbv + 8.0);
    const Viewport full{0.0, nyquist, minDb, maxDb};
    const Viewport& current = fftView_;

    backend_.pushClip(inner);
    std::vector<Vec2> points;
    const size_t n = spectrum_.freqHz.size();
    const size_t maxPoints = static_cast<size_t>(std::max(1.0f, box.w * 2.0f));
    if (n <= maxPoints) {
        points.reserve(n);
        for (size_t i = 0; i < n; ++i) {
            points.push_back({static_cast<float>(full.xForTime(spectrum_.freqHz[i], inner)),
                              static_cast<float>(full.yForVoltage(spectrum_.dbv[i], inner))});
        }
    } else {
        const int columns = std::max(1, static_cast<int>(box.w));
        points.reserve(static_cast<size_t>(columns));
        for (int col = 0; col < columns; ++col) {
            const size_t k0 = static_cast<size_t>(static_cast<double>(col) / columns * (n - 1));
            const size_t k1 = static_cast<size_t>(static_cast<double>(col + 1) / columns * (n - 1)) + 1;
            float peak = spectrum_.dbv[k0];
            for (size_t k = k0 + 1; k < std::min(k1, n); ++k) {
                peak = std::max(peak, spectrum_.dbv[k]);
            }
            points.push_back({static_cast<float>(inner.x + (col + 0.5f) / columns * inner.w),
                              static_cast<float>(full.yForVoltage(peak, inner))});
        }
    }
    if (capture_ && selected_ >= 0 &&
        static_cast<size_t>(selected_) < capture_->channels.size()) {
        const Color color = capture_->channels[static_cast<size_t>(selected_)].color;
        backend_.drawPolyline(points, color.withAlpha(0.82f), 1.25f);
        const float x0 = inner.x + static_cast<float>(std::clamp(current.xMin / nyquist, 0.0, 1.0)) * inner.w;
        const float x1 = inner.x + static_cast<float>(std::clamp(current.xMax / nyquist, 0.0, 1.0)) * inner.w;
        const Color dimColor(4, 8, 14, 140);
        if (x0 > inner.x) {
            backend_.fillRect({inner.x, inner.y, x0 - inner.x, inner.h}, dimColor);
        }
        if (x1 < inner.right()) {
            backend_.fillRect({x1, inner.y, inner.right() - x1, inner.h}, dimColor);
        }
        const Rect viewportRect{std::clamp(x0, inner.x, inner.right() - 2.0f), inner.y + 1.0f,
                                std::max(2.0f, std::min(x1, inner.right()) - std::clamp(x0, inner.x, inner.right() - 2.0f)),
                                inner.h - 2.0f};
        backend_.fillRect(viewportRect, theme::accent.withAlpha(0.055f));
        backend_.strokeRect(viewportRect, theme::accent.withAlpha(0.75f), 1.2f);
    }
    backend_.popClip();
}

void App::drawOverview(const Layout& layout) {
    if (plotMode_ == PlotMode::Fft) {
        drawFftOverview(layout);
        return;
    }
    if (!capture_) {
        return;
    }
    const Rect& box = layout.overview;
    const double duration = std::max(capture_->duration(), 1e-12);

    // Header
    const float hy = layout.overviewHeader.centerY();
    drawCaps("OVERVIEW", box.x + 2.0f, hy, 9.0f, theme::textMuted, FontWeight::SemiBold,
             HAlign::Left, VAlign::Middle, 1.3f);
    const float overviewLabelW = capsWidth("OVERVIEW", 9.0f, FontWeight::SemiBold, 1.3f);
    drawText("Drag the window  \xC2\xB7  resize from its edges", box.x + 2.0f + overviewLabelW + 14.0f,
             hy, sans(10.2f, theme::textFaint, FontWeight::Regular, HAlign::Left, VAlign::Middle));
    drawText("Full capture  \xC2\xB7  " + formatSi(duration, "s", 2), box.right() - 2.0f, hy,
             mono(9.6f, theme::textMuted, FontWeight::Medium, HAlign::Right, VAlign::Middle));

    backend_.fillVerticalGradient(box, 2.5f, theme::overviewTop, theme::overviewBottom);
    backend_.strokeRoundedRect(box, 2.5f, theme::border, 1.0f);

    const Rect inner = box.inset(2.0f);
    const Rect visible = overviewViewportRect(layout);

    // Traces
    backend_.pushClip(inner);
    const auto [oyMin, oyMax] = overviewYRange();
    Viewport overviewView{0.0, duration, oyMin, oyMax};

    auto drawMini = [&](int index, bool selected) {
        const Channel& channel = capture_->channels[static_cast<size_t>(index)];
        if (!channel.enabled) {
            return;
        }
        const MinMaxTree* tree =
            index >= 0 && static_cast<size_t>(index) < minMaxCache_.size()
                ? &minMaxCache_[static_cast<size_t>(index)]
                : nullptr;
        const TraceGeometry trace = buildTraceGeometry(
            channel, overviewView, inner, capture_->sampleRate, 20.0f, pixelScale_, tree);
        if (trace.polyline.size() < 2 && trace.envelopeSegments.empty()) {
            return;
        }
        const Color color = channel.color.withAlpha(selected ? 0.86f : 0.54f);
        if (!trace.envelopeSegments.empty()) {
            const float barThickness = std::max(
                trace.envelopeColumnWidth * 1.05f + 0.02f, 1.0f / pixelScale_);
            backend_.drawLineSegments(trace.envelopeSegments, color, barThickness);
        } else if (trace.polyline.size() >= 2) {
            backend_.drawPolyline(trace.polyline, color, selected ? 1.35f : 1.05f);
        }
    };
    for (int i = 0; i < static_cast<int>(capture_->channels.size()); ++i) {
        if (i != selected_) {
            drawMini(i, false);
        }
    }
    if (selected_ >= 0 && selected_ < static_cast<int>(capture_->channels.size())) {
        drawMini(selected_, true);
    }

    const float dimLeftEnd = std::clamp(visible.x, inner.x, inner.right());
    const float dimRightStart = std::clamp(visible.right(), inner.x, inner.right());
    const Color dimColor(4, 8, 14, 150);
    if (dimLeftEnd > inner.x) {
        backend_.fillRect({inner.x, inner.y, dimLeftEnd - inner.x, inner.h}, dimColor);
    }
    if (dimRightStart < inner.right()) {
        backend_.fillRect({dimRightStart, inner.y, inner.right() - dimRightStart, inner.h}, dimColor);
    }
    backend_.fillRect({visible.x, inner.y, visible.w, inner.h}, theme::accent.withAlpha(0.055f));
    backend_.popClip();

    // Viewport border and square edge handles
    backend_.pushClip(box.inset(1.0f));
    backend_.strokeRect(visible, theme::accent.withAlpha(0.88f), 1.4f);
    const Rect leftHandle{visible.x - 0.5f, box.centerY() - 10.0f, 3.0f, 20.0f};
    const Rect rightHandle{visible.right() - 2.5f, box.centerY() - 10.0f, 3.0f, 20.0f};
    backend_.fillRect(leftHandle, theme::accent);
    backend_.fillRect(rightHandle, theme::accent);
    backend_.popClip();
}

// ---------------------------------------------------------------------------
// Status bar
// ---------------------------------------------------------------------------

void App::drawStatusBar(const Layout& layout, uint64_t /*nowNs*/) {
    backend_.fillRect(layout.statusBar, theme::bg);
    backend_.fillRect({0.0f, layout.statusBar.y, layout.statusBar.w, 1.0f}, theme::borderSoft);
    const float cy = layout.statusBar.centerY();

    const bool hasPointer = hasLayout_ && capture_ &&
                            (layout.plot.contains(mouse_) ||
                             (layout.overview.contains(mouse_) &&
                              dragMode_ == DragMode::None));
    if (plotMode_ == PlotMode::Fft) {
        if (layout.plot.contains(mouse_)) {
            const double f = std::clamp(fftView_.timeAtX(mouse_.x, layout.plot), fftView_.xMin,
                                        fftView_.xMax);
            const double db = std::clamp(fftView_.voltageAtY(mouse_.y, layout.plot),
                                         fftView_.yMin, fftView_.yMax);
            drawText("f " + formatSi(f, "Hz", 3), 18.0f, cy,
                     mono(10.0f, theme::textSecondary, FontWeight::Medium, HAlign::Left,
                          VAlign::Middle));
            drawText(formatDbValue(db, 1, true), 158.0f, cy,
                     mono(10.0f, theme::textSecondary, FontWeight::Medium, HAlign::Left,
                          VAlign::Middle));
            drawText("Wheel: zoom frequency  \xC2\xB7  Shift+wheel: level  \xC2\xB7  Drag: pan  "
                     "\xC2\xB7  F: back to time",
                     286.0f, cy, sans(10.4f, theme::textMuted, FontWeight::Regular, HAlign::Left,
                                      VAlign::Middle));
        } else if (!sourceError_.empty()) {
            backend_.fillCircle({21.0f, cy}, 3.0f, theme::danger);
            backend_.pushClip({32.0f, layout.statusBar.y, layout.statusBar.w - 32.0f - 340.0f,
                               layout.statusBar.h});
            drawText("Source error: " + sourceError_, 32.0f, cy,
                     sans(10.4f, theme::danger, FontWeight::Medium, HAlign::Left, VAlign::Middle));
            backend_.popClip();
        } else if (triggerWaiting_) {
            drawText("Waiting for trigger  \xC2\xB7  check signal connection, source and level",
                     18.0f, cy,
                     sans(10.4f, theme::warning, FontWeight::Medium, HAlign::Left,
                          VAlign::Middle));
        } else if (autoActive_) {
            drawText("AUTO  \xC2\xB7  converging timebase + vertical range",
                     18.0f, cy,
                     sans(10.4f, theme::accent, FontWeight::Medium, HAlign::Left,
                          VAlign::Middle));
        } else if (running_ || isCaptureBusy() || forceRecapture_) {
            drawText("DSCope acquiring  \xC2\xB7  FFT of live capture", 18.0f, cy,
                     sans(10.4f, theme::textMuted, FontWeight::Regular, HAlign::Left,
                          VAlign::Middle));
        } else {
            drawText("FFT spectrum  \xC2\xB7  Press F to return to time view", 18.0f, cy,
                     sans(10.4f, theme::textMuted, FontWeight::Regular, HAlign::Left,
                          VAlign::Middle));
        }
    } else if (hasPointer && layout.plot.contains(mouse_)) {
        if (dragMode_ == DragMode::TriggerLevel) {
            drawText("Trigger level " + formatFixedVoltage(request_.trigger.levelVolts, 2, true),
                     18.0f, cy, mono(10.0f, theme::textSecondary, FontWeight::Medium, HAlign::Left,
                                     VAlign::Middle));
            drawText("Release to apply and recapture", 180.0f, cy,
                     sans(10.4f, theme::textMuted, FontWeight::Regular, HAlign::Left,
                          VAlign::Middle));
        } else if (dragMode_ == DragMode::TriggerPosition) {
            drawText("Trigger position " + std::to_string(request_.trigger.positionPercent) + " %",
                     18.0f, cy, mono(10.0f, theme::textSecondary, FontWeight::Medium, HAlign::Left,
                                     VAlign::Middle));
            drawText("Release to apply and recapture", 200.0f, cy,
                     sans(10.4f, theme::textMuted, FontWeight::Regular, HAlign::Left,
                          VAlign::Middle));
        } else {
            const double t = std::clamp(view_.timeAtX(mouse_.x, layout.plot), view_.xMin, view_.xMax);
            double v = std::clamp(view_.voltageAtY(mouse_.y, layout.plot), view_.yMin,
                                  view_.yMax);
            const int readoutChannel =
                hoveredChannel_ >= 0 ? hoveredChannel_ : selected_;
            if (readoutChannel >= 0 &&
                static_cast<size_t>(readoutChannel) < capture_->channels.size()) {
                v -= capture_->channels[static_cast<size_t>(readoutChannel)].offset;
            }
            drawText("t " + formatSi(t, "s", 3, true), 18.0f, cy, mono(10.0f, theme::textSecondary,
                                                                     FontWeight::Medium, HAlign::Left,
                                                                     VAlign::Middle));
            drawText("V " + formatSi(v, "V", 3, true), 152.0f, cy,
                     mono(10.0f, theme::textSecondary, FontWeight::Medium, HAlign::Left,
                          VAlign::Middle));
            if (hoveredChannel_ >= 0 &&
                static_cast<size_t>(hoveredChannel_) < capture_->channels.size()) {
                const Channel& channel = capture_->channels[static_cast<size_t>(hoveredChannel_)];
                backend_.fillCircle({280.0f, cy}, 3.2f, channel.color);
                drawText(channel.name + "  \xC2\xB7  Drag trace to move it", 290.0f, cy,
                         sans(10.4f, theme::textMuted, FontWeight::Regular, HAlign::Left,
                              VAlign::Middle));
            } else {
                drawText("Scroll to zoom  \xC2\xB7  Shift+scroll for voltage  \xC2\xB7  Drag to pan  "
                         "\xC2\xB7  F: FFT",
                         280.0f, cy, sans(10.4f, theme::textMuted, FontWeight::Regular, HAlign::Left,
                                          VAlign::Middle));
            }
        }
    } else if (hasPointer) {
        drawText("Overview  \xC2\xB7  Drag the highlighted window, resize from its left/right edge",
                 18.0f, cy, sans(10.4f, theme::textMuted, FontWeight::Regular, HAlign::Left,
                                 VAlign::Middle));
    } else if (!sourceError_.empty()) {
        backend_.fillCircle({21.0f, cy}, 3.0f, theme::danger);
        backend_.pushClip({32.0f, layout.statusBar.y, layout.statusBar.w - 32.0f - 340.0f,
                           layout.statusBar.h});
        drawText("Source error: " + sourceError_, 32.0f, cy,
                 sans(10.4f, theme::danger, FontWeight::Medium, HAlign::Left, VAlign::Middle));
        backend_.popClip();
    } else if (triggerWaiting_) {
        drawText("Waiting for trigger  \xC2\xB7  check signal connection, source and level",
                 18.0f, cy,
                 sans(10.4f, theme::warning, FontWeight::Medium, HAlign::Left, VAlign::Middle));
    } else if (autoActive_) {
        drawText("AUTO  \xC2\xB7  converging timebase + vertical range",
                 18.0f, cy,
                 sans(10.4f, theme::accent, FontWeight::Medium, HAlign::Left, VAlign::Middle));
    } else if (running_ || isCaptureBusy() || forceRecapture_) {
        drawText("DSCope acquiring", 18.0f, cy,
                 sans(10.4f, theme::textMuted, FontWeight::Regular, HAlign::Left, VAlign::Middle));
    } else {
        drawText("Acquisition paused  \xC2\xB7  Press Space to resume", 18.0f, cy,
                 sans(10.4f, theme::textMuted, FontWeight::Regular, HAlign::Left, VAlign::Middle));
    }

    // Right side: renderer and frame rate
    const std::string rendererText = backend_.driverDetails();
    const TextStyle rendererStyle = mono(9.6f, theme::textMuted, FontWeight::Medium, HAlign::Right,
                                         VAlign::Middle);
    const float rendererW = backend_.measureText(rendererText, rendererStyle).x;
    const float rx = layout.statusBar.w - 18.0f;
    drawText(rendererText, rx, cy + 0.5f, rendererStyle);

    const int fps = std::clamp(static_cast<int>(std::lround(fps_)), 0, 999);
    const std::string fpsText = std::to_string(fps) + " FPS";
    const TextStyle fpsStyle = mono(9.6f, fps >= 50 ? alpha(theme::positive, 0.9f) : theme::warning,
                                    FontWeight::Medium, HAlign::Right, VAlign::Middle);
    drawText(fpsText, rx - rendererW - 18.0f, cy + 0.5f, fpsStyle);
    const float fpsW = backend_.measureText(fpsText, fpsStyle).x;
    backend_.fillCircle({rx - rendererW - 18.0f - fpsW - 13.0f, cy}, 1.8f, theme::textFaint);
    drawCaps("SDL3 GPU", rx - rendererW - 18.0f - fpsW - 24.0f, cy, 8.8f,
             alpha(theme::accent, 0.8f), FontWeight::SemiBold, HAlign::Right, VAlign::Middle, 1.05f);
}

// ---------------------------------------------------------------------------
// Buttons and hit targets
// ---------------------------------------------------------------------------

void App::addTarget(Action action, const Rect& rect, int channel) {
    hitTargets_.push_back(HitTarget{action, channel, rect});
}

App::ButtonVisual App::buttonVisual(const Rect& rect, Action action, int channel) const {
    ButtonVisual visual;
    visual.pressed = activeAction_ == action && activeChannel_ == channel;
    visual.hovered = mouseIn(rect) && dragMode_ == DragMode::None && !mouseDown_;
    return visual;
}

void App::drawTextButton(const Rect& rect, std::string_view label, Action action, bool primary,
                         int channel) {
    const ButtonVisual visual = buttonVisual(rect, action, channel);
    Color textColor;
    if (primary) {
        const Color fill = visual.pressed ? theme::accentStrong
                                          : (visual.hovered
                                                 ? mix(theme::accent, Color(255, 255, 255), 0.14f)
                                                 : theme::accent);
        backend_.fillRoundedRect(rect, 3.5f, fill);
        textColor = theme::accentInk;
    } else {
        if (visual.pressed) {
            backend_.fillRoundedRect(rect, 3.5f, theme::buttonPressed);
        } else if (visual.hovered) {
            backend_.fillRoundedRect(rect, 3.5f, theme::button);
        }
        textColor = visual.pressed ? theme::accent
                                   : (visual.hovered ? theme::text : theme::textSecondary);
    }
    drawCaps(label, rect.centerX(), rect.centerY() + 0.5f, 8.3f, textColor, FontWeight::SemiBold,
             HAlign::Center, VAlign::Middle, 0.95f);
    addTarget(action, rect, channel);
}

void App::drawChoiceChip(const Rect& rect, std::string_view label, bool active, Action action,
                         int channel, Color accent, bool enabled) {
    const ButtonVisual visual = buttonVisual(rect, action, channel);
    Color fill;
    Color textColor;
    if (active) {
        // Solid accent block with dark ink: no outline and no translucent fill.
        fill = accent;
        textColor = theme::accentInk;
    } else if (!enabled) {
        fill = theme::button;
        textColor = theme::textFaint;
    } else {
        fill = visual.pressed ? theme::buttonPressed
                              : (visual.hovered ? theme::buttonHover : theme::button);
        textColor = visual.hovered ? theme::text : theme::textSecondary;
    }
    backend_.fillRoundedRect(rect, 3.0f, fill);
    drawCaps(label, rect.centerX(), rect.centerY() + 0.5f, 8.1f, textColor, FontWeight::SemiBold,
             HAlign::Center, VAlign::Middle, 0.85f);
    if (enabled) {
        addTarget(action, rect, channel);
    }
}

void App::drawChip(const Rect& rect, std::string_view label, Color dotColor, Color textColor,
                   Color background, Color borderColor) {
    backend_.fillRoundedRect(rect, 3.5f, background);
    backend_.strokeRoundedRect(rect, 3.5f, borderColor, 1.0f);
    backend_.fillRect({rect.x + 12.0f, rect.centerY() - 1.0f, 8.0f, 2.0f}, dotColor);
    drawText(label, rect.x + 26.0f, rect.centerY() + 0.5f,
             sans(10.6f, textColor, FontWeight::Medium, HAlign::Left, VAlign::Middle));
}

// ---------------------------------------------------------------------------
// View and data operations
// ---------------------------------------------------------------------------

void App::ensureMinMaxCache() {
    if (!capture_) {
        minMaxCache_.clear();
        minMaxCacheCaptureId_ = 0;
        return;
    }
    bool valid = minMaxCacheCaptureId_ == capture_->id &&
                 minMaxCache_.size() == capture_->channels.size();
    if (valid) {
        for (size_t i = 0; i < capture_->channels.size(); ++i) {
            if (!minMaxCache_[i].validFor(capture_->channels[i].samples)) {
                valid = false;
                break;
            }
        }
    }
    if (valid) {
        return;
    }
    minMaxCache_.resize(capture_->channels.size());
    for (size_t i = 0; i < capture_->channels.size(); ++i) {
        minMaxCache_[i].build(capture_->channels[i].samples);
    }
    minMaxCacheCaptureId_ = capture_->id;
}

void App::copyDisplayState(const Capture& from, Capture& to) const {
    for (Channel& target : to.channels) {
        for (const Channel& source : from.channels) {
            if (source.name == target.name) {
                target.enabled = source.enabled;
                target.offset = source.offset;
                break;
            }
        }
    }
}

void App::startCaptureWorker() {
    stopCaptureWorker();
    {
        std::lock_guard<std::mutex> lock(captureMutex_);
        captureWorkerStop_ = false;
        captureRequested_ = false;
        captureInFlight_ = false;
        captureResultReady_ = false;
        captureResult_.reset();
        captureResultError_.clear();
    }
    captureWorker_ = std::thread(&App::captureWorkerLoop, this);
}

void App::stopCaptureWorker() {
    {
        std::lock_guard<std::mutex> lock(captureMutex_);
        captureWorkerStop_ = true;
        captureRequested_ = false;
    }
    captureCv_.notify_all();
    if (captureWorker_.joinable()) {
        captureWorker_.join();
    }
    std::lock_guard<std::mutex> lock(captureMutex_);
    captureInFlight_ = false;
    captureResultReady_ = false;
    captureResult_.reset();
    captureResultError_.clear();
}

void App::captureWorkerLoop() {
    for (;;) {
        CaptureRequest requestCopy;
        uint64_t requestVersion = 0;
        {
            std::unique_lock<std::mutex> lock(captureMutex_);
            captureCv_.wait(lock, [this] { return captureWorkerStop_ || captureRequested_; });
            if (captureWorkerStop_) {
                return;
            }
            captureRequested_ = false;
            captureInFlight_ = true;
            requestCopy = pendingRequest_;
            requestVersion = pendingRequestVersion_;
        }

        std::string error;
        std::shared_ptr<Capture> result;
        CaptureFailure failure = CaptureFailure::General;
        if (captureSource_) {
            try {
                result = captureSource_->acquire(requestCopy, &error);
                failure = result ? CaptureFailure::None : captureSource_->lastFailure();
                if (!result && failure == CaptureFailure::None) {
                    failure = CaptureFailure::General;
                }
            } catch (const std::exception& ex) {
                result.reset();
                error = std::string("capture source exception: ") + ex.what();
                failure = CaptureFailure::General;
            } catch (...) {
                result.reset();
                error = "capture source exception";
                failure = CaptureFailure::General;
            }
        } else {
            error = "capture source is not available";
            failure = CaptureFailure::General;
        }

        {
            std::lock_guard<std::mutex> lock(captureMutex_);
            captureInFlight_ = false;
            captureResult_ = std::move(result);
            captureResultError_ = std::move(error);
            captureResultFailure_ = failure;
            captureResultReady_ = true;
            captureResultVersion_ = requestVersion;
        }
    }
}

void App::requestHardwareCapture() {
    if (!captureSource_) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(captureMutex_);
        if (captureWorkerStop_ || captureRequested_ || captureInFlight_ || captureResultReady_) {
            return;
        }
        pendingRequest_ = request_;
        pendingRequestVersion_ = configVersion_;
        captureRequested_ = true;
    }
    captureCv_.notify_one();
}

bool App::isCaptureBusy() const {
    std::lock_guard<std::mutex> lock(captureMutex_);
    return captureRequested_ || captureInFlight_ || captureResultReady_;
}

bool App::pollCaptureResult(uint64_t nowNs) {
    if (!captureSource_ || dragMode_ != DragMode::None || mouseDown_) {
        return false;
    }
    std::shared_ptr<Capture> result;
    std::string error;
    CaptureFailure failure = CaptureFailure::None;
    bool ready = false;
    uint64_t readyVersion = 0;
    {
        std::lock_guard<std::mutex> lock(captureMutex_);
        if (captureResultReady_) {
            ready = true;
            result = std::move(captureResult_);
            captureResult_.reset();
            error = std::move(captureResultError_);
            captureResultError_.clear();
            failure = captureResultFailure_;
            captureResultFailure_ = CaptureFailure::None;
            readyVersion = captureResultVersion_;
            captureResultReady_ = false;
        }
    }
    if (!ready) {
        return false;
    }
    if (result) {
        std::string keepSelection;
        if (capture_ && selected_ >= 0 &&
            static_cast<size_t>(selected_) < capture_->channels.size()) {
            keepSelection = capture_->channels[static_cast<size_t>(selected_)].name;
        }
        for (const Channel& channel : capture_->channels) {
            if (channel.name == "MATH") {
                mathOffset_ = channel.offset;
                mathEnabled_ = channel.enabled;
            }
        }
        copyDisplayState(*capture_, *result);
        capture_ = std::move(result);
        selected_ = std::clamp(selected_, -1,
                               static_cast<int>(capture_->channels.size()) - 1);
        applyMathChannel();
        if (!keepSelection.empty()) {
            for (size_t i = 0; i < capture_->channels.size(); ++i) {
                if (capture_->channels[i].name == keepSelection) {
                    selected_ = static_cast<int>(i);
                    break;
                }
            }
        }
        appliedRequestVersion_ = readyVersion;
        if (forceRecapture_ && appliedRequestVersion_ == configVersion_) {
            forceRecapture_ = false;
        }
        if (pendingAutoFit_ && readyVersion >= pendingAutoFitVersion_) {
            const bool smartTimebaseRecapture =
                pendingViewSpanX_ > 0.0 && pendingViewSpanVersion_ <= readyVersion;
            if (smartTimebaseRecapture) {
                // Smart-timebase recapture only changes the horizontal
                // acquisition window. Preserve the user's Y zoom/pan and
                // channel rulers/offsets instead of resetting the whole view.
                const double duration = std::max(capture_->duration(), 1e-12);
                const double span = std::min(pendingViewSpanX_, duration);
                const double pct = static_cast<double>(
                                       std::clamp(request_.trigger.positionPercent, 1, 99)) /
                                   100.0;
                const double triggerTime = duration * pct;
                const double keepYMin = view_.yMin;
                const double keepYMax = view_.yMax;
                view_.xMin = triggerTime - pct * span;
                view_.xMax = view_.xMin + span;
                view_.yMin = keepYMin;
                view_.yMax = keepYMax;
                clampView();
                lastAutoTimebaseSpanX_ = view_.spanX();
            } else {
                view_ = defaultView();
                lastAutoTimebaseSpanX_ = view_.spanX();
            }
            pendingViewSpanX_ = 0.0;
            pendingAutoFit_ = false;
            fftAutoView_ = true;
        }
        if (pendingVerticalFit_ && readyVersion >= pendingVerticalFitVersion_) {
            // Coupling changes alter the DC content; refit Y only, keeping the
            // user's current horizontal (time) zoom and pan.
            pendingVerticalFit_ = false;
            fitY(false);
        }
        sourceError_.clear();
        triggerWaiting_ = false;
        lastAcquireNs_ = nowNs;
        statsDirty_ = true;
        spectrumDirty_ = true;
        nextAcquireNs_ = nowNs;
        if (autoActive_ && readyVersion == configVersion_ &&
            capture_->id != autoEvaluatedCaptureId_) {
            // Closed-loop Auto advances exactly once per newly applied frame.
            evaluateAuto();
        }
        return true;
    }
    if (failure == CaptureFailure::TriggerTimeout) {
        // A stopped acquisition (or a stale request whose configuration was
        // replaced while it was in flight) must not leave the UI stuck in
        // WAITING or throttle the next request.
        if (!running_ && !forceRecapture_) {
            triggerWaiting_ = false;
            nextAcquireNs_ = nowNs;
            return false;
        }
        if (readyVersion != configVersion_) {
            nextAcquireNs_ = nowNs;
            return false;
        }
        if (!triggerWaiting_) {
            SDL_Log("SmoothView: waiting for trigger: %s",
                    (error.empty() ? "no trigger event" : error.c_str()));
        }
        triggerWaiting_ = true;
        sourceError_.clear();
        nextAcquireNs_ = nowNs + 120'000'000ULL;
        return false;
    }
    sourceError_ = error.empty() ? "capture failed" : error;
    triggerWaiting_ = false;
    cancelAuto();
    running_ = false;
    forceRecapture_ = false;
    SDL_Log("SmoothView: capture source error: %s", sourceError_.c_str());
    nextAcquireNs_ = nowNs + 500'000'000ULL;
    return false;
}

void App::markConfigChanged(bool recapture) {
    ++configVersion_;
    if (!recapture) {
        return;
    }
    if (triggerWaiting_) {
        // New trigger/config settings invalidate the old wait state; an in
        // flight timeout carries the old version and will be ignored.
        triggerWaiting_ = false;
        nextAcquireNs_ = 0;
    }
    const uint64_t now = SDL_GetTicksNS();
    if (running_) {
        const uint64_t target = now + 30'000'000ULL;
        if (nextAcquireNs_ == 0 || target < nextAcquireNs_) {
            nextAcquireNs_ = target;
        }
    } else {
        forceRecapture_ = true;
        if (dragMode_ == DragMode::None && !mouseDown_ && !isCaptureBusy()) {
            requestHardwareCapture();
        }
    }
}

void App::applyMathChannel() {
    if (!capture_) {
        return;
    }
    std::string selectedName;
    if (selected_ >= 0 && static_cast<size_t>(selected_) < capture_->channels.size()) {
        selectedName = capture_->channels[static_cast<size_t>(selected_)].name;
    }
    for (const Channel& channel : capture_->channels) {
        if (channel.name == "MATH") {
            mathOffset_ = channel.offset;
            mathEnabled_ = channel.enabled;
        }
    }
    auto& channels = capture_->channels;
    channels.erase(std::remove_if(channels.begin(), channels.end(),
                                  [](const Channel& c) { return c.name == "MATH"; }),
                   channels.end());
    if (mathOp_ != MathOp::Off && channels.size() >= 2) {
        std::vector<float> result;
        if (computeMathSamples(mathOp_, channels[0].samples, channels[1].samples, result)) {
            Channel math;
            math.name = "MATH";
            math.subtitle = mathOpSubtitle(mathOp_);
            math.color = Color::fromHex(0xB58CFF);
            math.enabled = mathEnabled_;
            math.offset = mathOffset_;
            math.samples = std::move(result);
            channels.push_back(std::move(math));
        }
    }
    bool restored = selectedName.empty();
    if (!selectedName.empty()) {
        for (size_t i = 0; i < channels.size(); ++i) {
            if (channels[i].name == selectedName) {
                selected_ = static_cast<int>(i);
                restored = true;
                break;
            }
        }
    }
    if (!restored) {
        selected_ = std::clamp(selected_, -1, static_cast<int>(channels.size()) - 1);
    }
    statsDirty_ = true;
    spectrumDirty_ = true;
}

void App::toggleFftMode() {
    plotMode_ = plotMode_ == PlotMode::Time ? PlotMode::Fft : PlotMode::Time;
    hoveredChannel_ = -1;
    triggerLevelHit_ = Rect{};
    triggerPositionHit_ = Rect{};
    if (plotMode_ == PlotMode::Fft) {
        spectrumDirty_ = true;
        fftAutoView_ = true;
    }
    updateCursor();
}

Viewport& App::activeView() { return plotMode_ == PlotMode::Fft ? fftView_ : view_; }
const Viewport& App::activeView() const { return plotMode_ == PlotMode::Fft ? fftView_ : view_; }

int App::triggerChannelIndex() const {
    int wanted = 0;
    if (request_.trigger.source == TriggerSource::Ch1) {
        wanted = 1;
    } else if (request_.trigger.source == TriggerSource::Auto &&
               request_.trigger.autoChannel == 1) {
        wanted = 1;
    }
    if (capture_ && wanted < static_cast<int>(capture_->channels.size())) {
        return wanted;
    }
    return 0;
}

double App::triggerChannelOffset() const {
    if (!capture_ || capture_->channels.empty()) {
        return 0.0;
    }
    const int index = std::clamp(triggerChannelIndex(), 0,
                                 static_cast<int>(capture_->channels.size()) - 1);
    return capture_->channels[static_cast<size_t>(index)].offset;
}

int App::triggerSignalChannelIndex() const {
    if (!capture_ || capture_->channels.empty()) {
        return -1;
    }
    uint8_t wantedHardware = 0;
    if (request_.trigger.source == TriggerSource::Ch1) {
        wantedHardware = 1;
    } else if (request_.trigger.source == TriggerSource::Auto) {
        wantedHardware = request_.trigger.autoChannel > 1 ? 0 : request_.trigger.autoChannel;
    }
    const std::string wantedName = wantedHardware == 0 ? "CH0" : "CH1";
    for (int i = 0; i < static_cast<int>(capture_->channels.size()); ++i) {
        const Channel& channel = capture_->channels[static_cast<size_t>(i)];
        // Display visibility (eye icon) only hides the trace; the hardware
        // still captures this channel, so trigger measurements/auto-level
        // must use the hardware trigger channel even when hidden.
        if (channel.name == wantedName) {
            return i;
        }
    }
    if (selected_ >= 0 && static_cast<size_t>(selected_) < capture_->channels.size() &&
        capture_->channels[static_cast<size_t>(selected_)].enabled) {
        return selected_;
    }
    for (int i = 0; i < static_cast<int>(capture_->channels.size()); ++i) {
        if (capture_->channels[static_cast<size_t>(i)].enabled) {
            return i;
        }
    }
    return -1;
}

double App::suggestedTriggerLevel() const {
    const int index = triggerSignalChannelIndex();
    if (!capture_ || index < 0) {
        return std::numeric_limits<double>::quiet_NaN();
    }
    const Channel& channel = capture_->channels[static_cast<size_t>(index)];
    if (channel.samples.empty()) {
        return std::numeric_limits<double>::quiet_NaN();
    }
    const double duration = capture_->duration();
    double t0 = std::clamp(view_.xMin, 0.0, duration);
    double t1 = std::clamp(view_.xMax, 0.0, duration);
    if (!(t1 > t0)) {
        t0 = 0.0;
        t1 = duration;
    }
    const Measurements m = measureVisible(channel, capture_->sampleRate, t0, t1);
    if (!m.valid) {
        return std::numeric_limits<double>::quiet_NaN();
    }
    return std::clamp((m.minimum + m.maximum) * 0.5, -20.0, 20.0);
}

void App::setTriggerLevelToSignal() {
    if (!capture_) {
        return;
    }
    cancelAuto();
    double level = suggestedTriggerLevel();
    if (!std::isfinite(level)) {
        const Rect plot = hasLayout_ ? lastLayout_.plot : computeLayout().plot;
        level = view_.voltageAtY(plot.centerY(), plot) - triggerChannelOffset();
    }
    level = std::clamp(level, -20.0, 20.0);
    if (std::abs(level - request_.trigger.levelVolts) <= 1e-12) {
        return;
    }
    request_.trigger.levelVolts = level;
    markConfigChanged(true);
}

void App::fixClippedRanges() {
    if (!capture_) {
        return;
    }
    cancelAuto();
    constexpr size_t kChoiceCount =
        sizeof(kCaptureVdivChoicesMv) / sizeof(kCaptureVdivChoicesMv[0]);
    bool changed = false;
    for (const Channel& channel : capture_->channels) {
        if (!channel.enabled ||
            (!channel.outOfRangeHigh && !channel.outOfRangeLow)) {
            continue;
        }
        const int hw = channel.name == "CH0" ? 0 : (channel.name == "CH1" ? 1 : -1);
        if (hw < 0) {
            continue;
        }
        uint16_t current = request_.channels[hw].vdivMv;
        if (current == 0) {
            current = request_.vdivMv ? request_.vdivMv : 1000;
        }
        size_t index = kChoiceCount;
        for (size_t i = 0; i < kChoiceCount; ++i) {
            if (kCaptureVdivChoicesMv[i] == current) {
                index = i;
                break;
            }
        }
        if (index >= kChoiceCount - 1) {
            continue;
        }
        const uint16_t next = kCaptureVdivChoicesMv[index + 1];
        request_.channels[hw].vdivMv = next;
        if (hw == 0) {
            request_.vdivMv = next;
        }
        lastAutoVdivMv_[hw] = 0;
        changed = true;
    }
    if (changed) {
        markConfigChanged(true);
    }
}

bool App::triggerSourceUsable(TriggerSource source) const {
    const uint8_t mask = request_.channelMask ? request_.channelMask : 0x03u;
    return triggerSourceMatchesChannels(source, mask);
}

void App::stepChannelVdiv(int channel, int direction) {
    if (channel < 0 || channel >= 2 || direction == 0) {
        return;
    }
    cancelAuto();
    constexpr size_t kChoiceCount =
        sizeof(kCaptureVdivChoicesMv) / sizeof(kCaptureVdivChoicesMv[0]);
    uint16_t current = request_.channels[channel].vdivMv;
    if (current == 0) {
        current = request_.vdivMv ? request_.vdivMv : 1000;
    }
    size_t index = kChoiceCount;
    for (size_t i = 0; i < kChoiceCount; ++i) {
        if (kCaptureVdivChoicesMv[i] == current) {
            index = i;
            break;
        }
    }
    if (index == kChoiceCount) {
        index = 6; // default 1 V/div
    }
    const int next = std::clamp(static_cast<int>(index) + (direction > 0 ? 1 : -1), 0,
                                static_cast<int>(kChoiceCount) - 1);
    if (next == static_cast<int>(index)) {
        return;
    }
    const uint16_t value = kCaptureVdivChoicesMv[next];
    request_.channels[channel].vdivMv = value;
    if (channel == 0) {
        request_.vdivMv = value;
    }
    lastAutoVdivMv_[channel] = 0;
    markConfigChanged(true);
}

void App::recomputeSpectrum() {
    spectrumDirty_ = false;
    if (!capture_ || selected_ < 0 ||
        static_cast<size_t>(selected_) >= capture_->channels.size()) {
        spectrum_ = SpectrumResult{};
        return;
    }
    const Channel& channel = capture_->channels[static_cast<size_t>(selected_)];
    SpectrumResult fresh = computeSpectrum(channel, capture_->sampleRate, view_.xMin, view_.xMax,
                                           2'097'152, fftWindow_);
    char contextBuffer[256];
    std::snprintf(contextBuffer, sizeof(contextBuffer), "%s|%d|%.0f|%.9g|%.9g",
                  channel.name.c_str(), static_cast<int>(fftWindow_), capture_->sampleRate,
                  view_.xMin, view_.xMax);
    const std::string context = contextBuffer;
    if (fftAverage_ && fresh.valid && context == spectrumContext_ &&
        averageSpectrum(spectrum_, fresh, 0.25)) {
        // spectrum_ now holds the power-averaged result.
    } else {
        spectrum_ = std::move(fresh);
        spectrumContext_ = context;
    }
    if (spectrum_.valid && fftAutoView_) {
        const double nyquist = capture_->sampleRate * 0.5;
        double span = std::max(20.0 * spectrum_.peakFrequency, 20.0 * spectrum_.resolutionHz);
        span = std::clamp(span, std::max(4.0 * spectrum_.resolutionHz, 1e-3), nyquist);
        fftView_.xMin = 0.0;
        fftView_.xMax = span;
        fftView_.yMin = std::min(-120.0, spectrum_.peakDbv - 80.0);
        fftView_.yMax = std::max(10.0, spectrum_.peakDbv + 10.0);
        clampFftView();
        fftAutoView_ = false;
    }
}

void App::clampFftView() {
    const double nyquist = capture_ && capture_->sampleRate > 0.0 ? capture_->sampleRate * 0.5 : 1.0;
    const double resolution = spectrum_.valid && spectrum_.resolutionHz > 0.0
                                  ? spectrum_.resolutionHz
                                  : nyquist / 1024.0;
    if (!(fftView_.xMax > fftView_.xMin)) {
        fftView_.xMax = fftView_.xMin + nyquist;
    }
    if (!(fftView_.yMax > fftView_.yMin)) {
        fftView_.yMax = fftView_.yMin + 100.0;
    }
    const double minSpanX = std::max(resolution * 0.5, 1e-3);
    const double maxSpanX = nyquist;
    double spanX = fftView_.spanX();
    if (spanX < minSpanX) {
        const double center = (fftView_.xMin + fftView_.xMax) * 0.5;
        spanX = minSpanX;
        fftView_.xMin = center - spanX * 0.5;
        fftView_.xMax = center + spanX * 0.5;
    } else if (spanX > maxSpanX) {
        const double center = (fftView_.xMin + fftView_.xMax) * 0.5;
        spanX = maxSpanX;
        fftView_.xMin = center - spanX * 0.5;
        fftView_.xMax = center + spanX * 0.5;
    }
    if (spanX >= nyquist) {
        fftView_.xMin = 0.0;
        fftView_.xMax = nyquist;
    } else {
        if (fftView_.xMin < 0.0) {
            fftView_.xMin = 0.0;
            fftView_.xMax = spanX;
        }
        if (fftView_.xMax > nyquist) {
            fftView_.xMax = nyquist;
            fftView_.xMin = nyquist - spanX;
        }
    }

    const double minSpanY = 6.0;
    const double maxSpanY = 240.0;
    double spanY = fftView_.spanY();
    if (spanY < minSpanY) {
        const double center = (fftView_.yMin + fftView_.yMax) * 0.5;
        spanY = minSpanY;
        fftView_.yMin = center - spanY * 0.5;
        fftView_.yMax = center + spanY * 0.5;
    } else if (spanY > maxSpanY) {
        const double center = (fftView_.yMin + fftView_.yMax) * 0.5;
        spanY = maxSpanY;
        fftView_.yMin = center - spanY * 0.5;
        fftView_.yMax = center + spanY * 0.5;
    }
    const double yLo = -200.0;
    const double yHi = 60.0;
    if (spanY >= yHi - yLo) {
        fftView_.yMin = -150.0;
        fftView_.yMax = 30.0;
    } else {
        if (fftView_.yMin < yLo) {
            fftView_.yMin = yLo;
            fftView_.yMax = yLo + spanY;
        }
        if (fftView_.yMax > yHi) {
            fftView_.yMax = yHi;
            fftView_.yMin = yHi - spanY;
        }
    }
}

Viewport App::defaultView() const {
    Viewport view;
    if (!capture_) {
        return view;
    }
    const double duration = std::max(capture_->duration(), 1e-9);
    view.xMin = 0.0;
    view.xMax = duration;
    view.yMin = -1.0;
    view.yMax = 1.0;

    double low = std::numeric_limits<double>::infinity();
    double high = -std::numeric_limits<double>::infinity();
    for (const Channel& channel : capture_->channels) {
        if (!channel.enabled || channel.samples.empty()) {
            continue;
        }
        const Measurements m = measureVisible(channel, capture_->sampleRate, 0.0, duration);
        if (!m.valid) {
            continue;
        }
        low = std::min(low, m.minimum + channel.offset);
        high = std::max(high, m.maximum + channel.offset);
    }
    if (std::isfinite(low) && std::isfinite(high) && high > low) {
        const double span = high - low;
        const double pad = std::max(span * 0.10, 0.05);
        const double paddedSpan = span + 2.0 * pad;
        // Prefer a clean 8-division vertical scale when it does not leave
        // excessive slack (for example this yields exactly 1.000 V/div).
        const double snappedStep = niceCeil(paddedSpan / 8.0);
        const double snappedSpan = snappedStep * 8.0;
        const double downStep = niceFloor(paddedSpan / 8.0);
        const double downSpan = downStep * 8.0;
        double finalSpan = paddedSpan;
        if (snappedSpan <= paddedSpan * 1.25) {
            finalSpan = snappedSpan;
        } else if (downSpan >= span * 1.06) {
            // Still comfortably fits every trace with >= 3% headroom.
            finalSpan = downSpan;
        }
        if (finalSpan != paddedSpan) {
            const double center = (low + high) * 0.5;
            view.yMin = center - finalSpan * 0.5;
            view.yMax = center + finalSpan * 0.5;
        } else {
            view.yMin = low - pad;
            view.yMax = high + pad;
        }
    }
    return view;
}

void App::scheduleAutoTimebase() {
    if (!options_.autoTimebase || !capture_ || !captureSource_ ||
        plotMode_ != PlotMode::Time) {
        return;
    }
    autoTimebasePending_ = true;
    autoTimebaseDeadlineNs_ = SDL_GetTicksNS() + kAutoTimebaseDebounceNs;
}

void App::setCaptureMode(uint8_t mask) {
    if (!capture_ || !captureSource_) {
        return;
    }
    if (mask != 0x01 && mask != 0x02 && mask != 0x03) {
        return;
    }
    if (request_.channelMask == mask) {
        return;
    }
    request_.channelMask = mask;
    if (!triggerSourceUsable(request_.trigger.source)) {
        // DSView blocks trigger sources that reference disabled channels. Fall
        // back to free-running AUTO instead of letting the hardware time out.
        request_.trigger.source = TriggerSource::Auto;
    }
    if (request_.trigger.autoChannel > 1 ||
        !(mask & (1u << request_.trigger.autoChannel))) {
        request_.trigger.autoChannel = (mask == 0x02u) ? 1 : 0;
    }
    if (capture_) {
        const char* wanted = mask == 0x01 ? "CH0" : (mask == 0x02 ? "CH1" : nullptr);
        if (wanted) {
            for (Channel& channel : capture_->channels) {
                if (channel.name == wanted) {
                    channel.enabled = true;
                }
            }
        }
    }
    // Selecting single-channel mode doubles the available 2 Mpts record memory
    // and allows up to 200 MSa/s; dual mode returns to 1 Mpts/ch and 100 MSa/s.
    const double span = std::max(view_.spanX(), 1e-9);
    const AutoTimebasePlan plan = planAutoTimebase(span, mask);
    request_.sampleRateHz = plan.sampleRateHz;
    request_.samplesPerChannel = plan.samplesPerChannel;
    cancelAuto();
    lastAutoVdivMv_[0] = 0;
    lastAutoVdivMv_[1] = 0;
    autoTimebasePending_ = false;
    autoTimebaseDeadlineNs_ = 0;
    markConfigChanged(true);
    pendingAutoFitVersion_ = configVersion_;
    pendingAutoFit_ = true;
    pendingViewSpanX_ = 0.0;
    fftAutoView_ = true;
    spectrumDirty_ = true;
}

void App::applyAutoTimebase() {
    autoTimebasePending_ = false;
    autoTimebaseDeadlineNs_ = 0;
    if (!capture_ || !captureSource_ || plotMode_ != PlotMode::Time) {
        return;
    }
    const double span = view_.spanX();
    if (!(span > 0.0)) {
        return;
    }
    const double previousSpan = lastAutoTimebaseSpanX_;
    lastAutoTimebaseSpanX_ = span;
    const bool zoomOut = previousSpan > 0.0 && span > previousSpan * 1.001;
    const bool zoomIn = previousSpan > 0.0 && span < previousSpan / 1.001;

    // 1) Pick the highest rate that fits the current visible window into the
    //    hardware record memory.
    const uint8_t mask = request_.channelMask ? request_.channelMask : 0x03u;
    const uint64_t sampleLimit = autoTimebaseMaxSamples(mask);
    const AutoTimebasePlan feasible = planAutoTimebase(span, mask);
    // 2) Keep the timebase monotonic: zooming in can raise the sample rate
    //    (more detail), while zooming out only lowers it when the longer record
    //    no longer fits memory. Never upgrade the rate merely because the
    //    existing capture context still covers the visible span.
    uint64_t currentRate = request_.sampleRateHz;
    if (!isSupportedSampleRate(currentRate)) {
        currentRate = feasible.sampleRateHz;
    }
    const double currentDuration = capture_ ? capture_->duration() : 0.0;
    const bool needLongerRecord = span > currentDuration * 1.005;
    uint64_t desiredRate = feasible.sampleRateHz;
    if (zoomOut) {
        desiredRate = needLongerRecord
                          ? std::min(currentRate, feasible.sampleRateHz)
                          : currentRate;
    } else if (zoomIn) {
        desiredRate = std::max(currentRate, feasible.sampleRateHz);
    } else {
        desiredRate = needLongerRecord ? std::min(currentRate, feasible.sampleRateHz)
                                       : std::max(currentRate, feasible.sampleRateHz);
    }

    // Zooming in keeps ~2x context around the visible window for overview
    // panning. Zooming out captures only the visible span: extra context on a
    // long window would multiply the real hardware acquisition time.
    const double contextFactor = zoomOut ? 1.0 : kAutoTimebaseContextFactor;
    const double captureSpan =
        std::min(span * contextFactor, kCaptureMaxSnapshotDurationSeconds);
    const double rawSamples = static_cast<double>(desiredRate) * captureSpan;
    uint64_t targetSamples =
        static_cast<uint64_t>(std::ceil(rawSamples / 1024.0)) * 1024ULL;
    targetSamples = std::clamp<uint64_t>(targetSamples, 1024ULL, sampleLimit);
    const uint64_t snapshotSamples =
        static_cast<uint64_t>(std::floor(
            static_cast<double>(desiredRate) * kCaptureMaxSnapshotDurationSeconds)) &
        ~1023ULL;
    if (snapshotSamples >= 1024ULL) {
        targetSamples = std::min(targetSamples, snapshotSamples);
    }

    if (desiredRate == request_.sampleRateHz) {
        if (!needLongerRecord || targetSamples <= request_.samplesPerChannel) {
            return;
        }
    }
    if (desiredRate == request_.sampleRateHz &&
        targetSamples == request_.samplesPerChannel) {
        return;
    }

    CaptureRequest next = request_;
    next.sampleRateHz = desiredRate;
    next.samplesPerChannel = targetSamples;
    request_ = next;
    markConfigChanged(true);
    pendingAutoFitVersion_ = configVersion_;
    pendingAutoFit_ = true;
    pendingViewSpanX_ = span;
    pendingViewSpanVersion_ = configVersion_;
    fftAutoView_ = true;
    spectrumDirty_ = true;
}

int App::autoReferenceHardwareChannel() const {
    int selectedHw = -1;
    if (capture_ && selected_ >= 0 &&
        static_cast<size_t>(selected_) < capture_->channels.size()) {
        const Channel& selected = capture_->channels[static_cast<size_t>(selected_)];
        if (selected.enabled && selected.name == "CH0") {
            selectedHw = 0;
        } else if (selected.enabled && selected.name == "CH1") {
            selectedHw = 1;
        }
    }
    if (selectedHw >= 0) {
        return selectedHw;
    }
    if (capture_) {
        for (const Channel& channel : capture_->channels) {
            if (!channel.enabled) {
                continue;
            }
            if (channel.name == "CH0") {
                return 0;
            }
            if (channel.name == "CH1") {
                return 1;
            }
        }
    }
    return (request_.channelMask == 0x02u) ? 1 : 0;
}

uint16_t App::autoTargetVdivForChannel(int hardwareChannel, const Channel& channel) const {
    constexpr size_t kChoiceCount =
        sizeof(kCaptureVdivChoicesMv) / sizeof(kCaptureVdivChoicesMv[0]);
    uint16_t currentMv = request_.channels[hardwareChannel].vdivMv;
    if (currentMv == 0) {
        currentMv = request_.vdivMv ? request_.vdivMv : 1000;
    }
    if (!capture_ || channel.samples.empty()) {
        return currentMv;
    }
    const Measurements m = measureVisible(channel, capture_->sampleRate, 0.0,
                                          std::max(capture_->duration(), 1e-9));
    if (!m.valid) {
        return currentMv;
    }
    const double span = std::max(0.0, m.maximum - m.minimum);
    const double center = (m.maximum + m.minimum) * 0.5;
    constexpr double kScreenDivs = 8.0; // leave one division of headroom
    constexpr double kMaxCenterDivs = 4.3;
    uint16_t chosenMv = kCaptureVdivChoicesMv[0];
    for (uint16_t mv : kCaptureVdivChoicesMv) {
        const double voltsPerDiv = static_cast<double>(mv) / 1000.0;
        if (span <= kScreenDivs * voltsPerDiv &&
            std::abs(center) <= kMaxCenterDivs * voltsPerDiv) {
            chosenMv = mv;
            break;
        }
        chosenMv = mv; // fall back to the largest scale
    }
    if (chosenMv < currentMv) {
        const double currentDiv = static_cast<double>(currentMv) / 1000.0;
        const double currentCapacity = kScreenDivs * currentDiv;
        const bool currentFits =
            span <= currentCapacity && std::abs(center) <= kMaxCenterDivs * currentDiv;
        const bool reasonablyUtilized =
            currentCapacity > 0.0 && span >= 0.30 * currentCapacity;
        const bool previouslyAutoSelected = lastAutoVdivMv_[hardwareChannel] == currentMv;
        if (currentFits && (previouslyAutoSelected || reasonablyUtilized)) {
            chosenMv = currentMv;
        }
    }
    // Hardware raw codes that hit the rails / DSView's near-clipping window
    // force at least one coarser gear, even if the visible trace is clipped
    // into a misleadingly small software span.
    if (channel.hardwareValid) {
        const bool over = channel.hardwareMinRaw == 0 || channel.hardwareMaxRaw == 255;
        const bool out = channel.hardwareMinRaw <= 0x20 || channel.hardwareMaxRaw >= 0xE0;
        if (over || out) {
            size_t index = kChoiceCount;
            for (size_t i = 0; i < kChoiceCount; ++i) {
                if (kCaptureVdivChoicesMv[i] == currentMv) {
                    index = i;
                    break;
                }
            }
            if (index < kChoiceCount - 1) {
                chosenMv = std::max(chosenMv, kCaptureVdivChoicesMv[index + 1]);
            }
        }
    }
    return chosenMv;
}

void App::cancelAuto() {
    const bool wasActive = autoActive_ || autoHorizontal_ || autoVertical_;
    autoActive_ = false;
    autoHorizontal_ = false;
    autoVertical_ = false;
    autoVerticalOver_[0] = autoVerticalOver_[1] = false;
    autoOverCount_[0] = autoOverCount_[1] = 0;
    autoDeadlineNs_ = 0;
    autoEvaluatedCaptureId_ = 0;
    if (wasActive) {
        // A user gesture taking over must not let an old Auto recapture reset
        // the view when it eventually arrives.
        pendingAutoFit_ = false;
        pendingAutoFitVersion_ = 0;
    }
}

void App::autoSet() {
    if (!capture_ || !captureSource_ || capture_->channels.empty()) {
        return;
    }
    // DSView ignores auto_start() while an Auto pass is already running.
    if (autoActive_) {
        return;
    }
    startAuto();
}

void App::startAuto() {
    if (!capture_ || !captureSource_) {
        return;
    }
    autoTimebasePending_ = false;
    autoTimebaseDeadlineNs_ = 0;
    pendingVerticalFit_ = false;
    autoActive_ = true;
    autoHorizontal_ = true;
    autoVertical_ = true;
    autoVerticalOver_[0] = autoVerticalOver_[1] = false;
    autoOverCount_[0] = autoOverCount_[1] = 0;
    autoDeadlineNs_ = SDL_GetTicksNS() + 10'000'000'000ULL;
    autoEvaluatedCaptureId_ = 0;
    autoStepCount_ = 0;
    for (int ch = 0; ch < 2; ++ch) {
        autoTargetVdivMv_[ch] = 0;
        autoChannelDone_[ch] = true;
    }

    const uint8_t mask = request_.channelMask ? request_.channelMask : 0x03u;
    const int refHw = autoReferenceHardwareChannel();
    // Match DsoSignal::auto_start(): Auto preselects free-running triggering
    // on the reference channel. The hardware source high nibble carries the
    // channel just like SR_CONF_TRIGGER_CHANNEL.
    request_.trigger.source = TriggerSource::Auto;
    if (refHw >= 0 && refHw < 2 && (mask & (1u << refHw))) {
        request_.trigger.autoChannel = static_cast<uint8_t>(refHw);
    }

    bool anyVertical = false;
    for (const Channel& channel : capture_->channels) {
        const int hw = channel.name == "CH0" ? 0 : (channel.name == "CH1" ? 1 : -1);
        if (hw < 0 || !channel.enabled || channel.samples.empty() ||
            !(mask & (1u << hw))) {
            continue;
        }
        autoTargetVdivMv_[hw] = autoTargetVdivForChannel(hw, channel);
        autoChannelDone_[hw] = false;
        anyVertical = true;
    }
    if (!anyVertical) {
        autoVertical_ = false;
    }
    evaluateAuto();
}

void App::evaluateAuto() {
    if (!autoActive_ || !capture_ || capture_->channels.empty()) {
        return;
    }
    if (capture_->id == autoEvaluatedCaptureId_) {
        return;
    }
    autoEvaluatedCaptureId_ = capture_->id;

    const double duration = std::max(capture_->duration(), 1e-9);
    const double rate = std::max(capture_->sampleRate, 1.0);
    const uint8_t mask = request_.channelMask ? request_.channelMask : 0x03u;
    CaptureRequest next = request_;
    bool changed = false;

    if (next.trigger.source != TriggerSource::Auto) {
        next.trigger.source = TriggerSource::Auto;
        changed = true;
    }
    const int refHw = autoReferenceHardwareChannel();
    if (refHw >= 0 && refHw < 2 && (mask & (1u << refHw)) &&
        next.trigger.autoChannel != static_cast<uint8_t>(refHw)) {
        next.trigger.autoChannel = static_cast<uint8_t>(refHw);
        changed = true;
    }

    auto channelIndexForHardware = [&](int hw) -> int {
        const std::string name = hw == 0 ? "CH0" : "CH1";
        for (int i = 0; i < static_cast<int>(capture_->channels.size()); ++i) {
            if (capture_->channels[static_cast<size_t>(i)].name == name) {
                return i;
            }
        }
        return -1;
    };

    // Reference channel measurements: prefer the FPGA's cycle counter when
    // present (DSView uses the same hardware fields), fall back to software
    // period detection for software/test sources.
    const int refIndex = channelIndexForHardware(refHw);
    double period = 0.0;
    if (refIndex >= 0) {
        const Channel& refChannel = capture_->channels[static_cast<size_t>(refIndex)];
        if (refChannel.enabled) {
            if (refChannel.hardwareValid && refChannel.hardwareLevelValid &&
                refChannel.hardwarePeriodSeconds > 0.0) {
                period = refChannel.hardwarePeriodSeconds;
            } else {
                const Measurements m = measureVisible(refChannel, rate, 0.0, duration);
                if (m.valid && m.frequency > 0.0) {
                    period = 1.0 / m.frequency;
                }
            }
        }
    }

    // Horizontal Auto step: DSView's convergence rule (roughly 2.5–6.7
    // periods on screen: period within 1.5–4 horizontal divisions). One
    // timebase step per applied capture keeps the display stable instead of
    // jumping directly to a point estimate.
    if (autoHorizontal_) {
        if (!(period > 0.0)) {
            autoHorizontal_ = false;
        } else {
            const double currentSpan =
                view_.spanX() > 0.0 ? view_.spanX() : duration;
            const double horiRes = currentSpan / 10.0;
            const double cycles = currentSpan / period;
            const bool tooFew = cycles < 3.0 || period > 4.0 * horiRes;
            const bool tooMany = cycles > 6.0 && period < 1.5 * horiRes;
            if (tooFew || tooMany) {
                const double nextSpan = std::clamp(
                    tooFew ? currentSpan * 2.0 : currentSpan * 0.5,
                    10e-6, kCaptureMaxSnapshotDurationSeconds);
                if (std::abs(nextSpan - currentSpan) > currentSpan * 1e-6) {
                    const AutoTimebasePlan plan = planAutoTimebase(nextSpan, mask);
                    if (plan.sampleRateHz != next.sampleRateHz ||
                        plan.samplesPerChannel != next.samplesPerChannel) {
                        next.sampleRateHz = plan.sampleRateHz;
                        next.samplesPerChannel = plan.samplesPerChannel;
                        changed = true;
                    } else {
                        autoHorizontal_ = false;
                    }
                } else {
                    autoHorizontal_ = false;
                }
            } else {
                autoHorizontal_ = false;
            }
        }
    }

    // Vertical Auto step: move each enabled hardware channel at most one gear
    // toward the target per frame, keep the signal midpoint centred with the
    // hardware offset DAC, and react to real FPGA over/out-of-range flags.
    if (autoVertical_) {
        bool anyPending = false;
        for (int hw = 0; hw < 2; ++hw) {
            if (autoChannelDone_[hw]) {
                continue;
            }
            const int index = channelIndexForHardware(hw);
            if (index < 0 || !(mask & (1u << hw))) {
                autoChannelDone_[hw] = true;
                continue;
            }
            const Channel& channel = capture_->channels[static_cast<size_t>(index)];
            if (!channel.enabled || channel.samples.empty()) {
                autoChannelDone_[hw] = true;
                continue;
            }
            constexpr size_t kChoiceCount =
                sizeof(kCaptureVdivChoicesMv) / sizeof(kCaptureVdivChoicesMv[0]);
            auto choiceIndex = [&](uint16_t mv) -> size_t {
                for (size_t i = 0; i < kChoiceCount; ++i) {
                    if (kCaptureVdivChoicesMv[i] == mv) {
                        return i;
                    }
                }
                return 6; // default 1 V/div
            };
            uint16_t currentMv = request_.channels[hw].vdivMv;
            if (currentMv == 0) {
                currentMv = request_.vdivMv ? request_.vdivMv : 1000;
            }
            size_t currentIndex = choiceIndex(currentMv);

            if (channel.hardwareValid) {
                const uint8_t rawMin = channel.hardwareMinRaw;
                const uint8_t rawMax = channel.hardwareMaxRaw;
                const bool over = rawMin == 0 || rawMax == 255;
                const bool out = rawMin <= 0x20 || rawMax >= 0xE0;
                const bool under = rawMax <= 0xA0 && rawMin >= 0x60;
                if (over) {
                    if (!autoVerticalOver_[hw]) {
                        autoOverCount_[hw] = 0;
                    }
                    autoVerticalOver_[hw] = true;
                }
                if (over || out) {
                    if (currentIndex < kChoiceCount - 1) {
                        const uint16_t coarser = kCaptureVdivChoicesMv[currentIndex + 1];
                        if (coarser > autoTargetVdivMv_[hw]) {
                            autoTargetVdivMv_[hw] = coarser;
                        }
                    }
                }
                if (autoVerticalOver_[hw] && under) {
                    if (++autoOverCount_[hw] > 16) {
                        autoVerticalOver_[hw] = false;
                    }
                } else {
                    autoOverCount_[hw] = 0;
                }
            }

            uint16_t targetMv = autoTargetVdivMv_[hw];
            if (targetMv == 0) {
                targetMv = currentMv;
            }
            const size_t targetIndex = choiceIndex(targetMv);
            size_t nextIndex = currentIndex;
            if (currentIndex < targetIndex) {
                nextIndex = currentIndex + 1;
            } else if (currentIndex > targetIndex) {
                nextIndex = currentIndex - 1;
            }
            const uint16_t nextMv = kCaptureVdivChoicesMv[nextIndex];

            const Measurements m = measureVisible(channel, rate, 0.0, duration);
            uint16_t nextOffset = request_.channels[hw].offsetCode;
            if (m.valid) {
                const double center = (m.maximum + m.minimum) * 0.5;
                const double voltsPerCount =
                    static_cast<double>(nextMv) * 10.0 / 235.0 / 1000.0;
                if (voltsPerCount > 0.0) {
                    const long offset =
                        std::lround(128.0 + center / voltsPerCount);
                    nextOffset = static_cast<uint16_t>(
                        std::clamp<long>(offset, 10, 245));
                }
            }
            bool thisChanged = false;
            if (next.channels[hw].vdivMv != nextMv) {
                next.channels[hw].vdivMv = nextMv;
                thisChanged = true;
            }
            // 1-count deadband: real ADC noise can wobble the computed centre
            // by a code or two; do not chase it with endless recaptures.
            if (std::abs(static_cast<int>(nextOffset) -
                         static_cast<int>(request_.channels[hw].offsetCode)) >= 2 &&
                next.channels[hw].offsetCode != nextOffset) {
                next.channels[hw].offsetCode = nextOffset;
                thisChanged = true;
            }
            if (thisChanged) {
                changed = true;
            }
            if (nextIndex == targetIndex && !thisChanged) {
                autoChannelDone_[hw] = true;
                lastAutoVdivMv_[hw] = targetMv;
            } else {
                anyPending = true;
            }
        }
        if (!anyPending) {
            autoVertical_ = false;
        }
    }

    // Trigger level: midpoint of the reference signal (hardware min/max
    // midpoint in DSView; equivalent visible-window measurement here).
    if (refIndex >= 0 && capture_->channels[static_cast<size_t>(refIndex)].enabled) {
        const Channel& refChannel = capture_->channels[static_cast<size_t>(refIndex)];
        const Measurements m = measureVisible(refChannel, rate, 0.0, duration);
        if (m.valid) {
            const double level = std::clamp((m.minimum + m.maximum) * 0.5, -20.0, 20.0);
            if (std::abs(level - request_.trigger.levelVolts) > 1e-6) {
                next.trigger.levelVolts = level;
                changed = true;
            }
        }
    }

    if (changed) {
        next.vdivMv = next.channels[0].vdivMv ? next.channels[0].vdivMv : next.vdivMv;
        request_ = next;
        autoTimebasePending_ = false;
        autoTimebaseDeadlineNs_ = 0;
        const bool finishing = !autoHorizontal_ && !autoVertical_;
        if (finishing) {
            autoActive_ = false;
            autoDeadlineNs_ = 0;
            autoEvaluatedCaptureId_ = 0;
        }
        markConfigChanged(true);
        pendingAutoFit_ = true;
        pendingAutoFitVersion_ = configVersion_;
        pendingViewSpanX_ = 0.0;
        fftAutoView_ = true;
        spectrumDirty_ = true;
        ++autoStepCount_;
        return;
    }

    // Even when the settings already match the target, a manual AUTO press
    // should refresh the capture once (DSView waits for the next frame too).
    if (autoStepCount_ == 0) {
        request_ = next;
        const bool finishing = !autoHorizontal_ && !autoVertical_;
        if (finishing) {
            autoActive_ = false;
            autoDeadlineNs_ = 0;
            autoEvaluatedCaptureId_ = 0;
        }
        markConfigChanged(true);
        pendingAutoFit_ = true;
        pendingAutoFitVersion_ = configVersion_;
        pendingViewSpanX_ = 0.0;
        fftAutoView_ = true;
        spectrumDirty_ = true;
        ++autoStepCount_;
        return;
    }

    autoActive_ = false;
    autoHorizontal_ = false;
    autoVertical_ = false;
    autoDeadlineNs_ = 0;
}

void App::fitX() {
    cancelAuto();
    autoTimebasePending_ = false;
    autoTimebaseDeadlineNs_ = 0;
    if (plotMode_ == PlotMode::Fft) {
        if (spectrum_.valid) {
            fftView_.xMin = 0.0;
            fftView_.xMax = static_cast<double>(spectrum_.freqHz.back());
            clampFftView();
        }
        return;
    }
    if (!capture_) {
        return;
    }
    const double duration = std::max(capture_->duration(), 1e-9);
    view_.xMin = 0.0;
    view_.xMax = duration;
    clampView();
    lastAutoTimebaseSpanX_ = view_.spanX();
    statsDirty_ = true;
}

void App::fitY(bool visibleOnly) {
    cancelAuto();
    if (plotMode_ == PlotMode::Fft) {
        fftView_.yMin = -150.0;
        fftView_.yMax = 10.0;
        clampFftView();
        fftAutoView_ = false;
        return;
    }
    if (!capture_) {
        return;
    }
    const double duration = capture_->duration();
    double t0 = visibleOnly ? std::max(view_.xMin, 0.0) : 0.0;
    double t1 = visibleOnly ? std::min(view_.xMax, duration) : duration;
    if (!(t1 > t0)) {
        t0 = 0.0;
        t1 = duration;
    }
    double low = std::numeric_limits<double>::infinity();
    double high = -std::numeric_limits<double>::infinity();
    for (const Channel& channel : capture_->channels) {
        if (!channel.enabled) {
            continue;
        }
        const Measurements m = measureVisible(channel, capture_->sampleRate, t0, t1);
        if (!m.valid) {
            continue;
        }
        low = std::min(low, m.minimum + channel.offset);
        high = std::max(high, m.maximum + channel.offset);
    }
    if (std::isfinite(low) && std::isfinite(high) && high > low) {
        const double pad = std::max((high - low) * 0.10, 0.05);
        view_.yMin = low - pad;
        view_.yMax = high + pad;
        clampView();
        statsDirty_ = true;
    }
}

void App::resetView() {
    cancelAuto();
    autoTimebasePending_ = false;
    autoTimebaseDeadlineNs_ = 0;
    if (plotMode_ == PlotMode::Fft) {
        fftAutoView_ = true;
        recomputeSpectrum();
        return;
    }
    view_ = defaultView();
    lastAutoTimebaseSpanX_ = view_.spanX();
    statsDirty_ = true;
}

void App::zoomX(double factor, float anchorX) {
    if (!(factor > 0.0)) {
        return;
    }
    cancelAuto();
    const Rect plot = hasLayout_ ? lastLayout_.plot : computeLayout().plot;
    const float ax = std::clamp(anchorX, plot.x, plot.right());
    if (plotMode_ == PlotMode::Fft) {
        if (!spectrum_.valid) {
            return;
        }
        const double anchorFreq = fftView_.timeAtX(ax, plot);
        const double oldSpan = fftView_.spanX();
        const double nyquist = static_cast<double>(spectrum_.freqHz.back());
        const double minSpan = std::max(spectrum_.resolutionHz * 0.5, 1e-3);
        const double newSpan = std::clamp(oldSpan * factor, minSpan, nyquist);
        const double ratio = newSpan / oldSpan;
        fftView_.xMin = anchorFreq - (anchorFreq - fftView_.xMin) * ratio;
        fftView_.xMax = fftView_.xMin + newSpan;
        clampFftView();
        fftAutoView_ = false;
        return;
    }
    if (!capture_) {
        return;
    }
    const double duration = std::max(capture_->duration(), 1e-9);
    const double anchorTime = view_.timeAtX(ax, plot);
    const double oldSpan = view_.spanX();
    const double minSpan = std::max(duration / 250'000.0, 8.0 / std::max(capture_->sampleRate, 1.0));
    const double maxSpan =
        std::min(duration * 3.0,
                 std::max(duration, kCaptureMaxSnapshotDurationSeconds));
    const double newSpan = std::clamp(oldSpan * factor, minSpan, maxSpan);
    const double ratio = newSpan / oldSpan;
    view_.xMin = anchorTime - (anchorTime - view_.xMin) * ratio;
    view_.xMax = view_.xMin + newSpan;
    clampView();
    statsDirty_ = true;
    scheduleAutoTimebase();
}

void App::zoomY(double factor, float anchorY) {
    if (!(factor > 0.0)) {
        return;
    }
    cancelAuto();
    const Rect plot = hasLayout_ ? lastLayout_.plot : computeLayout().plot;
    const float ay = std::clamp(anchorY, plot.y, plot.bottom());
    if (plotMode_ == PlotMode::Fft) {
        if (!spectrum_.valid) {
            return;
        }
        const double anchorDb = fftView_.voltageAtY(ay, plot);
        const double oldSpan = fftView_.spanY();
        const double newSpan = std::clamp(oldSpan * factor, 6.0, 240.0);
        const double ratio = newSpan / oldSpan;
        fftView_.yMin = anchorDb - (anchorDb - fftView_.yMin) * ratio;
        fftView_.yMax = fftView_.yMin + newSpan;
        clampFftView();
        fftAutoView_ = false;
        return;
    }
    const double anchorVoltage = view_.voltageAtY(ay, plot);
    const double oldSpan = view_.spanY();
    const double newSpan = std::clamp(oldSpan * factor, 0.02, 80.0);
    const double ratio = newSpan / oldSpan;
    view_.yMin = anchorVoltage - (anchorVoltage - view_.yMin) * ratio;
    view_.yMax = view_.yMin + newSpan;
    clampView();
    statsDirty_ = true;
}

void App::panXByPixels(float dx) {
    if (!capture_ || !hasLayout_) {
        return;
    }
    cancelAuto();
    Viewport& vp = activeView();
    const double units = vp.spanX() / std::max(1.0f, lastLayout_.plot.w);
    vp.xMin -= static_cast<double>(dx) * units;
    vp.xMax -= static_cast<double>(dx) * units;
    if (plotMode_ == PlotMode::Fft) {
        clampFftView();
        fftAutoView_ = false;
    } else {
        clampView();
        statsDirty_ = true;
    }
}

void App::clampView() {
    if (!(view_.xMax > view_.xMin)) {
        view_.xMax = view_.xMin + 0.01;
    }
    if (!(view_.yMax > view_.yMin)) {
        view_.yMax = view_.yMin + 0.1;
    }

    const double duration = capture_ ? std::max(capture_->duration(), 1e-9) : 0.01;
    const double sampleRate = capture_ ? std::max(capture_->sampleRate, 1.0) : 1.0;

    const double minSpanX = std::max(duration / 250'000.0, 8.0 / sampleRate);
    const double maxSpanX =
        std::min(duration * 3.0,
                 std::max(duration, kCaptureMaxSnapshotDurationSeconds));
    double spanX = view_.spanX();
    if (spanX < minSpanX) {
        const double center = (view_.xMin + view_.xMax) * 0.5;
        spanX = minSpanX;
        view_.xMin = center - spanX * 0.5;
        view_.xMax = center + spanX * 0.5;
    } else if (spanX > maxSpanX) {
        const double center = (view_.xMin + view_.xMax) * 0.5;
        spanX = maxSpanX;
        view_.xMin = center - spanX * 0.5;
        view_.xMax = center + spanX * 0.5;
    }
    const double xLo = -0.5 * duration;
    const double xHi = 1.5 * duration;
    if (spanX >= xHi - xLo) {
        const double center = 0.5 * duration;
        view_.xMin = center - spanX * 0.5;
        view_.xMax = center + spanX * 0.5;
    } else {
        if (view_.xMin < xLo) {
            view_.xMin = xLo;
            view_.xMax = xLo + spanX;
        }
        if (view_.xMax > xHi) {
            view_.xMax = xHi;
            view_.xMin = xHi - spanX;
        }
    }

    const double minSpanY = 0.02;
    const double maxSpanY = 80.0;
    double spanY = view_.spanY();
    if (spanY < minSpanY) {
        const double center = (view_.yMin + view_.yMax) * 0.5;
        spanY = minSpanY;
        view_.yMin = center - spanY * 0.5;
        view_.yMax = center + spanY * 0.5;
    } else if (spanY > maxSpanY) {
        const double center = (view_.yMin + view_.yMax) * 0.5;
        spanY = maxSpanY;
        view_.yMin = center - spanY * 0.5;
        view_.yMax = center + spanY * 0.5;
    }
    const double yLo = -40.0;
    const double yHi = 40.0;
    if (spanY >= yHi - yLo) {
        view_.yMin = -spanY * 0.5;
        view_.yMax = spanY * 0.5;
    } else {
        if (view_.yMin < yLo) {
            view_.yMin = yLo;
            view_.yMax = yLo + spanY;
        }
        if (view_.yMax > yHi) {
            view_.yMax = yHi;
            view_.yMin = yHi - spanY;
        }
    }
}

void App::recomputeMeasurements() {
    statsDirty_ = false;
    if (!capture_) {
        channelMeasurements_.clear();
        return;
    }
    channelMeasurements_.assign(capture_->channels.size(), Measurements{});
    for (size_t i = 0; i < capture_->channels.size(); ++i) {
        const Channel& channel = capture_->channels[i];
        if (!channel.enabled || channel.samples.empty()) {
            continue;
        }
        channelMeasurements_[i] =
            measureVisible(channel, capture_->sampleRate, view_.xMin, view_.xMax);
    }
}

std::pair<double, double> App::overviewYRange() const {
    double low = std::numeric_limits<double>::infinity();
    double high = -std::numeric_limits<double>::infinity();
    if (capture_) {
        for (const Channel& channel : capture_->channels) {
            if (!channel.enabled || channel.samples.empty()) {
                continue;
            }
            float minimum = std::numeric_limits<float>::infinity();
            float maximum = -std::numeric_limits<float>::infinity();
            for (float value : channel.samples) {
                minimum = std::min(minimum, value);
                maximum = std::max(maximum, value);
            }
            low = std::min(low, static_cast<double>(minimum) + channel.offset);
            high = std::max(high, static_cast<double>(maximum) + channel.offset);
        }
    }
    if (!std::isfinite(low) || !std::isfinite(high) || !(high > low)) {
        return {-1.0, 1.0};
    }
    const double pad = std::max((high - low) * 0.08, 0.02);
    return {low - pad, high + pad};
}

Rect App::overviewViewportRect(const Layout& layout) const {
    const Rect& box = layout.overview;
    if (!capture_) {
        return {box.x, box.y + 2.0f, std::max(10.0f, box.w * 0.5f), box.h - 4.0f};
    }
    const double duration = std::max(capture_->duration(), 1e-12);
    const double t0 = std::clamp(view_.xMin / duration, 0.0, 1.0);
    const double t1 = std::clamp(view_.xMax / duration, 0.0, 1.0);
    float x0 = box.x + static_cast<float>(t0) * box.w;
    float x1 = box.x + static_cast<float>(t1) * box.w;
    const float minWidth = 10.0f;
    if (x1 - x0 < minWidth) {
        const float center = (x0 + x1) * 0.5f;
        x0 = center - minWidth * 0.5f;
        x1 = center + minWidth * 0.5f;
        if (x0 < box.x) {
            x0 = box.x;
            x1 = x0 + minWidth;
        }
        if (x1 > box.right()) {
            x1 = box.right();
            x0 = x1 - minWidth;
        }
    }
    return Rect{x0, box.y + 2.0f, std::max(1.0f, x1 - x0), std::max(1.0f, box.h - 4.0f)};
}

double App::overviewTimeAtX(const Layout& layout, float x) const {
    if (!capture_) {
        return 0.0;
    }
    const Rect& box = layout.overview;
    const double fraction = std::clamp(static_cast<double>((x - box.x) / std::max(1.0f, box.w)), 0.0, 1.0);
    return fraction * capture_->duration();
}

std::string App::formatSi(double value, std::string_view unit, int decimals, bool showSign) const {
    if (!std::isfinite(value)) {
        return "\xE2\x80\x94";
    }
    const double absValue = std::fabs(value);
    const char* prefix = "";
    double scale = 1.0;
    if (absValue >= 1e9) {
        prefix = "G";
        scale = 1e9;
    } else if (absValue >= 1e6) {
        prefix = "M";
        scale = 1e6;
    } else if (absValue >= 1e3) {
        prefix = "k";
        scale = 1e3;
    } else if (absValue >= 1.0) {
        prefix = "";
        scale = 1.0;
    } else if (absValue >= 1e-3) {
        prefix = "m";
        scale = 1e-3;
    } else if (absValue >= 1e-6) {
        prefix = "\xC2\xB5";
        scale = 1e-6;
    } else if (absValue >= 1e-9) {
        prefix = "n";
        scale = 1e-9;
    } else if (absValue > 0.0) {
        prefix = "p";
        scale = 1e-12;
    }
    const double scaled = value / scale;
    char buffer[80];
    std::snprintf(buffer, sizeof(buffer), "%.*f", std::clamp(decimals, 0, 9), scaled);
    std::string number = buffer;
    bool allZero = true;
    for (char c : number) {
        if (c >= '1' && c <= '9') {
            allZero = false;
            break;
        }
    }
    if (allZero) {
        number = number.front() == '-' ? number.substr(1) : number;
    }
    if (showSign && !number.empty() && number.front() != '-' && !allZero) {
        number.insert(number.begin(), '+');
    }
    return number + " " + std::string(prefix) + std::string(unit);
}

// ---------------------------------------------------------------------------
// Cursor, hit testing, interaction
// ---------------------------------------------------------------------------

bool App::mouseIn(const Rect& rect) const {
    return rect.contains(mouse_);
}

const App::HitTarget* App::targetAt(Vec2 point) const {
    for (auto it = hitTargets_.rbegin(); it != hitTargets_.rend(); ++it) {
        if (it->rect.contains(point)) {
            return &(*it);
        }
    }
    return nullptr;
}

void App::updateCursor() {
    CursorKind kind = CursorKind::Default;
    if (dragMode_ == DragMode::Pan) {
        kind = CursorKind::Grab;
    } else if (dragMode_ == DragMode::MoveChannel || dragMode_ == DragMode::TriggerLevel) {
        kind = CursorKind::NSResize;
    } else if (dragMode_ == DragMode::OverviewLeft || dragMode_ == DragMode::OverviewRight ||
               dragMode_ == DragMode::TriggerPosition) {
        kind = CursorKind::EWResize;
    } else if (dragMode_ == DragMode::OverviewMove) {
        kind = CursorKind::Grab;
    } else if (!mouseDown_) {
        if (targetAt(mouse_) != nullptr) {
            kind = CursorKind::Pointer;
        } else if (hasLayout_) {
            const Layout& layout = lastLayout_;
            if (layout.plot.contains(mouse_)) {
                if (plotMode_ == PlotMode::Fft) {
                    kind = CursorKind::Grab;
                } else if (triggerPositionHit_.contains(mouse_)) {
                    kind = CursorKind::EWResize;
                } else if (triggerLevelHit_.contains(mouse_)) {
                    kind = CursorKind::NSResize;
                } else {
                    kind = hoveredChannel_ >= 0 ? CursorKind::NSResize : CursorKind::Grab;
                }
            } else if (plotMode_ == PlotMode::Time && layout.yAxis.contains(mouse_)) {
                kind = rulerChannelAt(layout, mouse_) >= 0 ? CursorKind::NSResize
                                                            : CursorKind::Default;
            } else if (plotMode_ == PlotMode::Time && layout.overview.contains(mouse_)) {
                const Rect visible = overviewViewportRect(layout);
                if (std::abs(mouse_.x - visible.x) <= 7.0f ||
                    std::abs(mouse_.x - visible.right()) <= 7.0f) {
                    kind = CursorKind::EWResize;
                } else {
                    kind = CursorKind::Grab;
                }
            }
        }
    }

    if (kind != cursorKind_) {
        const int index = static_cast<int>(kind);
        if (index >= 0 && index < 6 && cursors_[index]) {
            SDL_SetCursor(cursors_[index]);
            cursorKind_ = kind;
        }
    }
}

int App::hitTestChannel(Vec2 point) const {
    if (!capture_ || !hasLayout_ || !lastLayout_.plot.contains(point) ||
        plotMode_ != PlotMode::Time) {
        return -1;
    }
    const Rect& plot = lastLayout_.plot;
    const double sampleRate = capture_->sampleRate;
    constexpr float kPickThreshold = 8.0f;
    int best = -1;
    float bestDistance = kPickThreshold + 0.001f;

    for (int i = 0; i < static_cast<int>(capture_->channels.size()); ++i) {
        const Channel& channel = capture_->channels[static_cast<size_t>(i)];
        if (!channel.enabled) {
            continue;
        }
        const VerticalSpan span = traceSpanAtX(channel, view_, plot, sampleRate, point.x);
        if (!span.valid) {
            continue;
        }
        float distance = 0.0f;
        if (point.y < span.top) {
            distance = span.top - point.y;
        } else if (point.y > span.bottom) {
            distance = point.y - span.bottom;
        }
        // Give the already selected trace a tiny tie-break advantage.
        if (i == selected_) {
            distance -= 0.6f;
        }
        if (distance < bestDistance) {
            bestDistance = distance;
            best = i;
        }
    }
    return best;
}

void App::activateTarget(const HitTarget& target) {
    switch (target.action) {
    case Action::RunToggle: {
        cancelAuto();
        running_ = !running_;
        const uint64_t now = SDL_GetTicksNS();
        if (running_) {
            forceRecapture_ = false;
            nextAcquireNs_ = now + 30'000'000ULL;
            lastAcquireNs_ = now;
        } else {
            forceRecapture_ = false;
            triggerWaiting_ = false;
            nextAcquireNs_ = now;
        }
        break;
    }
    case Action::SingleShot:
        cancelAuto();
        // Bump the config version so a capture that was already in flight for
        // the previous continuous run cannot satisfy Single and clear
        // forceRecapture_; Single always ends with a fresh acquisition.
        ++configVersion_;
        running_ = false;
        forceRecapture_ = true;
        if (!isCaptureBusy()) {
            requestHardwareCapture();
        }
        break;
    case Action::AutoSet:
        autoSet();
        break;
    case Action::FitX:
        fitX();
        break;
    case Action::FitY:
        fitY(true);
        break;
    case Action::ResetView:
        resetView();
        break;
    case Action::ToggleFft:
        toggleFftMode();
        break;
    case Action::CycleFftWindow:
        fftWindow_ = static_cast<SpectrumWindow>(
            (static_cast<int>(fftWindow_) + 1) %
            (static_cast<int>(SpectrumWindow::Rectangular) + 1));
        spectrumContext_.clear();
        spectrumDirty_ = true;
        if (plotMode_ == PlotMode::Fft) {
            fftAutoView_ = false;
        }
        break;
    case Action::ToggleFftAverage:
        fftAverage_ = !fftAverage_;
        spectrumContext_.clear();
        spectrumDirty_ = true;
        if (plotMode_ == PlotMode::Fft) {
            fftAutoView_ = false;
        }
        break;
    case Action::SelectChannel:
        if (capture_ && target.channel >= 0 &&
            static_cast<size_t>(target.channel) < capture_->channels.size()) {
            selected_ = target.channel;
            statsDirty_ = true;
            spectrumDirty_ = true;
            if (plotMode_ == PlotMode::Fft) {
                fftAutoView_ = true;
            }
        }
        break;
    case Action::ToggleChannel:
        if (capture_ && target.channel >= 0 &&
            static_cast<size_t>(target.channel) < capture_->channels.size()) {
            Channel& channel = capture_->channels[static_cast<size_t>(target.channel)];
            channel.enabled = !channel.enabled;
            statsDirty_ = true;
            if (!channel.enabled && hoveredChannel_ == target.channel) {
                hoveredChannel_ = -1;
            }
        }
        break;
    case Action::ToggleCoupling:
        if (target.channel >= 0 && target.channel < 2) {
            cancelAuto();
            request_.channels[target.channel].acCoupling =
                !request_.channels[target.channel].acCoupling;
            markConfigChanged(true);
            pendingVerticalFit_ = true;
            pendingVerticalFitVersion_ = configVersion_;
        }
        break;
    case Action::VdivDown:
        stepChannelVdiv(target.channel, -1);
        break;
    case Action::VdivUp:
        stepChannelVdiv(target.channel, 1);
        break;
    case Action::SetCaptureMode:
        if (target.channel == 0x01 || target.channel == 0x02 || target.channel == 0x03) {
            setCaptureMode(static_cast<uint8_t>(target.channel));
        }
        break;
    case Action::SetMathOp:
        if (target.channel >= 0 && target.channel <= static_cast<int>(MathOp::Divide)) {
            mathOp_ = static_cast<MathOp>(target.channel);
            applyMathChannel();
            if (plotMode_ == PlotMode::Fft) {
                fftAutoView_ = true;
            }
        }
        break;
    case Action::SetTriggerSource:
        if (target.channel >= 0 && target.channel <= static_cast<int>(TriggerSource::Ch0OrCh1)) {
            const TriggerSource source = static_cast<TriggerSource>(target.channel);
            if (!triggerSourceUsable(source)) {
                break;
            }
            cancelAuto();
            request_.trigger.source = source;
            if (source == TriggerSource::Auto) {
                const uint8_t mask = request_.channelMask ? request_.channelMask : 0x03u;
                const int hw = autoReferenceHardwareChannel();
                if (hw >= 0 && hw < 2 && (mask & (1u << hw))) {
                    request_.trigger.autoChannel = static_cast<uint8_t>(hw);
                }
            }
            markConfigChanged(true);
        }
        break;
    case Action::SetTriggerSlope:
        cancelAuto();
        request_.trigger.falling = target.channel == 1;
        markConfigChanged(true);
        break;
    case Action::AdjustTriggerLevel: {
        cancelAuto();
        const double next = std::clamp(request_.trigger.levelVolts +
                                           static_cast<double>(target.channel) * 0.1,
                                       -20.0, 20.0);
        if (std::abs(next - request_.trigger.levelVolts) > 1e-9) {
            request_.trigger.levelVolts = next;
            markConfigChanged(true);
        }
        break;
    }
    case Action::AutoTriggerLevel:
        setTriggerLevelToSignal();
        break;
    case Action::FixClippedRange:
        fixClippedRanges();
        break;
    case Action::AdjustHoldoff: {
        cancelAuto();
        const int64_t delta = static_cast<int64_t>(target.channel) * 100'000LL; // 100 us steps
        const uint64_t next = static_cast<uint64_t>(std::clamp<int64_t>(
            static_cast<int64_t>(request_.trigger.holdoffNs) + delta, 0LL, 5'000'000LL));
        if (next != request_.trigger.holdoffNs) {
            request_.trigger.holdoffNs = next;
            markConfigChanged(true);
        }
        break;
    }
    case Action::AdjustMargin: {
        cancelAuto();
        const int next = std::clamp(static_cast<int>(request_.trigger.margin) + target.channel, 0, 15);
        if (next != static_cast<int>(request_.trigger.margin)) {
            request_.trigger.margin = static_cast<uint8_t>(next);
            markConfigChanged(true);
        }
        break;
    }
    case Action::None:
        break;
    }
}

void App::handleEvent(const SDL_Event& event) {
    switch (event.type) {
    case SDL_EVENT_QUIT:
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        quit_ = true;
        break;
    case SDL_EVENT_KEY_DOWN: {
        const SDL_Keycode key = event.key.key;
        if (key == SDLK_LSHIFT || key == SDLK_RSHIFT) {
            shiftDown_ = true;
        } else if (key == SDLK_LCTRL || key == SDLK_RCTRL || key == SDLK_LGUI || key == SDLK_RGUI) {
            ctrlDown_ = true;
        }
        handleKeyDown(event.key);
        break;
    }
    case SDL_EVENT_KEY_UP: {
        const SDL_Keycode key = event.key.key;
        if (key == SDLK_LSHIFT || key == SDLK_RSHIFT) {
            shiftDown_ = false;
        } else if (key == SDLK_LCTRL || key == SDLK_RCTRL || key == SDLK_LGUI ||
                   key == SDLK_RGUI) {
            ctrlDown_ = false;
        }
        break;
    }
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (event.button.button == SDL_BUTTON_LEFT) {
            handleMouseDown(event.button);
        }
        break;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (event.button.button == SDL_BUTTON_LEFT) {
            handleMouseUp(event.button);
        }
        break;
    case SDL_EVENT_MOUSE_MOTION:
        handleMouseMotion(event.motion);
        break;
    case SDL_EVENT_MOUSE_WHEEL:
        handleMouseWheel(event.wheel);
        break;
    default:
        break;
    }
}

void App::handleMouseDown(const SDL_MouseButtonEvent& event) {
    mouse_ = {event.x, event.y};
    activeAction_ = Action::None;
    activeChannel_ = -1;

    if (!hasLayout_) {
        return;
    }

    // Double click on the plot resets the active view, even over a trace.
    if (event.clicks >= 2 && lastLayout_.plot.contains(mouse_) && targetAt(mouse_) == nullptr) {
        if (plotMode_ == PlotMode::Fft) {
            fftAutoView_ = true;
            recomputeSpectrum();
        } else {
            resetView();
        }
        dragMode_ = DragMode::None;
        dragChannel_ = -1;
        mouseDown_ = false;
        updateCursor();
        return;
    }

    if (const HitTarget* target = targetAt(mouse_)) {
        activeAction_ = target->action;
        activeChannel_ = target->channel;
        mouseDown_ = true;
        dragMode_ = DragMode::None;
        activateTarget(*target);
        updateCursor();
        return;
    }

    const Layout& layout = lastLayout_;
    if (layout.plot.contains(mouse_)) {
        cancelAuto();
        if (plotMode_ == PlotMode::Fft) {
            dragMode_ = DragMode::Pan;
            dragChannel_ = -1;
            dragStartView_ = fftView_;
            dragStartMouse_ = mouse_;
            mouseDown_ = true;
            dragMoved_ = false;
        } else if (triggerPositionHit_.contains(mouse_)) {
            dragMode_ = DragMode::TriggerPosition;
            dragChannel_ = -1;
            dragStartTriggerPosition_ = request_.trigger.positionPercent;
            dragStartMouse_ = mouse_;
            mouseDown_ = true;
            dragMoved_ = false;
        } else if (triggerLevelHit_.contains(mouse_)) {
            dragMode_ = DragMode::TriggerLevel;
            dragChannel_ = -1;
            dragStartTriggerLevel_ = request_.trigger.levelVolts;
            dragStartMouse_ = mouse_;
            mouseDown_ = true;
            dragMoved_ = false;
        } else {
            const int hit = hitTestChannel(mouse_);
            if (hit >= 0) {
                selected_ = hit;
                statsDirty_ = true;
                spectrumDirty_ = true;
                dragMode_ = DragMode::MoveChannel;
                dragChannel_ = hit;
                dragStartOffset_ = capture_->channels[static_cast<size_t>(hit)].offset;
                dragStartMouse_ = mouse_;
                mouseDown_ = true;
                dragMoved_ = false;
                hoveredChannel_ = hit;
            } else {
                dragMode_ = DragMode::Pan;
                dragChannel_ = -1;
                dragStartView_ = view_;
                dragStartMouse_ = mouse_;
                mouseDown_ = true;
                dragMoved_ = false;
            }
        }
    } else if (plotMode_ == PlotMode::Time && layout.yAxis.contains(mouse_)) {
        const int hit = rulerChannelAt(layout, mouse_);
        if (hit >= 0) {
            selected_ = hit;
            statsDirty_ = true;
            spectrumDirty_ = true;
            dragMode_ = DragMode::MoveChannel;
            dragChannel_ = hit;
            dragStartOffset_ = capture_->channels[static_cast<size_t>(hit)].offset;
            dragStartMouse_ = mouse_;
            mouseDown_ = true;
            dragMoved_ = false;
            hoveredChannel_ = hit;
        } else {
            mouseDown_ = true;
            dragMode_ = DragMode::None;
        }
    } else if (plotMode_ == PlotMode::Time && layout.overview.contains(mouse_)) {
        cancelAuto();
        const Rect visible = overviewViewportRect(layout);
        if (std::abs(mouse_.x - visible.x) <= 7.0f) {
            dragMode_ = DragMode::OverviewLeft;
        } else if (std::abs(mouse_.x - visible.right()) <= 7.0f) {
            dragMode_ = DragMode::OverviewRight;
        } else {
            if (!visible.contains(mouse_)) {
                const double t = overviewTimeAtX(layout, mouse_.x);
                const double span = view_.spanX();
                view_.xMin = t - span * 0.5;
                view_.xMax = view_.xMin + span;
                clampView();
                statsDirty_ = true;
            }
            dragMode_ = DragMode::OverviewMove;
            // A manual pan takes precedence over a not-yet-applied smart
            // timebase recapture, which would otherwise recenter the view.
            autoTimebasePending_ = false;
            autoTimebaseDeadlineNs_ = 0;
        }
        dragStartView_ = view_;
        dragStartMouse_ = mouse_;
        mouseDown_ = true;
        dragMoved_ = false;
    } else {
        mouseDown_ = true;
        dragMode_ = DragMode::None;
    }
    updateCursor();
}

void App::handleMouseUp(const SDL_MouseButtonEvent& event) {
    mouse_ = {event.x, event.y};
    bool configChangedByDrag = false;
    const bool timeSpanChangedByDrag =
        (dragMode_ == DragMode::OverviewLeft || dragMode_ == DragMode::OverviewRight) &&
        dragMoved_;
    if (dragMode_ == DragMode::Pan && !dragMoved_ && hasLayout_ &&
        plotMode_ == PlotMode::Time && lastLayout_.plot.contains(mouse_)) {
        selected_ = -1;
        statsDirty_ = true;
        spectrumDirty_ = true;
    }
    if (dragMode_ == DragMode::TriggerLevel &&
        std::abs(request_.trigger.levelVolts - dragStartTriggerLevel_) > 1e-12) {
        configChangedByDrag = true;
    }
    if (dragMode_ == DragMode::TriggerPosition &&
        request_.trigger.positionPercent != dragStartTriggerPosition_) {
        configChangedByDrag = true;
    }
    activeAction_ = Action::None;
    activeChannel_ = -1;
    dragMode_ = DragMode::None;
    dragChannel_ = -1;
    mouseDown_ = false;
    dragMoved_ = false;
    if (configChangedByDrag) {
        markConfigChanged(true);
    }
    if (timeSpanChangedByDrag) {
        scheduleAutoTimebase();
    }
    updateCursor();
}

void App::handleMouseMotion(const SDL_MouseMotionEvent& event) {
    mouse_ = {event.x, event.y};
    if (!mouseDown_ || dragMode_ == DragMode::None || !hasLayout_ || !capture_) {
        if (!hasLayout_ || targetAt(mouse_) != nullptr) {
            hoveredChannel_ = -1;
        }
        updateCursor();
        return;
    }

    const Layout& layout = lastLayout_;
    const float dx = mouse_.x - dragStartMouse_.x;
    const float dy = mouse_.y - dragStartMouse_.y;
    if (std::abs(dx) > 2.0f || std::abs(dy) > 2.0f) {
        dragMoved_ = true;
    }
    const double duration = std::max(capture_->duration(), 1e-12);

    switch (dragMode_) {
    case DragMode::Pan: {
        if (plotMode_ == PlotMode::Fft) {
            fftView_ = dragStartView_;
            const double unitsX = dragStartView_.spanX() / std::max(1.0f, layout.plot.w);
            const double unitsY = dragStartView_.spanY() / std::max(1.0f, layout.plot.h);
            fftView_.xMin -= static_cast<double>(dx) * unitsX;
            fftView_.xMax -= static_cast<double>(dx) * unitsX;
            fftView_.yMin += static_cast<double>(dy) * unitsY;
            fftView_.yMax += static_cast<double>(dy) * unitsY;
            clampFftView();
            fftAutoView_ = false;
        } else {
            const double unitsX = dragStartView_.spanX() / std::max(1.0f, layout.plot.w);
            const double unitsY = dragStartView_.spanY() / std::max(1.0f, layout.plot.h);
            view_ = dragStartView_;
            view_.xMin -= static_cast<double>(dx) * unitsX;
            view_.xMax -= static_cast<double>(dx) * unitsX;
            // Positive dy means the pointer moved downwards: shift the visible
            // voltage range upward so the waveform follows the pointer, matching
            // the horizontal pan and trace-drag behaviour.
            view_.yMin += static_cast<double>(dy) * unitsY;
            view_.yMax += static_cast<double>(dy) * unitsY;
            clampView();
            statsDirty_ = true;
        }
        break;
    }
    case DragMode::MoveChannel: {
        if (dragChannel_ >= 0 &&
            static_cast<size_t>(dragChannel_) < capture_->channels.size()) {
            Channel& channel = capture_->channels[static_cast<size_t>(dragChannel_)];
            const double unitsY = view_.spanY() / std::max(1.0f, layout.plot.h);
            channel.offset = std::clamp(dragStartOffset_ - static_cast<double>(dy) * unitsY,
                                        -30.0, 30.0);
            selected_ = dragChannel_;
            spectrumDirty_ = true;
        }
        break;
    }
    case DragMode::TriggerLevel: {
        const double unitsY = view_.spanY() / std::max(1.0f, layout.plot.h);
        request_.trigger.levelVolts =
            std::clamp(dragStartTriggerLevel_ - static_cast<double>(dy) * unitsY, -20.0, 20.0);
        break;
    }
    case DragMode::TriggerPosition: {
        // positionPercent is a fraction of the full capture record, not of the
        // currently visible time window. Scale pixel motion by viewSpan/duration
        // so the marker tracks the pointer even when zoomed/panned in time.
        const double pctPerPixel =
            (view_.spanX() / std::max(duration, 1e-12)) * 100.0 /
            static_cast<double>(std::max(1.0f, layout.plot.w));
        const int pct = dragStartTriggerPosition_ +
                        static_cast<int>(std::lround(static_cast<double>(dx) * pctPerPixel));
        request_.trigger.positionPercent = std::clamp(pct, 1, 99);
        break;
    }
    case DragMode::OverviewMove: {
        const double dt = static_cast<double>(dx) / std::max(1.0f, layout.overview.w) * duration;
        // The highlighted window follows the pointer: dragging right moves the
        // visible time window later in the capture.
        view_.xMin = dragStartView_.xMin + dt;
        view_.xMax = dragStartView_.xMax + dt;
        clampView();
        statsDirty_ = true;
        break;
    }
    case DragMode::OverviewLeft: {
        const double dt = static_cast<double>(dx) / std::max(1.0f, layout.overview.w) * duration;
        const double minSpan = std::max(duration / 250'000.0,
                                        8.0 / std::max(capture_->sampleRate, 1.0));
        view_.xMin = std::min(dragStartView_.xMin + dt, dragStartView_.xMax - minSpan);
        view_.xMax = dragStartView_.xMax;
        clampView();
        statsDirty_ = true;
        break;
    }
    case DragMode::OverviewRight: {
        const double dt = static_cast<double>(dx) / std::max(1.0f, layout.overview.w) * duration;
        const double minSpan = std::max(duration / 250'000.0,
                                        8.0 / std::max(capture_->sampleRate, 1.0));
        view_.xMax = std::max(dragStartView_.xMax + dt, dragStartView_.xMin + minSpan);
        view_.xMin = dragStartView_.xMin;
        clampView();
        statsDirty_ = true;
        break;
    }
    case DragMode::None:
        break;
    }
    updateCursor();
}

void App::handleMouseWheel(const SDL_MouseWheelEvent& event) {
    mouse_ = {event.mouse_x, event.mouse_y};
    if (mouseDown_ || !hasLayout_ || !capture_) {
        return;
    }

    float wy = event.y;
    if (wy == 0.0f && event.integer_y != 0) {
        wy = static_cast<float>(event.integer_y);
    }
    if (wy == 0.0f) {
        if (event.x != 0.0f && lastLayout_.plot.contains(mouse_)) {
            panXByPixels(event.x * 22.0f);
        }
        return;
    }

    const double factor = std::pow(0.86, static_cast<double>(wy));
    const bool shift = shiftDown_;
    const bool ctrl = ctrlDown_;
    const Layout& layout = lastLayout_;

    if (layout.plot.contains(mouse_)) {
        const float ax = std::clamp(mouse_.x, layout.plot.x, layout.plot.right());
        const float ay = std::clamp(mouse_.y, layout.plot.y, layout.plot.bottom());
        if (ctrl) {
            zoomX(factor, ax);
            zoomY(factor, ay);
        } else if (shift) {
            zoomY(factor, ay);
        } else {
            zoomX(factor, ax);
        }
    } else if (layout.yAxis.contains(mouse_) && mouse_.y >= layout.plot.y &&
               mouse_.y <= layout.plot.bottom()) {
        zoomY(factor, std::clamp(mouse_.y, layout.plot.y, layout.plot.bottom()));
    } else if (mouse_.x >= layout.plot.x && mouse_.x <= layout.plot.right() &&
               mouse_.y >= layout.plot.bottom() && mouse_.y <= layout.overviewHeader.bottom()) {
        zoomX(factor, std::clamp(mouse_.x, layout.plot.x, layout.plot.right()));
    } else if (plotMode_ == PlotMode::Time && layout.overview.contains(mouse_)) {
        zoomX(factor, layout.plot.centerX());
    } else {
        return;
    }
    updateCursor();
}

void App::handleKeyDown(const SDL_KeyboardEvent& event) {
    const SDL_Keycode key = event.key;
    if (event.repeat) {
        if (key == '=' || key == '+' || key == SDLK_KP_PLUS) {
            const Rect plot = hasLayout_ ? lastLayout_.plot : computeLayout().plot;
            zoomX(0.88, plot.centerX());
            updateCursor();
        } else if (key == '-' || key == SDLK_KP_MINUS) {
            const Rect plot = hasLayout_ ? lastLayout_.plot : computeLayout().plot;
            zoomX(1.0 / 0.88, plot.centerX());
            updateCursor();
        }
        return;
    }

    HitTarget target;
    switch (key) {
    case SDLK_SPACE:
        target.action = Action::RunToggle;
        activateTarget(target);
        break;
    case 's':
    case 'S':
        target.action = Action::SingleShot;
        activateTarget(target);
        break;
    case 'r':
    case 'R':
        resetView();
        break;
    case 'x':
    case 'X':
        fitX();
        break;
    case 'y':
    case 'Y':
        fitY(true);
        break;
    case 'a':
    case 'A':
        autoSet();
        break;
    case 'f':
    case 'F':
        toggleFftMode();
        break;
    case 'w':
    case 'W':
        if (plotMode_ == PlotMode::Fft) {
            target.action = Action::CycleFftWindow;
            activateTarget(target);
        }
        break;
    case 'v':
    case 'V':
        if (plotMode_ == PlotMode::Fft) {
            target.action = Action::ToggleFftAverage;
            activateTarget(target);
        }
        break;
    case SDLK_ESCAPE:
        selected_ = -1;
        statsDirty_ = true;
        spectrumDirty_ = true;
        break;
    case '=':
    case '+':
    case SDLK_KP_PLUS: {
        const Rect plot = hasLayout_ ? lastLayout_.plot : computeLayout().plot;
        zoomX(0.88, plot.centerX());
        break;
    }
    case '-':
    case SDLK_KP_MINUS: {
        const Rect plot = hasLayout_ ? lastLayout_.plot : computeLayout().plot;
        zoomX(1.0 / 0.88, plot.centerX());
        break;
    }
    case '1':
    case '2':
    case '3':
    case '4': {
        const int index = key - '1';
        if (capture_ && index < static_cast<int>(capture_->channels.size())) {
            selected_ = index;
            statsDirty_ = true;
            spectrumDirty_ = true;
            if (plotMode_ == PlotMode::Fft) {
                fftAutoView_ = true;
            }
        }
        break;
    }
    case SDLK_KP_1:
    case SDLK_KP_2:
    case SDLK_KP_3:
    case SDLK_KP_4: {
        const int index = static_cast<int>(key - SDLK_KP_1);
        if (capture_ && index < static_cast<int>(capture_->channels.size())) {
            selected_ = index;
            statsDirty_ = true;
            spectrumDirty_ = true;
            if (plotMode_ == PlotMode::Fft) {
                fftAutoView_ = true;
            }
        }
        break;
    }
    default:
        break;
    }
    updateCursor();
}

} // namespace sv
