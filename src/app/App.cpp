#include "app/App.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <utility>

#include "app/Theme.hpp"
#include "waveform/DemoSource.hpp"

namespace sv {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 2.0f * kPi;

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

} // namespace

App::App(RenderBackend& backend, SDL_Window* window, AppOptions options)
    : backend_(backend), window_(window), options_(std::move(options)) {
    captureSource_ = options_.captureSource;
    if (captureSource_) {
        if (options_.initialCapture) {
            capture_ = options_.initialCapture;
        }
        if (!capture_) {
            std::string error;
            capture_ = captureSource_->acquire(&error);
            if (!capture_) {
                sourceError_ = error.empty() ? "capture source failed" : error;
                captureSource_.reset();
                SDL_Log("SmoothView: %s", sourceError_.c_str());
            }
        }
    }
    if (!capture_) {
        frames_ = demo::makeDemoFrames();
        if (!frames_.empty()) {
            capture_ = frames_[0];
        }
    }
    if (captureSource_) {
        startCaptureWorker();
    }
    running_ = !options_.startPaused;
    selected_ = capture_ && !capture_->channels.empty() ? 0 : -1;
    view_ = defaultView();
    statsDirty_ = true;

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
    if (capture_) {
        state.channelOffsets.reserve(capture_->channels.size());
        state.channelEnabled.reserve(capture_->channels.size());
        for (const Channel& channel : capture_->channels) {
            state.channelOffsets.push_back(channel.offset);
            state.channelEnabled.push_back(channel.enabled);
        }
    }
    state.plot = hasLayout_ ? lastLayout_.plot : computeLayout().plot;
    state.shiftDown = shiftDown_;
    state.ctrlDown = ctrlDown_;
    return state;
}

int App::run() {
    const uint64_t started = SDL_GetTicksNS();
    startNs_ = started;
    previousFrameNs_ = started;
    nextAcquireNs_ = started + (captureSource_ ? 700'000'000ULL : 900'000'000ULL);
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
    const float rightAxisW = 74.0f;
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

    const float channelCount = static_cast<float>(capture_ ? capture_->channels.size() : 4);
    const float afterChannels = layout.sidebar.y + 42.0f + channelCount * layout.channelCardH;
    const float metricsTop = afterChannels + 38.0f;
    layout.metricsCard = {layout.sidebar.x + 16.0f, metricsTop, layout.sidebar.w - 32.0f,
                          layout.metricsCardH};

    const float controlsTop = layout.metricsCard.bottom() + 18.0f;
    const float remaining = layout.sidebar.bottom() - controlsTop;
    layout.showControls = remaining >= 200.0f;
    layout.controlsCard = {layout.sidebar.x + 20.0f, controlsTop, layout.sidebar.w - 40.0f,
                           std::max(0.0f, remaining)};
    return layout;
}

// ---------------------------------------------------------------------------
// Frame loop
// ---------------------------------------------------------------------------

void App::update(uint64_t nowNs) {
    if (captureSource_) {
        pollCaptureResult(nowNs);
        if (running_ && capture_) {
            if (dragMode_ == DragMode::None && !mouseDown_) {
                if (nowNs >= nextAcquireNs_ && !isCaptureBusy()) {
                    requestHardwareCapture();
                    nextAcquireNs_ = nowNs + 700'000'000ULL;
                }
            } else {
                nextAcquireNs_ = nowNs + 220'000'000ULL;
            }
        } else if (singleShotPending_ && dragMode_ == DragMode::None && !mouseDown_) {
            if (!isCaptureBusy()) {
                requestHardwareCapture();
            }
        }
    } else if (running_ && capture_) {
        if (dragMode_ == DragMode::None && !mouseDown_) {
            if (nowNs >= nextAcquireNs_) {
                advanceDemoFrame();
                nextAcquireNs_ = nowNs + 850'000'000ULL;
            }
        } else {
            nextAcquireNs_ = nowNs + 220'000'000ULL;
        }
    }
    if (statsDirty_) {
        recomputeMeasurements();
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
    hitTargets_.clear();

    if (dragMode_ == DragMode::None && !mouseDown_ && layout.plot.contains(mouse_)) {
        hoveredChannel_ = hitTestChannel(mouse_);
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
    style.size = size;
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
    style.size = size;
    style.color = color;
    style.hAlign = hAlign;
    style.vAlign = vAlign;
    return style;
}

float App::capsWidth(std::string_view text, float size, FontWeight weight, float spacing) const {
    const TextStyle style = sans(size, theme::text, weight, HAlign::Left, VAlign::Top);
    float width = 0.0f;
    for (char c : text) {
        if (c == ' ') {
            width += size * 0.34f;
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
    const float total = capsWidth(text, size, weight, spacing);
    float cursor = x;
    if (hAlign == HAlign::Center) {
        cursor -= total * 0.5f;
    } else if (hAlign == HAlign::Right) {
        cursor -= total;
    }
    const TextStyle style = sans(size, color, weight, HAlign::Left, vAlign);
    for (char c : text) {
        if (c == ' ') {
            cursor += size * 0.34f + spacing;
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
    const bool running = running_ && !hasSourceError;
    const bool hardwareBusy =
        captureSource_ && !hasSourceError && (isCaptureBusy() || singleShotPending_);
    const bool activeStatus = running || hardwareBusy;
    const Color statusColor = hasSourceError ? theme::danger
                                             : (activeStatus ? theme::positive : theme::warning);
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
                       : (hardwareBusy && !running ? "ACQUIRING" : (running ? "RUNNING" : "STOPPED"));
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
        drawText(detail, sourceX, cy + 8.5f, mono(9.6f, theme::textMuted, FontWeight::Medium,
                                                  HAlign::Left, VAlign::Middle));
    }

    const Rect runRect{w - 20.0f - 88.0f, cy - 15.0f, 88.0f, 30.0f};
    const Rect singleRect{runRect.x - 8.0f - 82.0f, cy - 15.0f, 82.0f, 30.0f};

    {
        const ButtonVisual visual = buttonVisual(singleRect, Action::SingleShot);
        const Color fill = visual.pressed ? theme::buttonPressed
                                          : (visual.hovered ? theme::buttonHover : Color(0, 0, 0, 0));
        if (fill.a > 0) {
            backend_.fillRoundedRect(singleRect, 3.5f, fill);
        }
        backend_.strokeRoundedRect(singleRect, 3.5f,
                                   visual.hovered ? theme::borderStrong : theme::buttonBorder, 1.0f);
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
        Color borderColor;
        Color contentColor;
        if (primary) {
            fill = visual.pressed ? theme::accentStrong
                                  : (visual.hovered
                                         ? mix(theme::accent, Color(255, 255, 255), 0.15f)
                                         : theme::accent);
            borderColor = fill;
            contentColor = theme::accentInk;
        } else {
            fill = visual.pressed ? theme::buttonPressed
                                  : (visual.hovered ? theme::buttonHover : Color(0, 0, 0, 0));
            borderColor = visual.hovered ? theme::borderStrong : theme::buttonBorder;
            contentColor = visual.hovered ? theme::text : theme::textSecondary;
        }
        if (fill.a > 0) {
            backend_.fillRoundedRect(runRect, 3.5f, fill);
        }
        backend_.strokeRoundedRect(runRect, 3.5f, borderColor, 1.0f);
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
    const std::string countText = std::to_string(enabledCount) + " / " +
                                  std::to_string(capture_->channels.size()) + " VISIBLE";
    drawCaps(countText, right, layout.sidebar.y + 21.0f, 8.6f, theme::textFaint,
             FontWeight::SemiBold, HAlign::Right, VAlign::Middle, 1.0f);
    backend_.fillRect({layout.sidebar.x, layout.sidebar.y + 41.0f, layout.sidebar.w, 1.0f},
                      theme::borderSoft);

    float y = layout.sidebar.y + 42.0f;
    for (size_t i = 0; i < capture_->channels.size(); ++i) {
        const Rect row{layout.sidebar.x, y, layout.sidebar.w, layout.channelCardH};
        drawChannelCard(layout, static_cast<int>(i), row, SDL_GetTicksNS());
        y += layout.channelCardH;
    }

    // Measurements header
    const float headerY = layout.metricsCard.y - 17.0f;
    drawCaps("MEASUREMENTS", x, headerY, 9.4f, theme::textMuted, FontWeight::SemiBold,
             HAlign::Left, VAlign::Middle, 1.35f);
    if (selected_ >= 0 && static_cast<size_t>(selected_) < capture_->channels.size()) {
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

    // Name and descriptor
    const float titleX = row.x + 60.0f;
    const TextStyle titleStyle = sans(14.6f, enabled ? theme::text : theme::textMuted,
                                      FontWeight::SemiBold, HAlign::Left, VAlign::Middle);
    const std::string& name = channel.name;
    drawText(name, titleX, titleCy, titleStyle);
    const float nameW = backend_.measureText(name, titleStyle).x;
    drawText(channel.subtitle, titleX + nameW + 8.0f, titleCy + 0.5f,
             sans(10.1f, enabled ? theme::textMuted : alpha(theme::textFaint, 0.8f),
                  FontWeight::Regular, HAlign::Left, VAlign::Middle));

    // Offset line
    drawCaps("OFFSET", titleX, bottomCy, 8.2f, theme::textFaint, FontWeight::SemiBold,
             HAlign::Left, VAlign::Middle, 1.2f);
    const float offsetLabelW = capsWidth("OFFSET", 8.2f, FontWeight::SemiBold, 1.2f);
    const std::string offsetText = formatFixedVoltage(channel.offset, 3, true);
    drawText(offsetText, titleX + offsetLabelW + 9.0f, bottomCy,
             mono(10.6f, enabled ? theme::textSecondary : theme::textFaint, FontWeight::Medium,
                  HAlign::Left, VAlign::Middle));

    if (!compact) {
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

void App::drawMeasurements(const Layout& layout) {
    const Rect area = layout.metricsCard;
    backend_.fillRect({area.x, area.y, area.w, 1.0f}, theme::border);
    backend_.fillRect({area.x, area.bottom() - 1.0f, area.w, 1.0f}, theme::border);

    if (selected_ < 0 || !capture_ || static_cast<size_t>(selected_) >= capture_->channels.size() ||
        !selectedMeasurements_.valid) {
        drawText("No channel selected", area.x + 2.0f, area.centerY() - 9.0f,
                 sans(11.5f, theme::textSecondary, FontWeight::Medium, HAlign::Left,
                      VAlign::Middle));
        drawText("Click a trace or channel row to inspect it", area.x + 2.0f,
                 area.centerY() + 10.0f,
                 sans(10.0f, theme::textFaint, FontWeight::Regular, HAlign::Left,
                      VAlign::Middle));
        return;
    }

    const Channel& channel = capture_->channels[static_cast<size_t>(selected_)];
    const float halfW = area.w * 0.5f;
    const float halfH = area.h * 0.5f;

    backend_.fillRect({area.centerX() - 0.5f, area.y + 12.0f, 1.0f, area.h - 24.0f},
                      theme::borderSoft);
    backend_.fillRect({area.x, area.centerY() - 0.5f, area.w, 1.0f}, theme::borderSoft);

    const std::string values[4] = {
        formatSi(selectedMeasurements_.vpp, "V", 2),
        formatSi(selectedMeasurements_.rms, "V", 2),
        selectedMeasurements_.frequency > 0.0
            ? formatSi(selectedMeasurements_.frequency, "Hz", 2)
            : std::string("\xE2\x80\x94"),
        formatSi(selectedMeasurements_.mean, "V", 3, true),
    };
    const char* labels[4] = {"VPP", "RMS", "FREQUENCY", "MEAN"};

    for (int cell = 0; cell < 4; ++cell) {
        const int column = cell % 2;
        const int rowIndex = cell / 2;
        const float cellX = area.x + static_cast<float>(column) * halfW + (column == 0 ? 2.0f : 14.0f);
        const float cellY = area.y + static_cast<float>(rowIndex) * halfH;
        const float labelY = cellY + halfH * 0.28f;
        const float valueY = cellY + halfH * 0.66f;

        backend_.fillRect({cellX, labelY - 1.0f, 8.0f, 2.0f},
                          channel.enabled ? channel.color : theme::textFaint);
        drawCaps(labels[cell], cellX + 14.0f, labelY, 8.4f, theme::textMuted, FontWeight::SemiBold,
                 HAlign::Left, VAlign::Middle, 1.15f);

        const TextStyle valueStyle = mono(18.0f, theme::text, FontWeight::SemiBold, HAlign::Left,
                                          VAlign::Middle);
        const float valueW = backend_.measureText(values[cell], valueStyle).x;
        const float maxValueW = halfW - 22.0f;
        float fontSize = 18.0f;
        if (valueW > maxValueW && valueW > 0.0f) {
            fontSize = std::max(11.0f, fontSize * maxValueW / valueW);
        }
        drawText(values[cell], cellX, valueY,
                 mono(fontSize, theme::text, FontWeight::SemiBold, HAlign::Left, VAlign::Middle));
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
        {"WHEEL", "Zoom time axis"},
        {"SHIFT + WHEEL", "Zoom voltage axis"},
        {"DRAG CANVAS", "Pan time & voltage"},
        {"DRAG TRACE", "Move selected channel"},
        {"DOUBLE-CLICK", "Reset view"},
        {"SPACE / S", "Run/pause / single shot"},
        {"X / Y / R", "Fit X / fit Y / reset"},
        {"1-4 / ESC", "Select / deselect channel"},
    };
    const int rowCount = static_cast<int>(sizeof(rows) / sizeof(rows[0]));
    const float top = area.y + 24.0f;
    const float rowH = std::clamp((area.h - 26.0f) / static_cast<float>(rowCount), 19.0f, 30.0f);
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
    const Rect area = layout.canvasCard;
    const float cy = area.y + 20.0f;
    const float titleX = area.x;
    const TextStyle titleStyle = sans(15.5f, theme::text, FontWeight::SemiBold, HAlign::Left,
                                      VAlign::Middle);
    drawText("Waveform", titleX, cy, titleStyle);
    float cursorX = titleX + backend_.measureText("Waveform", titleStyle).x + 16.0f;
    backend_.drawLine({cursorX - 8.0f, cy - 8.0f}, {cursorX - 8.0f, cy + 8.0f}, theme::border, 1.0f);

    if (capture_) {
        const std::string xReadout = "X  " + formatSi(view_.spanX() / 10.0, "s", 3) + " / div";
        const std::string yReadout = "Y  " + formatSi(view_.spanY() / 8.0, "V", 3) + " / div";
        const TextStyle readoutStyle = mono(10.0f, theme::textSecondary, FontWeight::Medium,
                                            HAlign::Left, VAlign::Middle);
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
        const bool isZero = std::fabs(v) < yt.majorStep * 1e-6;
        backend_.drawLine({plot.x + 1.5f, y}, {plot.right() - 1.5f, y},
                          isZero ? theme::gridZero : theme::gridMajor, 1.0f);
    }

    // Tick marks and labels
    const float timeMaxAbs = std::max(std::fabs(view_.xMin), std::fabs(view_.xMax));
    const float voltageMaxAbs = std::max(std::fabs(view_.yMin), std::fabs(view_.yMax));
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
    for (double v : yt.major) {
        const float y = static_cast<float>(view_.yForVoltage(v, plot));
        if (y < plot.y - 1.0f || y > plot.bottom() + 1.0f) {
            continue;
        }
        backend_.drawLine({plot.right(), y}, {plot.right() + 4.0f, y}, theme::borderStrong, 1.0f);
        const bool isZero = std::fabs(v) < yt.majorStep * 1e-6;
        const std::string label = formatTickValue(v, yt.majorStep, voltageMaxAbs, false);
        drawText(label, plot.right() + 11.0f, y,
                 mono(10.0f, isZero ? theme::textSecondary : theme::textMuted, FontWeight::Medium,
                      HAlign::Left, VAlign::Middle));
    }
}

void App::drawPlot(const Layout& layout) {
    const Rect& plot = layout.plot;
    backend_.fillVerticalGradient(plot, 3.0f, theme::plotTop, theme::plotBottom);
    drawAxesAndGrid(layout);

    backend_.pushClip(plot.inset(1.0f));
    drawWaveforms(layout);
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
        const std::vector<Vec2> points = buildTrace(channel, view_, plot, sampleRate);
        if (points.size() < 2) {
            return;
        }
        const Color color = channel.color;
        if (selected) {
            backend_.drawPolyline(points, color.withAlpha(0.09f), 8.0f);
            backend_.drawPolyline(points, color.withAlpha(0.19f), 4.2f);
            backend_.drawPolyline(points, color, 2.2f);
        } else {
            const float coreAlpha = hovered ? 1.0f : (hasSelection ? 0.84f : 0.96f);
            if (hovered) {
                backend_.drawPolyline(points, color.withAlpha(0.11f), 6.2f);
            }
            backend_.drawPolyline(points, color.withAlpha(coreAlpha), hovered ? 2.0f : 1.65f);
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
        const double voltage = static_cast<double>(channel.samples[static_cast<size_t>(sampleIndex)]) +
                               channel.offset;
        const float sy = static_cast<float>(view_.yForVoltage(voltage, plot));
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

// ---------------------------------------------------------------------------
// Overview minimap
// ---------------------------------------------------------------------------

void App::drawOverview(const Layout& layout) {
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
        const std::vector<Vec2> points =
            buildTrace(channel, overviewView, inner, capture_->sampleRate, 20.0f);
        if (points.size() < 2) {
            return;
        }
        backend_.drawPolyline(points, channel.color.withAlpha(selected ? 0.86f : 0.54f),
                              selected ? 1.35f : 1.05f);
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

    bool hasPointer = hasLayout_ && capture_ &&
                      (layout.plot.contains(mouse_) ||
                       (layout.overview.contains(mouse_) &&
                        dragMode_ == DragMode::None));
    if (hasPointer && layout.plot.contains(mouse_)) {
        const double t = std::clamp(view_.timeAtX(mouse_.x, layout.plot), view_.xMin, view_.xMax);
        const double v = std::clamp(view_.voltageAtY(mouse_.y, layout.plot), view_.yMin,
                                    view_.yMax);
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
                     "\xC2\xB7  Double-click to reset",
                     280.0f, cy, sans(10.4f, theme::textMuted, FontWeight::Regular, HAlign::Left,
                                      VAlign::Middle));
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
    } else if (running_ || (captureSource_ && (isCaptureBusy() || singleShotPending_))) {
        drawText(captureSource_ ? "DSCope acquiring" : "Acquiring", 18.0f, cy,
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
    Color fill;
    Color borderColor;
    Color textColor;
    if (primary) {
        fill = visual.pressed ? theme::accentStrong : theme::accent;
        borderColor = fill;
        textColor = theme::accentInk;
        backend_.fillRoundedRect(rect, 3.5f, fill);
    } else {
        fill = visual.pressed ? theme::buttonPressed
                              : (visual.hovered ? theme::buttonHover : Color(0, 0, 0, 0));
        borderColor = visual.hovered ? theme::borderStrong : theme::border;
        textColor = visual.pressed ? theme::accent
                                   : (visual.hovered ? theme::text : theme::textSecondary);
        if (fill.a > 0) {
            backend_.fillRoundedRect(rect, 3.5f, fill);
        }
        if (visual.hovered || visual.pressed) {
            backend_.strokeRoundedRect(rect, 3.5f, borderColor, 1.0f);
        }
    }
    drawCaps(label, rect.centerX(), rect.centerY() + 0.5f, 8.3f, textColor, FontWeight::SemiBold,
             HAlign::Center, VAlign::Middle, 0.95f);
    addTarget(action, rect, channel);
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

void App::copyDisplayState(const Capture& from, Capture& to) const {
    const size_t count = std::min(from.channels.size(), to.channels.size());
    for (size_t i = 0; i < count; ++i) {
        if (from.channels[i].name == to.channels[i].name) {
            to.channels[i].enabled = from.channels[i].enabled;
            to.channels[i].offset = from.channels[i].offset;
        }
    }
}

void App::swapCapture(const std::shared_ptr<Capture>& next, bool preserveDisplayState) {
    if (!next) {
        return;
    }
    const bool sourceChanged = capture_ && next->sourceName != capture_->sourceName;
    if (capture_ && preserveDisplayState) {
        copyDisplayState(*capture_, *next);
    }
    capture_ = next;
    if (sourceChanged) {
        selected_ = capture_->channels.empty() ? -1 : 0;
        view_ = defaultView();
        hoveredChannel_ = -1;
    }
    statsDirty_ = true;
}

void App::advanceDemoFrame() {
    if (frames_.size() <= 1) {
        lastAcquireNs_ = SDL_GetTicksNS();
        return;
    }
    frameIndex_ = (frameIndex_ + 1) % frames_.size();
    swapCapture(frames_[frameIndex_], true);
    lastAcquireNs_ = SDL_GetTicksNS();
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
        {
            std::unique_lock<std::mutex> lock(captureMutex_);
            captureCv_.wait(lock, [this] { return captureWorkerStop_ || captureRequested_; });
            if (captureWorkerStop_) {
                return;
            }
            captureRequested_ = false;
            captureInFlight_ = true;
        }

        std::string error;
        std::shared_ptr<Capture> result;
        if (captureSource_) {
            result = captureSource_->acquire(&error);
        } else {
            error = "capture source is not available";
        }

        {
            std::lock_guard<std::mutex> lock(captureMutex_);
            captureInFlight_ = false;
            captureResult_ = std::move(result);
            captureResultError_ = std::move(error);
            captureResultReady_ = true;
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
    bool ready = false;
    {
        std::lock_guard<std::mutex> lock(captureMutex_);
        if (captureResultReady_) {
            ready = true;
            result = std::move(captureResult_);
            captureResult_.reset();
            error = std::move(captureResultError_);
            captureResultError_.clear();
            captureResultReady_ = false;
        }
    }
    if (!ready) {
        return false;
    }
    singleShotPending_ = false;
    if (result) {
        if (capture_) {
            copyDisplayState(*capture_, *result);
        }
        capture_ = std::move(result);
        sourceError_.clear();
        lastAcquireNs_ = nowNs;
        statsDirty_ = true;
        nextAcquireNs_ = nowNs + 120'000'000ULL;
        return true;
    }
    sourceError_ = error.empty() ? "capture failed" : error;
    running_ = false;
    SDL_Log("SmoothView: capture source error: %s", sourceError_.c_str());
    nextAcquireNs_ = nowNs + 500'000'000ULL;
    return false;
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
        // excessive slack (for the demo this yields exactly 1.000 V/div).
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

void App::fitX() {
    if (!capture_) {
        return;
    }
    const double duration = std::max(capture_->duration(), 1e-9);
    view_.xMin = 0.0;
    view_.xMax = duration;
    clampView();
    statsDirty_ = true;
}

void App::fitY(bool visibleOnly) {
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
    view_ = defaultView();
    statsDirty_ = true;
}

void App::zoomX(double factor, float anchorX) {
    if (!capture_ || !(factor > 0.0)) {
        return;
    }
    const double duration = std::max(capture_->duration(), 1e-9);
    const Rect plot = hasLayout_ ? lastLayout_.plot : computeLayout().plot;
    const float ax = std::clamp(anchorX, plot.x, plot.right());
    const double anchorTime = view_.timeAtX(ax, plot);
    const double oldSpan = view_.spanX();
    const double minSpan = std::max(duration / 250'000.0, 8.0 / std::max(capture_->sampleRate, 1.0));
    const double maxSpan = duration * 3.0;
    const double newSpan = std::clamp(oldSpan * factor, minSpan, maxSpan);
    const double ratio = newSpan / oldSpan;
    view_.xMin = anchorTime - (anchorTime - view_.xMin) * ratio;
    view_.xMax = view_.xMin + newSpan;
    clampView();
    statsDirty_ = true;
}

void App::zoomY(double factor, float anchorY) {
    if (!(factor > 0.0)) {
        return;
    }
    const Rect plot = hasLayout_ ? lastLayout_.plot : computeLayout().plot;
    const float ay = std::clamp(anchorY, plot.y, plot.bottom());
    const double anchorVoltage = view_.voltageAtY(ay, plot);
    const double oldSpan = view_.spanY();
    const double minSpan = 0.02;
    const double maxSpan = 80.0;
    const double newSpan = std::clamp(oldSpan * factor, minSpan, maxSpan);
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
    const double units = view_.spanX() / std::max(1.0f, lastLayout_.plot.w);
    view_.xMin -= static_cast<double>(dx) * units;
    view_.xMax -= static_cast<double>(dx) * units;
    clampView();
    statsDirty_ = true;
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
    const double maxSpanX = duration * 3.0;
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
    if (!capture_ || selected_ < 0 ||
        static_cast<size_t>(selected_) >= capture_->channels.size()) {
        selectedMeasurements_ = Measurements{};
        return;
    }
    const Channel& channel = capture_->channels[static_cast<size_t>(selected_)];
    selectedMeasurements_ =
        measureVisible(channel, capture_->sampleRate, view_.xMin, view_.xMax);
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
    } else if (dragMode_ == DragMode::MoveChannel) {
        kind = CursorKind::NSResize;
    } else if (dragMode_ == DragMode::OverviewLeft || dragMode_ == DragMode::OverviewRight) {
        kind = CursorKind::EWResize;
    } else if (dragMode_ == DragMode::OverviewMove) {
        kind = CursorKind::Grab;
    } else if (!mouseDown_) {
        if (targetAt(mouse_) != nullptr) {
            kind = CursorKind::Pointer;
        } else if (hasLayout_) {
            const Layout& layout = lastLayout_;
            if (layout.overview.contains(mouse_)) {
                const Rect visible = overviewViewportRect(layout);
                if (std::abs(mouse_.x - visible.x) <= 7.0f ||
                    std::abs(mouse_.x - visible.right()) <= 7.0f) {
                    kind = CursorKind::EWResize;
                } else {
                    kind = CursorKind::Grab;
                }
            } else if (layout.plot.contains(mouse_)) {
                kind = hoveredChannel_ >= 0 ? CursorKind::NSResize : CursorKind::Grab;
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
    if (!capture_ || !hasLayout_ || !lastLayout_.plot.contains(point)) {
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
        running_ = !running_;
        const uint64_t now = SDL_GetTicksNS();
        if (running_) {
            singleShotPending_ = false;
            nextAcquireNs_ = now + (captureSource_ ? 30'000'000ULL : 700'000'000ULL);
            lastAcquireNs_ = now;
        } else {
            singleShotPending_ = false;
        }
        break;
    }
    case Action::SingleShot:
        if (captureSource_) {
            running_ = false;
            singleShotPending_ = true;
            if (!isCaptureBusy()) {
                requestHardwareCapture();
            }
        } else {
            advanceDemoFrame();
            running_ = false;
        }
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
    case Action::SelectChannel:
        if (capture_ && target.channel >= 0 &&
            static_cast<size_t>(target.channel) < capture_->channels.size()) {
            selected_ = target.channel;
            statsDirty_ = true;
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

    // Double click on the plot resets the view, even if a trace is under the cursor.
    if (event.clicks >= 2 && lastLayout_.plot.contains(mouse_) && targetAt(mouse_) == nullptr) {
        resetView();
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
        const int hit = hitTestChannel(mouse_);
        if (hit >= 0) {
            selected_ = hit;
            statsDirty_ = true;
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
    } else if (layout.overview.contains(mouse_)) {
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
    if (dragMode_ == DragMode::Pan && !dragMoved_ && hasLayout_ &&
        lastLayout_.plot.contains(mouse_)) {
        selected_ = -1;
        statsDirty_ = true;
    }
    activeAction_ = Action::None;
    activeChannel_ = -1;
    dragMode_ = DragMode::None;
    dragChannel_ = -1;
    mouseDown_ = false;
    dragMoved_ = false;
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
        const double unitsX = dragStartView_.spanX() / std::max(1.0f, layout.plot.w);
        const double unitsY = dragStartView_.spanY() / std::max(1.0f, layout.plot.h);
        view_ = dragStartView_;
        view_.xMin -= static_cast<double>(dx) * unitsX;
        view_.xMax -= static_cast<double>(dx) * unitsX;
        view_.yMin -= static_cast<double>(dy) * unitsY;
        view_.yMax -= static_cast<double>(dy) * unitsY;
        clampView();
        statsDirty_ = true;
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
        }
        break;
    }
    case DragMode::OverviewMove: {
        const double dt = static_cast<double>(dx) / std::max(1.0f, layout.overview.w) * duration;
        view_.xMin = dragStartView_.xMin - dt;
        view_.xMax = dragStartView_.xMax - dt;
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
    } else if (layout.overview.contains(mouse_)) {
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
    case SDLK_ESCAPE:
        selected_ = -1;
        statsDirty_ = true;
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
        }
        break;
    }
    default:
        break;
    }
    updateCursor();
}

} // namespace sv
