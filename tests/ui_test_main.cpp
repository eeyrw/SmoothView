// Automated interaction tests for SmoothView.
//
// SDL's official test suites run headless with the dummy video driver and
// inject synthetic input through SDL_PushEvent(). We follow the same approach:
// no real window is ever shown, input is consumed from the event queue, and
// modifier state is derived from key events (not SDL_GetModState()).

#include <SDL3/SDL.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "DemoTestSource.hpp"
#include "app/App.hpp"
#include "render/sdl/SdlRenderBackend.hpp"

#include <mutex>

namespace {

constexpr int kWidth = 1500;
constexpr int kHeight = 940;
constexpr const char* kArtifactDir = "ui_test_artifacts";

int g_failures = 0;

void check(bool condition, const char* expression, const char* file, int line) {
    if (!condition) {
        std::fprintf(stderr, "FAIL %s:%d: %s\n", file, line, expression);
        ++g_failures;
    }
}

void checkNear(double actual, double expected, double tolerance, const char* expression,
               const char* file, int line) {
    if (!(std::abs(actual - expected) <= tolerance)) {
        std::fprintf(stderr, "FAIL %s:%d: %s (actual %.12g, expected %.12g, tol %.3g)\n", file,
                     line, expression, actual, expected, tolerance);
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __FILE__, __LINE__)
#define CHECK_NEAR(actual, expected, tolerance) \
    checkNear((actual), (expected), (tolerance), #actual, __FILE__, __LINE__)

SDL_Event mouseMotion(float x, float y) {
    SDL_Event event{};
    event.type = SDL_EVENT_MOUSE_MOTION;
    event.motion.x = x;
    event.motion.y = y;
    return event;
}

SDL_Event mouseButton(bool down, float x, float y, Uint8 clicks = 1) {
    SDL_Event event{};
    event.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
    event.button.button = SDL_BUTTON_LEFT;
    event.button.down = down;
    event.button.clicks = clicks;
    event.button.x = x;
    event.button.y = y;
    return event;
}

SDL_Event mouseWheel(float x, float y, float wheelY) {
    SDL_Event event{};
    event.type = SDL_EVENT_MOUSE_WHEEL;
    event.wheel.x = 0.0f;
    event.wheel.y = wheelY;
    event.wheel.integer_x = 0;
    event.wheel.integer_y = static_cast<Sint32>(wheelY);
    event.wheel.direction = SDL_MOUSEWHEEL_NORMAL;
    event.wheel.mouse_x = x;
    event.wheel.mouse_y = y;
    return event;
}

SDL_Event keyEvent(SDL_Keycode key, bool down) {
    SDL_Event event{};
    event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    event.key.key = key;
    event.key.down = down;
    event.key.repeat = false;
    return event;
}

void click(std::vector<sv::ScheduledInput>& inputs, int frame, float x, float y) {
    inputs.push_back({frame, mouseMotion(x, y)});
    inputs.push_back({frame, mouseButton(true, x, y)});
    inputs.push_back({frame, mouseButton(false, x, y)});
}

struct ScenarioResult {
    sv::AppDebugState state;
    std::string backendName;
};

class FakeExternalSource final : public sv::CaptureSource {
public:
    std::string name() const override { return "Fake hardware"; }

    std::shared_ptr<sv::Capture> makeCapture() {
        return makeCaptureWith(1'000'000, 8192, 0x03);
    }

    std::shared_ptr<sv::Capture> makeCaptureWith(uint64_t rate, uint64_t count,
                                                 uint8_t mask = 0x03) {
        auto capture = std::make_shared<sv::Capture>();
        capture->id = nextId++;
        capture->sourceName = "Fake hardware";
        capture->sampleRate = static_cast<double>(rate);
        for (int ch = 0; ch < 2; ++ch) {
            if (!(mask & (1u << ch))) {
                continue;
            }
            sv::Channel channel;
            channel.name = "CH" + std::to_string(ch);
            channel.subtitle = "Fake input " + std::to_string(ch);
            channel.color = ch == 0 ? sv::Color::fromHex(0x4DD9FF) : sv::Color::fromHex(0xFFB454);
            channel.samples.resize(static_cast<size_t>(count));
            const auto scaleFor = [&](int channel) {
                if (channel == 0) {
                    return acquireCount.load() > 0 && ch0ScaleAfterFirstAcquire > 0.0f
                               ? ch0ScaleAfterFirstAcquire
                               : ch0Scale;
                }
                return acquireCount.load() > 0 && ch1ScaleAfterFirstAcquire > 0.0f
                           ? ch1ScaleAfterFirstAcquire
                           : ch1Scale;
            };
            const float scale = scaleFor(ch);
            for (size_t i = 0; i < channel.samples.size(); ++i) {
                const double phase = std::fmod(
                    static_cast<double>(i) / static_cast<double>(rate) * 2000.0, 1.0);
                channel.samples[i] =
                    (ch == 0 ? static_cast<float>(phase < 0.5 ? 2.0 : 0.0) : 0.1f) * scale;
            }
            capture->channels.push_back(std::move(channel));
        }
        return capture;
    }

    std::shared_ptr<sv::Capture> makeCaptureForRequest(const sv::CaptureRequest& request) {
        auto capture = makeCaptureWith(
            request.sampleRateHz ? request.sampleRateHz : 1'000'000ULL,
            request.samplesPerChannel ? request.samplesPerChannel : 8192ULL,
            request.channelMask ? request.channelMask : 0x03);
        // Simulate the DC removal of hardware AC coupling so the UI's vertical
        // refit/zero-line behaviour can be tested deterministically.
        for (sv::Channel& channel : capture->channels) {
            const int hw = channel.name == "CH0" ? 0 : (channel.name == "CH1" ? 1 : -1);
            if (hw < 0 || !request.channels[hw].acCoupling) {
                continue;
            }
            const float dc = hw == 0 ? 1.0f : 0.1f;
            for (float& sample : channel.samples) {
                sample -= dc;
            }
        }
        return capture;
    }

    std::shared_ptr<sv::Capture> acquire(const sv::CaptureRequest& request,
                                         std::string* error) override {
        (void)error;
        {
            std::lock_guard<std::mutex> lock(requestMutex);
            lastRequest = request;
            requestHistory.push_back(request);
            ++requestCount;
        }
        if (acquireDelayMs > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(acquireDelayMs));
        }
        ++acquireCount;
        if ((triggerTimeout || triggerTimeoutsRemaining > 0) &&
            request.trigger.source != sv::TriggerSource::Auto) {
            if (triggerTimeoutsRemaining > 0) {
                --triggerTimeoutsRemaining;
            }
            lastFailureValue = sv::CaptureFailure::TriggerTimeout;
            if (error) {
                *error = "no trigger event (test)";
            }
            return nullptr;
        }
        lastFailureValue = sv::CaptureFailure::None;
        if (makeCaptureForRequestOverride) {
            return makeCaptureForRequestOverride(request);
        }
        return makeCaptureForRequest(request);
    }

    sv::CaptureRequest lastRequestSnapshot() {
        std::lock_guard<std::mutex> lock(requestMutex);
        return lastRequest;
    }

    std::vector<sv::CaptureRequest> requestHistorySnapshot() {
        std::lock_guard<std::mutex> lock(requestMutex);
        return requestHistory;
    }

    sv::CaptureFailure lastFailure() const override { return lastFailureValue; }

    std::atomic<int> acquireCount{0};
    float ch0Scale = 1.0f;
    float ch1Scale = 1.0f;
    float ch0ScaleAfterFirstAcquire = 0.0f;
    float ch1ScaleAfterFirstAcquire = 0.0f;
    bool triggerTimeout = false;
    int triggerTimeoutsRemaining = 0;
    sv::CaptureFailure lastFailureValue = sv::CaptureFailure::None;
    int acquireDelayMs = 0;
    std::function<std::shared_ptr<sv::Capture>(const sv::CaptureRequest&)>
        makeCaptureForRequestOverride;
    uint64_t nextId = 3000;
    std::mutex requestMutex;
    sv::CaptureRequest lastRequest;
    std::vector<sv::CaptureRequest> requestHistory;
    int requestCount = 0;
};

ScenarioResult runScenario(const std::string& name, sv::AppOptions options) {
    options.startPaused = true;
    // Only paced scenarios exercise the wall-clock debounced auto timebase.
    // This keeps view-only scenarios deterministic on slow debug/sanitizer runs.
    options.autoTimebase = options.screenshotDelayMs > 0;
    if (options.screenshotPath.empty()) {
        options.screenshotPath = std::string(kArtifactDir) + "/" + name + ".bmp";
    }
    if (!options.captureSource) {
        // Test-only synthetic captures. The product application has no demo source.
        auto testSource = std::make_shared<sv::test::DemoTestSource>();
        options.initialCapture = testSource->initialCapture();
        options.captureSource = testSource;
    }
    int lastInputFrame = 0;
    for (const sv::ScheduledInput& input : options.scheduledInputs) {
        lastInputFrame = std::max(lastInputFrame, input.frame);
    }
    // Always draw at least one frame after the last scheduled input.
    options.screenshotFrames = std::max(options.screenshotFrames, lastInputFrame + 1);

    SDL_Window* window = SDL_CreateWindow("SmoothView UI Test", kWidth, kHeight,
                                          SDL_WINDOW_HIDDEN | SDL_WINDOW_RESIZABLE);
    if (!window) {
        std::fprintf(stderr, "FAIL: SDL_CreateWindow failed: %s\n", SDL_GetError());
        ++g_failures;
        return {};
    }

    std::string error;
    auto backend = sv::SdlRenderBackend::create(window, true, &error);
    if (!backend) {
        std::fprintf(stderr, "FAIL: renderer creation failed: %s\n", error.c_str());
        SDL_DestroyWindow(window);
        ++g_failures;
        return {};
    }

    ScenarioResult result;
    result.backendName = backend->name();
    try {
        sv::App app(*backend, window, std::move(options));
        const int rc = app.run();
        CHECK(rc == 0);
        result.state = app.debugState();
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "FAIL: scenario %s threw: %s\n", name.c_str(), ex.what());
        ++g_failures;
    }

    backend.reset();
    SDL_DestroyWindow(window);
    return result;
}

void testBaseline() {
    const ScenarioResult r = runScenario("00_baseline", {});
    const sv::AppDebugState& s = r.state;
    CHECK(!s.running);
    CHECK(s.selected == 0);
    CHECK(s.channelOffsets.size() == 4);
    CHECK(s.plot.x == 328.0f);
    CHECK(s.plot.y == 118.0f);
    CHECK(s.plot.w == 914.0f);
    CHECK(s.plot.h == 668.0f);
    CHECK_NEAR(s.view.xMin, 0.0, 1e-12);
    CHECK_NEAR(s.view.xMax, 0.01, 1e-9);
    CHECK_NEAR(s.view.spanY(), 8.0, 1e-9);
    CHECK_NEAR(s.view.yMin, -3.9782, 0.02);
    CHECK_NEAR(s.view.yMax, 4.0218, 0.02);
    CHECK(s.captureId == 1000);
    CHECK(s.channelMeasurements.size() == 4);
    for (const sv::Measurements& m : s.channelMeasurements) {
        CHECK(m.valid);
    }
    std::printf("UI test renderer: %s\n", r.backendName.c_str());
}

void testDragChannel() {
    // Layout/state used to choose a point on CH4's flat baseline in a burst gap.
    const ScenarioResult baseline = runScenario("tmp_baseline", {});
    const sv::Rect plot = baseline.state.plot;
    const sv::Viewport view = baseline.state.view;
    const float startX = plot.x + 220.0f; // t ~= 2.04 ms, inside a CH4 burst gap
    const float startY = static_cast<float>(view.yForVoltage(-2.82, plot));
    const float dragPixels = 80.0f;
    const float endY = startY - dragPixels;
    const double expectedOffset = -2.82 + static_cast<double>(dragPixels) * view.spanY() / plot.h;

    // Mid-drag: mouse is still held, capture overlay and active drag state.
    {
        sv::AppOptions options;
        options.screenshotFrames = 1;
        options.scheduledInputs = {
            {1, mouseMotion(startX, startY)},
            {1, mouseButton(true, startX, startY)},
            {1, mouseMotion(startX, startY - 35.0f)},
            {1, mouseMotion(startX, endY)},
        };
        const ScenarioResult r = runScenario("01_drag_channel_mid", std::move(options));
        CHECK(r.state.dragging);
        CHECK(r.state.selected == 3);
        CHECK(r.state.channelOffsets.size() == 4);
        CHECK_NEAR(r.state.channelOffsets[3], expectedOffset, 0.01);
        CHECK_NEAR(r.state.channelOffsets[0], 2.82, 1e-9);
    }

    // Complete drag: release on the next frame, offset must stay put.
    {
        sv::AppOptions options;
        options.screenshotFrames = 2;
        options.scheduledInputs = {
            {1, mouseMotion(startX, startY)},
            {1, mouseButton(true, startX, startY)},
            {1, mouseMotion(startX, startY - 35.0f)},
            {1, mouseMotion(startX, endY)},
            {2, mouseButton(false, startX, endY)},
        };
        const ScenarioResult r = runScenario("02_drag_channel_released", std::move(options));
        CHECK(!r.state.dragging);
        CHECK(r.state.selected == 3);
        CHECK_NEAR(r.state.channelOffsets[3], expectedOffset, 0.01);
        CHECK_NEAR(r.state.view.xMin, 0.0, 1e-12);
    }
}

void testWheelZoomX() {
    const ScenarioResult baseline = runScenario("tmp_baseline", {});
    const sv::Rect plot = baseline.state.plot;
    const sv::Viewport baseView = baseline.state.view;
    const float ax = plot.x + plot.w * 0.55f;
    const float ay = plot.y + plot.h * 0.40f;
    const double anchorTime = baseView.timeAtX(ax, plot);
    const double expectedSpan = baseView.spanX() * std::pow(0.86, 4.0);
    const double expectedXMin = anchorTime - (anchorTime - baseView.xMin) * (expectedSpan / baseView.spanX());

    sv::AppOptions options;
    options.scheduledInputs = {{1, mouseMotion(ax, ay)}};
    for (int i = 0; i < 4; ++i) {
        options.scheduledInputs.push_back({1, mouseWheel(ax, ay, 1.0f)});
    }
    const ScenarioResult r = runScenario("03_zoom_x", std::move(options));
    CHECK_NEAR(r.state.view.spanX(), expectedSpan, 1e-9);
    CHECK_NEAR(r.state.view.xMin, expectedXMin, 1e-9);
    CHECK_NEAR(r.state.view.timeAtX(ax, plot), anchorTime, 1e-9);
    CHECK_NEAR(r.state.view.spanY(), baseView.spanY(), 1e-9);
    CHECK(!r.state.shiftDown);
    CHECK(!r.state.ctrlDown);
}

void testWheelZoomYWithShift() {
    const ScenarioResult baseline = runScenario("tmp_baseline", {});
    const sv::Rect plot = baseline.state.plot;
    const sv::Viewport baseView = baseline.state.view;
    const float ax = plot.x + plot.w * 0.50f;
    const float ay = plot.y + plot.h * 0.40f;
    const double anchorVoltage = baseView.voltageAtY(ay, plot);
    const double expectedSpanY = baseView.spanY() * std::pow(0.86, 2.0);

    sv::AppOptions options;
    options.scheduledInputs = {
        {1, mouseMotion(ax, ay)},
        {1, keyEvent(SDLK_LSHIFT, true)},
        {1, mouseWheel(ax, ay, 1.0f)},
        {1, mouseWheel(ax, ay, 1.0f)},
        {1, keyEvent(SDLK_LSHIFT, false)},
    };
    const ScenarioResult r = runScenario("04_zoom_y_shift", std::move(options));
    CHECK_NEAR(r.state.view.spanX(), baseView.spanX(), 1e-9);
    CHECK_NEAR(r.state.view.spanY(), expectedSpanY, 1e-9);
    CHECK_NEAR(r.state.view.voltageAtY(ay, plot), anchorVoltage, 1e-9);
    CHECK(!r.state.shiftDown);
}

void testWheelZoomBothWithCtrl() {
    const ScenarioResult baseline = runScenario("tmp_baseline", {});
    const sv::Rect plot = baseline.state.plot;
    const sv::Viewport baseView = baseline.state.view;
    const float ax = plot.x + plot.w * 0.45f;
    const float ay = plot.y + plot.h * 0.60f;

    sv::AppOptions options;
    options.scheduledInputs = {
        {1, mouseMotion(ax, ay)},
        {1, keyEvent(SDLK_LCTRL, true)},
        {1, mouseWheel(ax, ay, -1.0f)},
        {1, keyEvent(SDLK_LCTRL, false)},
    };
    const ScenarioResult r = runScenario("05_zoom_both_ctrl", std::move(options));
    CHECK_NEAR(r.state.view.spanX(), baseView.spanX() / 0.86, 1e-9);
    CHECK_NEAR(r.state.view.spanY(), baseView.spanY() / 0.86, 1e-9);
    CHECK(!r.state.ctrlDown);
}

void testPanAndReset() {
    const ScenarioResult baseline = runScenario("tmp_baseline", {});
    const sv::Rect plot = baseline.state.plot;
    const sv::Viewport baseView = baseline.state.view;
    const float startX = plot.x + 650.0f;
    const float startY = plot.y + 8.0f; // empty space above all traces
    const float dx = -90.0f;
    const float dy = 25.0f;

    const double expectedShiftX = -static_cast<double>(dx) * baseView.spanX() / plot.w;
    const double expectedShiftY = static_cast<double>(dy) * baseView.spanY() / plot.h;

    {
        sv::AppOptions options;
        options.screenshotFrames = 2;
        options.scheduledInputs = {
            {1, mouseMotion(startX, startY)},
            {1, mouseButton(true, startX, startY)},
            {1, mouseMotion(startX + dx * 0.5f, startY + dy * 0.5f)},
            {1, mouseMotion(startX + dx, startY + dy)},
            {2, mouseButton(false, startX + dx, startY + dy)},
        };
        const ScenarioResult r = runScenario("06_pan_canvas", std::move(options));
        CHECK_NEAR(r.state.view.xMin, baseView.xMin + expectedShiftX, 1e-9);
        CHECK_NEAR(r.state.view.spanX(), baseView.spanX(), 1e-9);
        CHECK_NEAR(r.state.view.yMin, baseView.yMin + expectedShiftY, 1e-9);
        CHECK_NEAR(r.state.view.spanY(), baseView.spanY(), 1e-9);
        CHECK(r.state.selected == 0);
    }

    // Zoom, then press R: every view parameter returns to the baseline.
    {
        sv::AppOptions options;
        options.screenshotFrames = 2;
        const float ax = plot.x + plot.w * 0.6f;
        const float ay = plot.y + plot.h * 0.45f;
        options.scheduledInputs = {
            {1, mouseMotion(ax, ay)},
            {1, mouseWheel(ax, ay, 1.0f)},
            {1, mouseWheel(ax, ay, 1.0f)},
            {1, keyEvent(SDLK_LSHIFT, true)},
            {1, mouseWheel(ax, ay, 1.0f)},
            {1, keyEvent(SDLK_LSHIFT, false)},
            {2, keyEvent('r', true)},
            {2, keyEvent('r', false)},
        };
        const ScenarioResult r = runScenario("07_reset_key", std::move(options));
        CHECK_NEAR(r.state.view.xMin, baseView.xMin, 1e-9);
        CHECK_NEAR(r.state.view.xMax, baseView.xMax, 1e-9);
        CHECK_NEAR(r.state.view.yMin, baseView.yMin, 1e-9);
        CHECK_NEAR(r.state.view.yMax, baseView.yMax, 1e-9);
    }
}

void testVoltageRulersAndAcCoupling() {
    const sv::Rect plot{328.0f, 118.0f, 1030.0f, 668.0f}; // two visible channels

    // Each visible channel owns a ruler. Dragging CH1's ruler updates only
    // CH1's offset/ruler reading; CH0 stays untouched.
    {
        auto fake = std::make_shared<FakeExternalSource>();
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = fake->makeCapture();
        options.screenshotFrames = 2;
        const float rulerX = plot.right() + 91.5f; // CH1 column center (second of two)
        const float startY = plot.y + 300.0f;
        const float dy = 60.0f;
        options.scheduledInputs = {
            {1, mouseMotion(rulerX, startY)},
            {1, mouseButton(true, rulerX, startY)},
            {1, mouseMotion(rulerX, startY + dy * 0.5f)},
            {1, mouseMotion(rulerX, startY + dy)},
            {2, mouseButton(false, rulerX, startY + dy)},
        };
        const ScenarioResult r = runScenario("35_ruler_drag_channel", std::move(options));
        const double unitsY = 2.4 / static_cast<double>(plot.h);
        const double expectedOffset = -static_cast<double>(dy) * unitsY;
        CHECK(r.state.rulerRects.size() == 2);
        CHECK(r.state.rulerCenterVoltages.size() == 2);
        CHECK(r.state.rulerRects[1].x >= r.state.rulerRects[0].right() - 0.01f);
        CHECK(r.state.selected == 1);
        CHECK_NEAR(r.state.channelOffsets[0], 0.0, 1e-9);
        CHECK_NEAR(r.state.channelOffsets[1], expectedOffset, 0.02);
        CHECK_NEAR(r.state.rulerCenterVoltages[0], 1.0, 0.02);
        CHECK_NEAR(r.state.rulerCenterVoltages[1], 1.0 - expectedOffset, 0.03);
    }

    // Dragging empty canvas pans the shared view: both channel rulers shift
    // together while channel offsets stay fixed.
    {
        auto fake = std::make_shared<FakeExternalSource>();
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = fake->makeCapture();
        options.screenshotFrames = 2;
        const float startX = plot.x + 120.0f;
        const float startY = plot.y + 30.0f;
        const float dx = -80.0f;
        const float dy = 35.0f;
        options.scheduledInputs = {
            {1, mouseMotion(startX, startY)},
            {1, mouseButton(true, startX, startY)},
            {1, mouseMotion(startX + dx * 0.5f, startY + dy * 0.5f)},
            {1, mouseMotion(startX + dx, startY + dy)},
            {2, mouseButton(false, startX + dx, startY + dy)},
        };
        const ScenarioResult r = runScenario("36_ruler_canvas_pan", std::move(options));
        CHECK(r.state.rulerRects.size() == 2);
        CHECK(r.state.rulerCenterVoltages.size() == 2);
        CHECK_NEAR(r.state.channelOffsets[0], 0.0, 1e-9);
        CHECK_NEAR(r.state.channelOffsets[1], 0.0, 1e-9);
        const double expectedCenter = 1.0 + static_cast<double>(dy) * 2.4 /
                                                static_cast<double>(plot.h);
        CHECK_NEAR(r.state.rulerCenterVoltages[0], expectedCenter, 0.03);
        CHECK_NEAR(r.state.rulerCenterVoltages[1], expectedCenter, 0.03);
    }

    // Switching CH0 to AC removes the DC part; the view refits vertically so
    // the AC waveform/its ruler zero are centred around 0 V.
    {
        auto fake = std::make_shared<FakeExternalSource>();
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = fake->makeCapture();
        options.screenshotFrames = 6;
        click(options.scheduledInputs, 1, 276.0f, 159.0f); // CH0 coupling chip -> AC
        const ScenarioResult r = runScenario("37_ac_coupling_zero", std::move(options));
        CHECK(r.state.request.channels[0].acCoupling);
        CHECK(r.state.captureId > 3000);
        CHECK(r.state.view.yMin < -0.5);
        CHECK(r.state.view.yMax > 0.5);
        CHECK(r.state.rulerCenterVoltages.size() == 2);
        CHECK_NEAR(r.state.rulerCenterVoltages[0], 0.0, 0.2);
    }
}

void testVdivControlsAndTimebaseLimit() {
    // Per-channel V/div stepper on the CH0 card: 1 V/div -> '+' selects 2 V/div.
    {
        auto fake = std::make_shared<FakeExternalSource>();
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = fake->makeCapture();
        options.screenshotFrames = 4;
        click(options.scheduledInputs, 1, 280.0f, 125.0f); // CH0 card V/div +
        const ScenarioResult r = runScenario("39_manual_vdiv", std::move(options));
        CHECK(r.state.request.channels[0].vdivMv == 2000);
        CHECK(r.state.request.channels[1].vdivMv == 1000);
        CHECK(r.state.request.vdivMv == 2000);
        const sv::CaptureRequest applied = fake->lastRequestSnapshot();
        CHECK(applied.channels[0].vdivMv == 2000);
        CHECK(fake->acquireCount.load() >= 1);
    }

    // Each channel owns its V/div stepper; changing CH1 leaves CH0 untouched.
    {
        auto fake = std::make_shared<FakeExternalSource>();
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = fake->makeCapture();
        options.screenshotFrames = 4;
        click(options.scheduledInputs, 1, 148.0f, 207.0f); // CH1 INPUT RANGE -
        const ScenarioResult r = runScenario("40_ch1_manual_vdiv", std::move(options));
        CHECK(r.state.request.channels[1].vdivMv == 500);
        CHECK(r.state.request.channels[0].vdivMv != 500);
        const sv::CaptureRequest applied = fake->lastRequestSnapshot();
        CHECK(applied.channels[1].vdivMv == 500);
    }

    // Sidebar AUTO RANGE updates both channel acquisition gears through the
    // closed-loop state machine (one gear step per applied capture).
    {
        auto fake = std::make_shared<FakeExternalSource>();
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = fake->makeCapture();
        options.screenshotFrames = 8;
        options.screenshotDelayMs = 350;
        click(options.scheduledInputs, 1, 248.0f, 79.0f); // sidebar AUTO RANGE
        const ScenarioResult r = runScenario("41_vdiv_auto", std::move(options));
        CHECK(r.state.request.channels[0].vdivMv == 500);
        CHECK(r.state.request.channels[1].vdivMv == 50);
        CHECK(!r.state.autoActive);
        CHECK(r.state.autoSteps >= 3);
        const sv::CaptureRequest applied = fake->lastRequestSnapshot();
        CHECK(applied.channels[0].vdivMv == 500);
        CHECK(applied.channels[1].vdivMv == 50);
    }

    // Closed-loop Auto: proves intermediate frames are stepped one gear /
    // one timebase step at a time, trigger returns to AUTO, and hardware
    // raw over-range metadata forces a coarser gear.
    {
        auto fake = std::make_shared<FakeExternalSource>();
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = fake->makeCapture();
        options.captureRequest.trigger.source = sv::TriggerSource::Ch0;
        options.screenshotFrames = 12;
        options.screenshotDelayMs = 450;
        click(options.scheduledInputs, 1, 1211.0f, 94.0f); // AUTO header button
        const ScenarioResult r = runScenario("51_auto_closed_loop", std::move(options));
        CHECK(!r.state.autoActive);
        CHECK(r.state.request.trigger.source == sv::TriggerSource::Auto);
        CHECK(r.state.request.sampleRateHz == 100'000'000ULL);
        CHECK(r.state.request.samplesPerChannel == 204'800ULL);
        CHECK(r.state.request.channels[0].vdivMv == 500);
        CHECK(r.state.request.channels[1].vdivMv == 50);
        CHECK(r.state.autoSteps >= 4);
        const auto history = fake->requestHistorySnapshot();
        CHECK(history.size() >= 4);
        if (history.size() >= 4) {
            // H: 409600 -> 204800 points; CH1 vertical: 500 -> 200 -> ... -> 50.
            CHECK(history[0].sampleRateHz == 100'000'000ULL);
            CHECK(history[0].samplesPerChannel == 409'600ULL);
            CHECK(history[0].channels[1].vdivMv == 500);
            CHECK(history[1].samplesPerChannel == 204'800ULL);
            CHECK(history[1].channels[1].vdivMv == 200);
            CHECK(history.back().samplesPerChannel == 204'800ULL);
            CHECK(history.back().channels[1].vdivMv == 50);
        }
    }

    // Hardware status-block raw over-range forces Auto to pick a coarser
    // gear even when the software sample span would fit a finer one.
    {
        auto fake = std::make_shared<FakeExternalSource>();
        auto clipped = fake->makeCapture();
        clipped->channels[0].hardwareValid = true;
        clipped->channels[0].hardwareMinRaw = 2;
        clipped->channels[0].hardwareMaxRaw = 250;
        auto counter = std::make_shared<std::atomic<uint64_t>>(6000);
        fake->makeCaptureForRequestOverride =
            [clipped, counter](const sv::CaptureRequest& request) {
                auto capture = std::make_shared<sv::Capture>(*clipped);
                capture->id = counter->fetch_add(1);
                capture->sampleRate = static_cast<double>(request.sampleRateHz);
                return capture;
            };
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = clipped;
        options.captureRequest.channels[0].vdivMv = 100;
        options.captureRequest.channels[1].vdivMv = 100;
        options.screenshotFrames = 8;
        options.screenshotDelayMs = 350;
        click(options.scheduledInputs, 1, 248.0f, 79.0f); // sidebar AUTO RANGE
        const ScenarioResult r = runScenario("52_auto_hardware_range", std::move(options));
        CHECK(!r.state.autoActive);
        CHECK(r.state.request.channels[0].vdivMv >= 200);
    }

    // Manual control cancels an in-flight closed-loop Auto pass and the user's
    // chosen gear wins (already queued Auto frames do not fight back).
    {
        auto fake = std::make_shared<FakeExternalSource>();
        fake->acquireDelayMs = 80;
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = fake->makeCapture();
        options.screenshotFrames = 3;
        options.screenshotDelayMs = 400;
        click(options.scheduledInputs, 1, 1211.0f, 94.0f); // AUTO header button
        click(options.scheduledInputs, 2, 280.0f, 125.0f); // CH0 V/div + during Auto
        const ScenarioResult r = runScenario("53_auto_cancel_manual", std::move(options));
        CHECK(!r.state.autoActive);
        CHECK(r.state.request.channels[0].vdivMv == 1000);
        CHECK(fake->lastRequestSnapshot().channels[0].vdivMv == 1000);
    }

    // Repeated zoom-out must stay inside the hardware's complete-snapshot
    // window (<=120 ms) instead of requesting slow, ultra-long records that
    // return empty vlen=0 packets.
    {
        auto fake = std::make_shared<FakeExternalSource>();
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = fake->makeCapture();
        options.captureRequest.sampleRateHz = 25'000'000ULL;
        options.captureRequest.samplesPerChannel = 262'144ULL;
        options.screenshotFrames = 60;
        options.screenshotDelayMs = 950;
        options.scheduledInputs.push_back({1, mouseMotion(843.0f, 385.0f)});
        for (int i = 0; i < 8; ++i) {
            options.scheduledInputs.push_back({1, mouseWheel(843.0f, 385.0f, -1.0f)});
        }
        options.scheduledInputs.push_back({25, mouseMotion(843.0f, 385.0f)});
        for (int i = 0; i < 25; ++i) {
            options.scheduledInputs.push_back({25, mouseWheel(843.0f, 385.0f, -1.0f)});
        }
        const ScenarioResult r =
            runScenario("42_zoom_out_snapshot_limit", std::move(options));
        CHECK(r.state.sourceError.empty());
        CHECK(!r.state.triggerWaiting);
        CHECK(r.state.captureDuration <= 0.1201);
        CHECK(r.state.view.spanX() <= 0.1201);
        // Zooming out captures only the visible span (no 2x context) and
        // lowers the sample rate monotonic instead of keeping a long record at
        // the old high rate.
        CHECK(r.state.request.sampleRateHz <= 10'000'000ULL);
        CHECK(r.state.request.samplesPerChannel <= 1'000'000ULL);
        CHECK(r.state.captureDuration <= r.state.view.spanX() * 1.05);
        CHECK(fake->lastRequestSnapshot().samplesPerChannel <= 1'000'000ULL);
    }

    // Repeated AUTO RANGE must be stable: a signal that fills the current
    // gear reasonably well stays at 20 mV/div instead of stepping down to
    // 10 mV/div on the next press.
    {
        auto fake = std::make_shared<FakeExternalSource>();
        fake->ch0Scale = 0.0375f; // 0 .. 75 mV; fits 10 mV/div but is close
        auto small = fake->makeCapture();
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = small;
        options.captureRequest.channels[0].vdivMv = 20;
        options.captureRequest.channels[1].vdivMv = 20;
        options.screenshotFrames = 10;
        options.screenshotDelayMs = 450;
        click(options.scheduledInputs, 1, 248.0f, 79.0f);  // AUTO RANGE
        click(options.scheduledInputs, 20, 248.0f, 79.0f); // press again
        const ScenarioResult r = runScenario("47_auto_range_stable", std::move(options));
        CHECK(r.state.request.channels[0].vdivMv == 20);
        CHECK(fake->lastRequestSnapshot().channels[0].vdivMv == 20);
        CHECK(fake->acquireCount.load() >= 2);
    }

    // User scenario: natural noise measured as ~85 mV on a coarse 1 V/div
    // frame selects 20 mV/div; after recapture it measures only ~20 mV. A
    // second AUTO RANGE press must keep the AUTO-selected 20 mV/div instead of
    // shrinking to 10 mV/div.
    {
        auto fake = std::make_shared<FakeExternalSource>();
        fake->ch0Scale = 0.0425f; // 0 .. 85 mV on the initial coarse capture
        fake->ch0ScaleAfterFirstAcquire = 0.01f; // 0 .. 20 mV after recapture
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = fake->makeCapture();
        options.captureRequest.channels[0].vdivMv = 1000;
        options.captureRequest.channels[1].vdivMv = 1000;
        options.screenshotFrames = 10;
        options.screenshotDelayMs = 450;
        click(options.scheduledInputs, 1, 248.0f, 79.0f);  // AUTO RANGE
        click(options.scheduledInputs, 20, 248.0f, 79.0f); // press again
        const ScenarioResult r = runScenario("48_auto_range_noise_stable", std::move(options));
        CHECK(r.state.request.channels[0].vdivMv == 20);
        CHECK(fake->lastRequestSnapshot().channels[0].vdivMv == 20);
        CHECK(fake->acquireCount.load() >= 2);
    }

    // Adjusting CH1's right-hand ruler (display offset) and zooming Y, then
    // zooming time to trigger smart-timebase recapture, must keep the offset,
    // ruler position and Y zoom instead of resetting them.
    {
        auto fake = std::make_shared<FakeExternalSource>();
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = fake->makeCapture();
        options.screenshotFrames = 10;
        options.screenshotDelayMs = 700;
        const float rulerX = 1358.0f + 91.5f; // CH1 ruler column (two channels)
        const float zoomAx = 328.0f + 500.0f;
        const float zoomAy = 118.0f + 300.0f;
        const float dragDy = 60.0f;
        options.scheduledInputs = {
            {1, mouseMotion(rulerX, 400.0f)},
            {1, mouseButton(true, rulerX, 400.0f)},
            {1, mouseMotion(rulerX, 400.0f + dragDy * 0.5f)},
            {1, mouseMotion(rulerX, 400.0f + dragDy)},
            {2, mouseButton(false, rulerX, 400.0f + dragDy)},
            {2, keyEvent(SDLK_LSHIFT, true)},
            {2, mouseMotion(zoomAx, zoomAy)},
            {2, mouseWheel(zoomAx, zoomAy, 1.0f)},
            {2, mouseWheel(zoomAx, zoomAy, 1.0f)},
            {2, keyEvent(SDLK_LSHIFT, false)},
            {2, mouseWheel(zoomAx, zoomAy, 1.0f)},
            {2, mouseWheel(zoomAx, zoomAy, 1.0f)},
            {2, mouseWheel(zoomAx, zoomAy, 1.0f)},
            {2, mouseWheel(zoomAx, zoomAy, 1.0f)},
        };
        const ScenarioResult r =
            runScenario("43_smart_timebase_preserves_y_ruler", std::move(options));
        const double baseSpanY = 2.4;
        const double baseYMin = -0.2;
        const double baseYMax = 2.2;
        const double expectedOffset = -static_cast<double>(dragDy) * baseSpanY / 668.0;
        const double anchorVoltage =
            baseYMax - static_cast<double>(zoomAy - 118.0f) / 668.0 * baseSpanY;
        const double ratioY = std::pow(0.86, 2.0);
        const double expectedSpanY = baseSpanY * ratioY;
        const double expectedYMin =
            anchorVoltage - (anchorVoltage - baseYMin) * ratioY;
        const double expectedYMax = expectedYMin + expectedSpanY;
        CHECK(r.state.captureId == 3001);
        CHECK_NEAR(r.state.channelOffsets[1], expectedOffset, 0.02);
        CHECK_NEAR(r.state.view.spanY(), expectedSpanY, 1e-6);
        CHECK_NEAR(r.state.view.yMin, expectedYMin, 1e-6);
        CHECK_NEAR(r.state.view.yMax, expectedYMax, 1e-6);
        CHECK_NEAR(r.state.view.spanX(), 0.008192 * std::pow(0.86, 4.0), 1e-6);
        CHECK_NEAR(r.state.rulerCenterVoltages[1],
                   (expectedYMin + expectedYMax) * 0.5 - expectedOffset, 0.03);
    }

    // Trigger line far outside the view: the edge pill is clickable and moves
    // the level onto the visible signal midpoint (hundreds of mV here).
    for (const bool usePanelButton : {false, true}) {
        auto fake = std::make_shared<FakeExternalSource>();
        auto small = fake->makeCapture();
        for (sv::Channel& channel : small->channels) {
            if (channel.name == "CH0") {
                for (float& v : channel.samples) {
                    v *= 0.1f; // 0 .. 0.2 V signal, midpoint 0.1 V
                }
            }
        }
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = small;
        options.captureRequest.trigger.source = sv::TriggerSource::Ch0;
        options.captureRequest.trigger.levelVolts = 1.5;
        options.screenshotFrames = 4;
        if (usePanelButton) {
            click(options.scheduledInputs, 1, 257.0f, 318.0f); // TRIGGER AUTO LVL
        } else {
            click(options.scheduledInputs, 1, 378.0f, 133.0f); // out-of-view pill
        }
        const ScenarioResult r =
            runScenario(usePanelButton ? "45_trigger_auto_lvl_panel"
                                       : "44_trigger_out_of_view_fit",
                        std::move(options));
        CHECK_NEAR(r.state.request.trigger.levelVolts, 0.1, 0.02);
        const sv::CaptureRequest applied = fake->lastRequestSnapshot();
        CHECK_NEAR(applied.trigger.levelVolts, 0.1, 0.02);
        CHECK(fake->acquireCount.load() >= 1);
    }
}

void testMultiChannelMeasurements() {
    auto fake = std::make_shared<FakeExternalSource>();
    sv::AppOptions options;
    options.captureSource = fake;
    options.initialCapture = fake->makeCapture();
    options.screenshotFrames = 3;
    const ScenarioResult r =
        runScenario("46_multi_channel_measurements", std::move(options));
    CHECK(r.state.channelMeasurements.size() == 2);
    if (r.state.channelMeasurements.size() == 2) {
        const sv::Measurements& ch0 = r.state.channelMeasurements[0];
        const sv::Measurements& ch1 = r.state.channelMeasurements[1];
        CHECK(ch0.valid);
        CHECK(ch1.valid);
        CHECK_NEAR(ch0.vpp, 2.0, 0.02);
        CHECK_NEAR(ch0.mean, 1.0, 0.05);
        CHECK_NEAR(ch1.vpp, 0.0, 0.01);
        CHECK_NEAR(ch1.mean, 0.1, 0.01);
        CHECK_NEAR(ch1.rms, 0.1, 0.01);
    }
}

void testRangeWarnings() {
    // DSView-style raw over-range flags render top (high) / bottom (low)
    // translucent red bands, channel CLIP badges and debug state flags.
    {
        auto fake = std::make_shared<FakeExternalSource>();
        auto clipped = fake->makeCapture();
        clipped->channels[0].outOfRangeHigh = true;
        clipped->channels[1].outOfRangeLow = true;
        for (sv::Channel& channel : clipped->channels) {
            channel.inputRangeKnown = true;
            channel.inputLimitHighVolts = 2.05f;
            channel.inputLimitLowVolts = -0.05f;
        }
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = clipped;
        options.screenshotFrames = 3;
        const ScenarioResult r = runScenario("49_range_warning", std::move(options));
        CHECK(r.state.channelOutOfRangeHigh.size() == 2);
        CHECK(r.state.channelOutOfRangeLow.size() == 2);
        if (r.state.channelOutOfRangeHigh.size() == 2) {
            CHECK(r.state.channelOutOfRangeHigh[0]);
            CHECK(!r.state.channelOutOfRangeHigh[1]);
            CHECK(!r.state.channelOutOfRangeLow[0]);
            CHECK(r.state.channelOutOfRangeLow[1]);
        }
    }

    // Clicking the warning label raises the clipped channel's hardware input
    // range by one step and recaptures.
    {
        auto fake = std::make_shared<FakeExternalSource>();
        auto clipped = fake->makeCapture();
        clipped->channels[0].outOfRangeHigh = true;
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = clipped;
        options.captureRequest.channels[0].vdivMv = 1000;
        options.captureRequest.channels[1].vdivMv = 1000;
        options.screenshotFrames = 4;
        click(options.scheduledInputs, 1, 1300.0f, 132.0f); // top warning pill
        const ScenarioResult r = runScenario("50_range_warning_fix", std::move(options));
        CHECK(r.state.request.channels[0].vdivMv == 2000);
        CHECK(r.state.request.channels[1].vdivMv == 1000);
        const sv::CaptureRequest applied = fake->lastRequestSnapshot();
        CHECK(applied.channels[0].vdivMv == 2000);
        CHECK(fake->acquireCount.load() >= 1);
    }
}

void testOverviewDragAndResize() {
    const ScenarioResult baseline = runScenario("tmp_baseline", {});
    const sv::Rect plot = baseline.state.plot;
    const sv::Viewport baseView = baseline.state.view;
    const double duration = baseView.spanX();
    const float zoomAx = plot.x + plot.w * 0.55f;
    const float zoomAy = plot.y + plot.h * 0.40f;
    const float overviewY = plot.bottom() + 44.0f + 25.0f;
    const double factor = std::pow(0.86, 4.0);
    const double zoomSpan = duration * factor;
    const double anchorTime = baseView.timeAtX(zoomAx, plot);
    const double zoomXMin = anchorTime - (anchorTime - baseView.xMin) * factor;
    const double zoomXMax = zoomXMin + zoomSpan;
    const float viewportLeft =
        plot.x + static_cast<float>(zoomXMin / duration) * plot.w;
    const float viewportCenter =
        plot.x + static_cast<float>((zoomXMin + zoomXMax) * 0.5 / duration) * plot.w;

    // Drag the overview window 100 px to the right: the highlighted window
    // and visible time range follow the pointer (view moves later in time).
    {
        sv::AppOptions options;
        options.screenshotFrames = 3;
        options.scheduledInputs = {
            {1, mouseMotion(zoomAx, zoomAy)},
            {1, mouseWheel(zoomAx, zoomAy, 1.0f)},
            {1, mouseWheel(zoomAx, zoomAy, 1.0f)},
            {1, mouseWheel(zoomAx, zoomAy, 1.0f)},
            {1, mouseWheel(zoomAx, zoomAy, 1.0f)},
            {2, mouseMotion(viewportCenter, overviewY)},
            {2, mouseButton(true, viewportCenter, overviewY)},
            {2, mouseMotion(viewportCenter + 50.0f, overviewY)},
            {2, mouseMotion(viewportCenter + 100.0f, overviewY)},
            {3, mouseButton(false, viewportCenter + 100.0f, overviewY)},
        };
        const ScenarioResult r = runScenario("08_overview_drag", std::move(options));
        const double expectedShift = 100.0 / plot.w * duration;
        CHECK_NEAR(std::abs(r.state.view.spanX()), zoomSpan, 1e-9);
        CHECK_NEAR(r.state.view.xMin, zoomXMin + expectedShift, 1e-9);
        CHECK_NEAR(r.state.view.xMax, zoomXMax + expectedShift, 1e-9);
        CHECK_NEAR(r.state.view.spanY(), baseView.spanY(), 1e-9);
    }

    // Drag the left handle 60 px left: only xMin changes.
    {
        sv::AppOptions options;
        options.screenshotFrames = 3;
        options.scheduledInputs = {
            {1, mouseMotion(zoomAx, zoomAy)},
            {1, mouseWheel(zoomAx, zoomAy, 1.0f)},
            {1, mouseWheel(zoomAx, zoomAy, 1.0f)},
            {1, mouseWheel(zoomAx, zoomAy, 1.0f)},
            {1, mouseWheel(zoomAx, zoomAy, 1.0f)},
            {2, mouseMotion(viewportLeft, overviewY)},
            {2, mouseButton(true, viewportLeft, overviewY)},
            {2, mouseMotion(viewportLeft - 30.0f, overviewY)},
            {2, mouseMotion(viewportLeft - 60.0f, overviewY)},
            {3, mouseButton(false, viewportLeft - 60.0f, overviewY)},
        };
        const ScenarioResult r = runScenario("09_overview_resize", std::move(options));
        const double expectedShift = 60.0 / plot.w * duration;
        CHECK_NEAR(r.state.view.xMin, zoomXMin - expectedShift, 1e-9);
        CHECK_NEAR(r.state.view.xMax, zoomXMax, 1e-9);
    }
}

void testTransportAndChannelButtons() {
    // Run button
    {
        sv::AppOptions options;
        options.scheduledInputs = {{1, mouseMotion(1436.0f, 29.0f)}};
        click(options.scheduledInputs, 1, 1436.0f, 29.0f);
        const ScenarioResult r = runScenario("10_run_button", std::move(options));
        CHECK(r.state.running);
    }

    // Single button: perform one capture and stop.
    {
        sv::AppOptions options;
        options.screenshotFrames = 3;
        options.scheduledInputs = {{1, mouseMotion(1343.0f, 29.0f)}};
        click(options.scheduledInputs, 1, 1343.0f, 29.0f);
        const ScenarioResult r = runScenario("11_single_button", std::move(options));
        CHECK(!r.state.running);
        CHECK(r.state.captureId == 1001);
    }

    // Eye icon on CH2 disables it; clicking the row selects CH2.
    {
        sv::AppOptions options;
        options.scheduledInputs = {{1, mouseMotion(26.0f, 207.0f)}};
        click(options.scheduledInputs, 1, 26.0f, 207.0f);
        options.scheduledInputs.push_back({1, mouseMotion(150.0f, 207.0f)});
        options.scheduledInputs.push_back({1, mouseButton(true, 150.0f, 207.0f)});
        options.scheduledInputs.push_back({1, mouseButton(false, 150.0f, 207.0f)});
        const ScenarioResult r = runScenario("12_channel_toggle_select", std::move(options));
        CHECK(r.state.channelEnabled.size() == 4);
        CHECK(!r.state.channelEnabled[1]);
        CHECK(r.state.channelEnabled[0]);
        CHECK(r.state.selected == 1);
    }

    // Escape clears the selection.
    {
        sv::AppOptions options;
        options.scheduledInputs = {
            {1, keyEvent(SDLK_ESCAPE, true)},
            {1, keyEvent(SDLK_ESCAPE, false)},
        };
        const ScenarioResult r = runScenario("13_deselect", std::move(options));
        CHECK(r.state.selected == -1);
    }
}

void testFitAndHover() {
    // Zoom in time, then click FIT Y (1318, 94); Y range should tighten to the visible slice.
    {
        const ScenarioResult baseline = runScenario("tmp_baseline", {});
        const sv::Rect plot = baseline.state.plot;
        const float ax = plot.x + plot.w * 0.55f;
        const float ay = plot.y + plot.h * 0.40f;
        sv::AppOptions options;
        options.screenshotFrames = 2;
        options.scheduledInputs = {
            {1, mouseMotion(ax, ay)},
            {1, mouseWheel(ax, ay, 1.0f)},
            {1, mouseWheel(ax, ay, 1.0f)},
            {1, mouseWheel(ax, ay, 1.0f)},
            {1, mouseWheel(ax, ay, 1.0f)},
            {2, mouseMotion(1392.0f, 94.0f)},
            {2, mouseButton(true, 1392.0f, 94.0f)},
            {2, mouseButton(false, 1392.0f, 94.0f)},
        };
        const ScenarioResult r = runScenario("14_fit_y_button", std::move(options));
        // FIT Y always recomputes the voltage range for the visible time window.
        CHECK(std::abs(r.state.view.spanY() - baseline.state.view.spanY()) > 1e-4);
        CHECK(r.state.view.spanY() > 1.0);
        CHECK(r.state.view.spanY() < 12.0);
        CHECK_NEAR(r.state.view.spanX(), baseline.state.view.spanX() * std::pow(0.86, 4.0), 1e-9);
    }

    // Hovering a trace should be detected and show the inspection overlay.
    {
        const ScenarioResult baseline = runScenario("tmp_baseline", {});
        const sv::Rect plot = baseline.state.plot;
        const sv::Viewport view = baseline.state.view;
        const float x = plot.x + 220.0f; // CH4 burst gap
        const float y = static_cast<float>(view.yForVoltage(-2.82, plot));
        sv::AppOptions options;
        options.screenshotFrames = 2;
        options.scheduledInputs = {{1, mouseMotion(x, y)}};
        const ScenarioResult r = runScenario("15_hover_trace", std::move(options));
        CHECK(r.state.selected == 0); // hover must not change selection
        CHECK(r.state.hoveredChannel == 3);
        CHECK(!r.state.dragging);
    }
}

void testFeatureControlsAndFft() {
    const sv::Rect plot{328.0f, 118.0f, 1030.0f, 668.0f};

    // MATH: add CH0 + CH1 -> a third channel "MATH" appears.
    {
        auto fake = std::make_shared<FakeExternalSource>();
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = fake->makeCapture();
        options.screenshotFrames = 2;
        // 2 channel rows end at y=264; math row center y=284; A+B chip center x=106.
        click(options.scheduledInputs, 1, 106.0f, 284.0f);
        const ScenarioResult r = runScenario("18_math_add", std::move(options));
        CHECK(r.state.mathOp == "A+B");
        CHECK(r.state.channelNames.size() == 3);
        CHECK(r.state.channelNames.size() == 3 && r.state.channelNames[2] == "MATH");
        CHECK(r.state.selected == 0);
        CHECK_NEAR(r.state.channelOffsets[2], 0.0, 1e-9);
    }

    // Coupling + trigger source + slope changed in one frame: AC on CH0,
    // trigger source CH1, falling edge -> worker must recapture until the
    // applied version matches the latest config version.
    {
        auto fake = std::make_shared<FakeExternalSource>();
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = fake->makeCapture();
        options.screenshotFrames = 6;
        click(options.scheduledInputs, 1, 276.0f, 159.0f); // CH0 coupling chip -> AC
        click(options.scheduledInputs, 2, 130.0f, 348.0f); // trigger source CH1
        click(options.scheduledInputs, 3, 109.0f, 378.0f); // trigger slope FALL
        const ScenarioResult r = runScenario("19_coupling_trigger_controls", std::move(options));
        CHECK(r.state.channelEnabled.size() == 2); // no math enabled
        CHECK(r.state.request.channels[0].acCoupling);
        CHECK(!r.state.request.channels[1].acCoupling);
        CHECK(r.state.request.trigger.source == sv::TriggerSource::Ch1);
        CHECK(r.state.request.trigger.falling);
        const sv::CaptureRequest applied = fake->lastRequestSnapshot();
        CHECK(applied.channels[0].acCoupling);
        CHECK(applied.trigger.source == sv::TriggerSource::Ch1);
        CHECK(applied.trigger.falling);
        CHECK(fake->acquireCount.load() >= 3); // each setting changed while a capture was in flight
        CHECK(r.state.captureId == 3000u + static_cast<uint64_t>(fake->acquireCount.load()));
    }

    // Direct trigger-level drag: dragging the dashed line down by 67 px lowers
    // the level by 67 * 2.4 V / 668 px ~= 0.2407 V and recaptures on release.
    {
        auto fake = std::make_shared<FakeExternalSource>();
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = fake->makeCapture();
        options.screenshotFrames = 3;
        const float x = plot.x + 500.0f;
        const float y = static_cast<float>(
            plot.y + (2.2 - 1.5) / (2.2 - (-0.2)) * plot.h); // 312.83
        options.scheduledInputs = {
            {1, mouseMotion(x, y)},
            {1, mouseButton(true, x, y)},
            {1, mouseMotion(x, y + 33.0f)},
            {1, mouseMotion(x, y + 67.0f)},
            {2, mouseButton(false, x, y + 67.0f)},
        };
        const ScenarioResult r = runScenario("20_trigger_level_drag", std::move(options));
        const double expected = 1.5 - 67.0 * 2.4 / static_cast<double>(plot.h);
        CHECK_NEAR(r.state.request.trigger.levelVolts, expected, 0.01);
        const sv::CaptureRequest applied = fake->lastRequestSnapshot();
        CHECK_NEAR(applied.trigger.levelVolts, expected, 0.01);
        CHECK(fake->acquireCount.load() >= 1);
        CHECK(!r.state.triggerDragActive);
    }

    // Direct horizontal trigger-position drag: 108 px right = +10 %.
    {
        auto fake = std::make_shared<FakeExternalSource>();
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = fake->makeCapture();
        options.screenshotFrames = 3;
        const float x = plot.x + plot.w * 0.5f;
        const float y = plot.y + 8.0f;
        options.scheduledInputs = {
            {1, mouseMotion(x, y)},
            {1, mouseButton(true, x, y)},
            {1, mouseMotion(x + 54.0f, y)},
            {1, mouseMotion(x + 108.0f, y)},
            {2, mouseButton(false, x + 108.0f, y)},
        };
        const ScenarioResult r = runScenario("21_trigger_position_drag", std::move(options));
        CHECK(r.state.request.trigger.positionPercent == 60);
        const sv::CaptureRequest applied = fake->lastRequestSnapshot();
        CHECK(applied.trigger.positionPercent == 60);
        CHECK(!r.state.triggerDragActive);
    }

    // Hiding CH1 with the eye icon is display-only: hardware still samples it,
    // so trigger AUTO LVL for a CH1 trigger must still use CH1's midpoint
    // (0.1 V here), not the visible CH0 square midpoint (1.0 V).
    {
        auto fake = std::make_shared<FakeExternalSource>();
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = fake->makeCapture();
        options.captureRequest.trigger.source = sv::TriggerSource::Ch1;
        options.captureRequest.trigger.levelVolts = 1.5;
        options.screenshotFrames = 4;
        click(options.scheduledInputs, 1, 26.0f, 207.0f);  // hide CH1 (eye)
        click(options.scheduledInputs, 2, 257.0f, 318.0f); // TRIGGER AUTO LVL
        const ScenarioResult r = runScenario("54_trigger_hidden_channel_auto_lvl", std::move(options));
        CHECK(r.state.channelEnabled.size() == 2);
        CHECK(!r.state.channelEnabled[1]);
        CHECK(r.state.triggerChannel == 1);
        CHECK_NEAR(r.state.request.trigger.levelVolts, 0.1, 0.02);
    }

    // Switching dual -> single CH1 must preserve CH1's display offset by name
    // (the CH1 capture channel moves from index 1 to index 0).
    {
        auto fake = std::make_shared<FakeExternalSource>();
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = fake->makeCapture();
        options.screenshotFrames = 6;
        const float rulerX = 1358.0f + 91.5f;
        options.scheduledInputs = {
            {1, mouseMotion(rulerX, 400.0f)},
            {1, mouseButton(true, rulerX, 400.0f)},
            {1, mouseMotion(rulerX, 430.0f)},
            {1, mouseMotion(rulerX, 460.0f)},
            {2, mouseButton(false, rulerX, 460.0f)},
        };
        click(options.scheduledInputs, 3, 738.0f, 29.0f); // ACQ CH1
        const ScenarioResult r = runScenario("55_single_ch1_preserves_offset", std::move(options));
        CHECK(r.state.request.channelMask == 0x02u);
        CHECK(r.state.channelNames.size() == 1);
        CHECK(r.state.channelNames.size() == 1 && r.state.channelNames[0] == "CH1");
        CHECK(r.state.channelOffsets.size() == 1);
        if (!r.state.channelOffsets.empty()) {
            CHECK(r.state.channelOffsets[0] < -0.1);
        }
    }

    // Selecting CH1 before AUTO uses CH1 as the auto trigger channel and the
    // trigger overlay/colour/offset index follows autoChannel.
    {
        auto fake = std::make_shared<FakeExternalSource>();
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = fake->makeCapture();
        options.screenshotFrames = 12;
        options.screenshotDelayMs = 350;
        click(options.scheduledInputs, 1, 90.0f, 207.0f); // select CH1 row
        click(options.scheduledInputs, 2, 1211.0f, 94.0f); // AUTO header button
        const ScenarioResult r = runScenario("56_auto_ch1_trigger_channel", std::move(options));
        CHECK(r.state.request.trigger.source == sv::TriggerSource::Auto);
        CHECK(r.state.request.trigger.autoChannel == 1);
        CHECK(r.state.triggerChannel == 1);
    }

    // Manually selecting AUTO trigger source while CH1 is selected targets
    // CH1's auto-trigger channel instead of silently staying on CH0.
    {
        auto fake = std::make_shared<FakeExternalSource>();
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = fake->makeCapture();
        options.screenshotFrames = 4;
        click(options.scheduledInputs, 1, 90.0f, 207.0f); // select CH1
        click(options.scheduledInputs, 2, 40.0f, 348.0f);  // trigger source AUTO
        const ScenarioResult r = runScenario("57_manual_auto_trigger_channel", std::move(options));
        CHECK(r.state.request.trigger.source == sv::TriggerSource::Auto);
        CHECK(r.state.request.trigger.autoChannel == 1);
        CHECK(r.state.triggerChannel == 1);
    }

    // A pending debounced smart-timebase recapture must not fire after the
    // user explicitly resets the view (double-click / R / FIT X).
    {
        auto fake = std::make_shared<FakeExternalSource>();
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = fake->makeCapture();
        options.screenshotFrames = 4;
        options.screenshotDelayMs = 400;
        const float ax = plot.x + plot.w * 0.55f;
        const float ay = plot.y + plot.h * 0.40f;
        options.scheduledInputs = {
            {1, mouseMotion(ax, ay)},
            {1, mouseWheel(ax, ay, 1.0f)},
            {2, keyEvent('r', true)},
            {2, keyEvent('r', false)},
        };
        const ScenarioResult r = runScenario("58_reset_cancels_timebase", std::move(options));
        CHECK(fake->acquireCount.load() == 0);
        CHECK(r.state.captureId == 3000);
        CHECK_NEAR(r.state.view.spanX(), 0.008192, 1e-9);
    }

    // Trigger-position dragging must scale with the visible time span so the
    // marker follows the pointer when horizontally zoomed in.
    {
        auto fake = std::make_shared<FakeExternalSource>();
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = fake->makeCapture();
        options.screenshotFrames = 5;
        const float cx = plot.x + plot.w * 0.5f;
        const float cy = plot.y + plot.h * 0.4f;
        const float markerY = plot.y + 8.0f;
        options.scheduledInputs = {
            {1, mouseMotion(cx, cy)},
            {1, mouseWheel(cx, cy, 1.0f)},
            {1, mouseWheel(cx, cy, 1.0f)},
            {2, mouseMotion(cx, markerY)},
            {2, mouseButton(true, cx, markerY)},
            {2, mouseMotion(cx + 50.0f, markerY)},
            {2, mouseMotion(cx + 100.0f, markerY)},
            {3, mouseButton(false, cx + 100.0f, markerY)},
        };
        const ScenarioResult r = runScenario("59_trigger_position_zoom_drag", std::move(options));
        const double zoom = std::pow(0.86, 2.0);
        const int expected = 50 + static_cast<int>(
                                      std::lround(100.0 / static_cast<double>(plot.w) * zoom * 100.0));
        CHECK(r.state.request.trigger.positionPercent == expected);
    }

    // Single pressed while a continuous capture is already in flight must
    // still perform a fresh single capture (stale in-flight frame cannot clear
    // forceRecapture).
    {
        auto fake = std::make_shared<FakeExternalSource>();
        fake->acquireDelayMs = 80;
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = fake->makeCapture();
        options.screenshotFrames = 4;
        options.screenshotDelayMs = 450;
        click(options.scheduledInputs, 1, 1436.0f, 29.0f); // Run
        click(options.scheduledInputs, 4, 1343.0f, 29.0f); // Single while in flight
        const ScenarioResult r = runScenario("60_single_inflight_fresh", std::move(options));
        CHECK(!r.state.running);
        CHECK(fake->acquireCount.load() >= 2);
        CHECK(r.state.captureId == 3000u + static_cast<uint64_t>(fake->acquireCount.load()));
    }

    // FFT: click the FFT header button (1275, 94); spectrum of the 2 kHz test
    // square must peak near 2 kHz; wheel zoom changes fftView frequency span.
    {
        auto fake = std::make_shared<FakeExternalSource>();
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = fake->makeCapture();
        options.screenshotFrames = 3;
        click(options.scheduledInputs, 1, 1275.0f, 94.0f);
        const float ax = plot.x + plot.w * 0.55f;
        const float ay = plot.y + plot.h * 0.45f;
        options.scheduledInputs.push_back({2, mouseMotion(ax, ay)});
        options.scheduledInputs.push_back({2, mouseWheel(ax, ay, 1.0f)});
        const ScenarioResult r = runScenario("22_fft_spectrum", std::move(options));
        CHECK(r.state.fftMode);
        CHECK(r.state.spectrumValid);
        CHECK_NEAR(r.state.peakFrequency, 2000.0, 40.0);
        CHECK(r.state.peakDbv > -1.6 && r.state.peakDbv < -0.4);
        CHECK_NEAR(r.state.fftView.xMax - r.state.fftView.xMin, 40000.0 * 0.86, 50.0);
        CHECK_NEAR(r.state.fftView.xMin, 0.55 * 40000.0 * (1.0 - 0.86), 50.0);
    }

    // Trigger level stepper: clicking + at (250, 378) raises the level by
    // 0.1 V and requests a fresh hardware capture.
    {
        auto fake = std::make_shared<FakeExternalSource>();
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = fake->makeCapture();
        options.screenshotFrames = 3;
        click(options.scheduledInputs, 1, 250.0f, 378.0f);
        const ScenarioResult r = runScenario("23_trigger_level_step", std::move(options));
        CHECK_NEAR(r.state.request.trigger.levelVolts, 1.6, 1e-9);
        const sv::CaptureRequest applied = fake->lastRequestSnapshot();
        CHECK_NEAR(applied.trigger.levelVolts, 1.6, 1e-9);
        CHECK(fake->acquireCount.load() >= 1);
    }

    // AUTO: closed-loop hardware timebase + vertical range. The 2 kHz / 2 Vpp
    // fake signal converges to 4.1 periods -> 100 MSa/s / 204.8 kpts, 500
    // mV/div for CH0 and a centred offset code; CH1 (0.1 V flat) gets
    // 50 mV/div via one-gear-per-frame steps.
    {
        auto fake = std::make_shared<FakeExternalSource>();
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = fake->makeCapture();
        options.screenshotFrames = 12;
        options.screenshotDelayMs = 450;
        click(options.scheduledInputs, 1, 1211.0f, 94.0f); // AUTO header button
        const ScenarioResult r = runScenario("24_auto_range", std::move(options));
        CHECK(!r.state.autoActive);
        CHECK(r.state.autoSteps >= 4);
        CHECK(r.state.request.sampleRateHz == 100'000'000ULL);
        CHECK(r.state.request.samplesPerChannel == 204'800ULL);
        CHECK(r.state.request.channels[0].vdivMv == 500);
        CHECK(r.state.request.channels[0].offsetCode == 175);
        CHECK(r.state.request.channels[1].vdivMv == 50);
        CHECK(r.state.request.channels[1].offsetCode == 175);
        const sv::CaptureRequest applied = fake->lastRequestSnapshot();
        CHECK(applied.sampleRateHz == 100'000'000ULL);
        CHECK(applied.samplesPerChannel == 204'800ULL);
        CHECK(applied.channels[0].vdivMv == 500);
        CHECK(applied.channels[0].offsetCode == 175);
        CHECK_NEAR(r.state.request.trigger.levelVolts, 1.0, 0.02);
        CHECK_NEAR(applied.trigger.levelVolts, 1.0, 0.02);
        CHECK_NEAR(r.state.sampleRate, 100'000'000.0, 1.0);
        CHECK(r.state.captureId == 3004);
        CHECK_NEAR(r.state.view.xMin, 0.0, 1e-12);
        CHECK_NEAR(r.state.view.xMax, 204800.0 / 100'000'000.0, 1e-9);
        CHECK_NEAR(r.state.view.spanY(), 2.4, 0.05);
    }

    // Smart timebase: zooming into the time view automatically re-acquires at
    // a higher sample rate (up to 100 MSa/s) instead of stretching the old
    // 1 MSa/s capture. The 120 ms debounce needs real paced frames.
    {
        auto fake = std::make_shared<FakeExternalSource>();
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = fake->makeCapture();
        options.screenshotFrames = 5;
        options.screenshotDelayMs = 750;
        const float ax = plot.x + plot.w * 0.55f;
        const float ay = plot.y + plot.h * 0.40f;
        options.scheduledInputs = {
            {1, mouseMotion(ax, ay)},
            {1, mouseWheel(ax, ay, 1.0f)},
            {1, mouseWheel(ax, ay, 1.0f)},
            {1, mouseWheel(ax, ay, 1.0f)},
            {1, mouseWheel(ax, ay, 1.0f)},
        };
        const ScenarioResult r = runScenario("25_smart_timebase_zoom", std::move(options));
        const double newSpan = 0.008192 * std::pow(0.86, 4.0);
        const uint64_t expectedSamples =
            static_cast<uint64_t>(
                std::ceil(newSpan * 2.0 * 100'000'000.0 / 1024.0)) *
            1024ULL;
        const double captureDuration =
            static_cast<double>(expectedSamples) / 100'000'000.0;
        CHECK(r.state.request.sampleRateHz == 100'000'000ULL);
        CHECK(r.state.request.samplesPerChannel == expectedSamples);
        const sv::CaptureRequest applied = fake->lastRequestSnapshot();
        CHECK(applied.sampleRateHz == 100'000'000ULL);
        CHECK(applied.samplesPerChannel == expectedSamples);
        CHECK(fake->acquireCount.load() >= 1);
        CHECK(r.state.captureId == 3001);
        CHECK_NEAR(r.state.sampleRate, 100'000'000.0, 1.0);
        CHECK_NEAR(r.state.captureDuration, captureDuration, 1e-9);
        CHECK(r.state.captureDuration > newSpan * 1.5);
        CHECK_NEAR(r.state.view.spanX(), newSpan, 1e-9);
        CHECK_NEAR(r.state.view.xMin, (captureDuration - newSpan) * 0.5, 1e-9);
        CHECK_NEAR(r.state.view.xMax, (captureDuration + newSpan) * 0.5, 1e-9);
    }

    // After smart-timebase recapture the overview viewport is smaller than the
    // full record, so dragging it pans through the retained surrounding data.
    {
        auto fake = std::make_shared<FakeExternalSource>();
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = fake->makeCapture();
        options.screenshotFrames = 10;
        options.screenshotDelayMs = 1200;
        const float ax = plot.x + plot.w * 0.55f;
        const float ay = plot.y + plot.h * 0.40f;
        const float overviewY = plot.bottom() + 44.0f + 25.0f;
        const float dragX = plot.x + plot.w * 0.5f;
        options.scheduledInputs = {
            {1, mouseMotion(ax, ay)},
            {1, mouseWheel(ax, ay, 1.0f)},
            {1, mouseWheel(ax, ay, 1.0f)},
            {1, mouseWheel(ax, ay, 1.0f)},
            {1, mouseWheel(ax, ay, 1.0f)},
            {40, mouseMotion(dragX, overviewY)},
            {40, mouseButton(true, dragX, overviewY)},
            {40, mouseMotion(dragX + 60.0f, overviewY)},
            {40, mouseMotion(dragX + 120.0f, overviewY)},
            {41, mouseButton(false, dragX + 120.0f, overviewY)},
        };
        const ScenarioResult r = runScenario("38_overview_after_smart_timebase", std::move(options));
        const double newSpan = 0.008192 * std::pow(0.86, 4.0);
        const uint64_t expectedSamples =
            static_cast<uint64_t>(
                std::ceil(newSpan * 2.0 * 100'000'000.0 / 1024.0)) *
            1024ULL;
        const double captureDuration =
            static_cast<double>(expectedSamples) / 100'000'000.0;
        const double centeredMin = (captureDuration - newSpan) * 0.5;
        const double expectedShift = 120.0 / plot.w * captureDuration;
        CHECK(r.state.captureDuration > newSpan * 1.5);
        CHECK_NEAR(r.state.view.spanX(), newSpan, 1e-9);
        CHECK_NEAR(r.state.view.xMin, centeredMin + expectedShift, 1e-6);
        CHECK_NEAR(r.state.view.xMax, r.state.view.xMin + newSpan, 1e-6);
    }

    // Single-channel 2 Mpts mode: clicking CH0 in the top bar switches the
    // hardware request to mask 0x01, allowing 200 MSa/s and deeper memory.
    {
        auto fake = std::make_shared<FakeExternalSource>();
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = fake->makeCapture();
        options.screenshotFrames = 5;
        click(options.scheduledInputs, 1, 686.0f, 29.0f); // CH0 mode chip
        const ScenarioResult r = runScenario("26_single_channel_mode", std::move(options));
        CHECK(r.state.request.channelMask == 0x01u);
        CHECK(r.state.request.sampleRateHz == 200'000'000ULL);
        CHECK(r.state.request.samplesPerChannel == 1'638'400ULL);
        const sv::CaptureRequest applied = fake->lastRequestSnapshot();
        CHECK(applied.channelMask == 0x01u);
        CHECK(applied.sampleRateHz == 200'000'000ULL);
        CHECK(applied.samplesPerChannel == 1'638'400ULL);
        CHECK(r.state.channelNames.size() == 1);
        CHECK(r.state.channelNames.size() == 1 && r.state.channelNames[0] == "CH0");
        CHECK_NEAR(r.state.sampleRate, 200'000'000.0, 1.0);
    }

    // Live acquisition runs back-to-back instead of waiting 700 ms between
    // frames. The paced run must deliver multiple captures in 140 ms.
    {
        auto fake = std::make_shared<FakeExternalSource>();
        fake->acquireDelayMs = 10;
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = fake->makeCapture();
        options.screenshotFrames = 4;
        options.screenshotDelayMs = 140;
        click(options.scheduledInputs, 1, 1436.0f, 29.0f); // Run
        const ScenarioResult r = runScenario("27_live_refresh", std::move(options));
        CHECK(r.state.running);
        CHECK(fake->acquireCount.load() >= 2);
    }

    // FFT display controls: AVG chip and window cycle chip inside the plot.
    {
        auto fake = std::make_shared<FakeExternalSource>();
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = fake->makeCapture();
        options.screenshotFrames = 5;
        click(options.scheduledInputs, 1, 1275.0f, 94.0f); // FFT header button
        click(options.scheduledInputs, 2, 1322.0f, 140.0f); // AVG chip
        click(options.scheduledInputs, 3, 1260.0f, 140.0f); // window chip -> Hamming
        const ScenarioResult r = runScenario("28_fft_options", std::move(options));
        CHECK(r.state.fftMode);
        CHECK(r.state.fftAverage);
        CHECK(r.state.fftWindow == "Hamming");
        CHECK(r.state.fftSize == 8192u);
        CHECK(r.state.spectrumValid);
        CHECK_NEAR(r.state.peakFrequency, 2000.0, 40.0);
    }

    // Single-channel CH1: the coupling chip must toggle hardware channel 1,
    // not capture channel index 0 (which is CH1 in single-channel mode).
    {
        auto fake = std::make_shared<FakeExternalSource>();
        sv::AppOptions options;
        options.captureSource = fake;
        options.captureRequest.channelMask = 0x02;
        options.initialCapture = fake->makeCaptureWith(1'000'000, 8192, 0x02);
        options.screenshotFrames = 3;
        click(options.scheduledInputs, 1, 275.0f, 159.0f); // coupling chip
        const ScenarioResult r = runScenario("29_single_ch1_coupling", std::move(options));
        CHECK(r.state.request.channelMask == 0x02u);
        CHECK(!r.state.request.channels[0].acCoupling);
        CHECK(r.state.request.channels[1].acCoupling);
        const sv::CaptureRequest applied = fake->lastRequestSnapshot();
        CHECK(applied.channelMask == 0x02u);
        CHECK(!applied.channels[0].acCoupling);
        CHECK(applied.channels[1].acCoupling);
        CHECK(r.state.channelNames.size() == 1 && r.state.channelNames[0] == "CH1");
    }

    // Switching dual CH0-triggered acquisition to single CH1 must clear the
    // now-disabled CH0 trigger source (otherwise hardware trigger times out).
    {
        auto fake = std::make_shared<FakeExternalSource>();
        sv::AppOptions options;
        options.captureSource = fake;
        options.captureRequest.trigger.source = sv::TriggerSource::Ch0;
        options.initialCapture = fake->makeCapture();
        options.screenshotFrames = 4;
        click(options.scheduledInputs, 1, 738.0f, 29.0f); // ACQ CH1 chip
        const ScenarioResult r = runScenario("30_single_ch1_trigger_sanitize", std::move(options));
        CHECK(r.state.request.channelMask == 0x02u);
        CHECK(r.state.request.trigger.source == sv::TriggerSource::Auto);
        const sv::CaptureRequest applied = fake->lastRequestSnapshot();
        CHECK(applied.channelMask == 0x02u);
        CHECK(applied.trigger.source == sv::TriggerSource::Auto);
        CHECK(r.state.channelNames.size() == 1 && r.state.channelNames[0] == "CH1");
    }

    // No trigger event should enter a retryable WAITING state, not HW ERROR.
    {
        auto fake = std::make_shared<FakeExternalSource>();
        fake->triggerTimeout = true;
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = fake->makeCapture();
        options.screenshotFrames = 5;
        click(options.scheduledInputs, 1, 86.0f, 348.0f); // trigger source CH0
        const ScenarioResult r = runScenario("31_trigger_waiting", std::move(options));
        CHECK(r.state.request.trigger.source == sv::TriggerSource::Ch0);
        CHECK(r.state.triggerWaiting);
        CHECK(r.state.sourceError.empty());
        CHECK(r.state.captureId == 3000); // keeps the last good frame
        const sv::CaptureRequest applied = fake->lastRequestSnapshot();
        CHECK(applied.trigger.source == sv::TriggerSource::Ch0);
        CHECK(fake->acquireCount.load() >= 1);
    }

    // The next retry after a trigger timeout succeeds: the WAITING state must
    // clear and a fresh frame must be applied.
    {
        auto fake = std::make_shared<FakeExternalSource>();
        fake->triggerTimeoutsRemaining = 1;
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = fake->makeCapture();
        options.screenshotFrames = 10;
        options.screenshotDelayMs = 650;
        click(options.scheduledInputs, 1, 86.0f, 348.0f); // trigger source CH0
        const ScenarioResult r = runScenario("32_trigger_recovery", std::move(options));
        CHECK(r.state.request.trigger.source == sv::TriggerSource::Ch0);
        CHECK(!r.state.triggerWaiting);
        CHECK(r.state.sourceError.empty());
        CHECK(fake->acquireCount.load() >= 2);
        CHECK(r.state.captureId > 3000);
    }

    // Stopping while WAITING (or while a stale timeout is still in flight)
    // must leave the UI stopped rather than stuck on WAITING.
    {
        auto fake = std::make_shared<FakeExternalSource>();
        fake->triggerTimeout = true;
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = fake->makeCapture();
        options.screenshotFrames = 10;
        options.screenshotDelayMs = 800;
        click(options.scheduledInputs, 1, 1436.0f, 29.0f); // Run
        click(options.scheduledInputs, 3, 86.0f, 348.0f);  // trigger source CH0
        click(options.scheduledInputs, 25, 1436.0f, 29.0f); // stop
        const ScenarioResult r = runScenario("33_trigger_timeout_stop", std::move(options));
        CHECK(r.state.request.trigger.source == sv::TriggerSource::Ch0);
        CHECK(!r.state.running);
        CHECK(!r.state.triggerWaiting);
        CHECK(r.state.sourceError.empty());
        CHECK(fake->acquireCount.load() >= 1);
    }

    // A delayed CH0 timeout finishing after switching back to AUTO must be
    // ignored as stale: no WAITING, immediate AUTO retry, fresh frame.
    {
        auto fake = std::make_shared<FakeExternalSource>();
        fake->triggerTimeout = true;
        fake->acquireDelayMs = 150;
        sv::AppOptions options;
        options.captureSource = fake;
        options.initialCapture = fake->makeCapture();
        options.screenshotFrames = 10;
        options.screenshotDelayMs = 650;
        click(options.scheduledInputs, 1, 86.0f, 348.0f); // trigger source CH0
        click(options.scheduledInputs, 3, 40.0f, 348.0f); // trigger source AUTO
        const ScenarioResult r = runScenario("34_trigger_stale_auto", std::move(options));
        CHECK(r.state.request.trigger.source == sv::TriggerSource::Auto);
        CHECK(!r.state.triggerWaiting);
        CHECK(r.state.sourceError.empty());
        CHECK(fake->acquireCount.load() >= 2);
        CHECK(r.state.captureId > 3000);
    }
}

void testExternalCaptureSource() {
    auto fake = std::make_shared<FakeExternalSource>();
    sv::AppOptions options;
    options.captureSource = fake;
    options.initialCapture = fake->makeCapture();
    options.screenshotFrames = 3;
    options.scheduledInputs = {{1, mouseMotion(1343.0f, 29.0f)}};
    click(options.scheduledInputs, 1, 1343.0f, 29.0f);

    const ScenarioResult r = runScenario("16_external_source_single", std::move(options));
    CHECK(fake->acquireCount.load() == 1);
    CHECK(!r.state.running);
    CHECK(r.state.captureId == 3001);
    CHECK(r.state.selected == 0);
    CHECK(r.state.channelOffsets.size() == 2);
    CHECK_NEAR(r.state.view.xMax, 0.008192, 1e-9);
    CHECK_NEAR(r.state.view.spanY(), 2.4, 0.05); // 2 Vpp plus 10% padding

    // Live run path: Run starts background acquisition; the worker's result is
    // applied on a later frame without any synchronous acquire on the UI thread.
    auto liveFake = std::make_shared<FakeExternalSource>();
    liveFake->acquireDelayMs = 25;
    sv::AppOptions liveOptions;
    liveOptions.captureSource = liveFake;
    liveOptions.initialCapture = liveFake->makeCapture();
    liveOptions.screenshotFrames = 4;
    liveOptions.scheduledInputs = {{1, mouseMotion(1436.0f, 29.0f)}};
    click(liveOptions.scheduledInputs, 1, 1436.0f, 29.0f);
    const ScenarioResult live = runScenario("17_external_source_run", std::move(liveOptions));
    CHECK(live.state.running);
    CHECK(liveFake->acquireCount.load() >= 1);
    CHECK(live.state.captureId >= 3001);
    CHECK(live.state.view.xMax == 0.008192);
}

} // namespace

int main() {
    std::filesystem::create_directories(kArtifactDir);

    // Headless, deterministic environment: dummy video device, software renderer.
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    SDL_SetHint(SDL_HINT_RENDER_DRIVER, "software");
    SDL_SetHint(SDL_HINT_RENDER_VSYNC, "0");
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        std::fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }

    testBaseline();
    testDragChannel();
    testWheelZoomX();
    testWheelZoomYWithShift();
    testWheelZoomBothWithCtrl();
    testPanAndReset();
    testVoltageRulersAndAcCoupling();
    testVdivControlsAndTimebaseLimit();
    testMultiChannelMeasurements();
    testRangeWarnings();
    testOverviewDragAndResize();
    testTransportAndChannelButtons();
    testFitAndHover();
    testExternalCaptureSource();
    testFeatureControlsAndFft();

    SDL_Quit();

    if (g_failures == 0) {
        std::printf("All SmoothView UI interaction tests passed.\n");
        return 0;
    }
    std::fprintf(stderr, "%d UI test(s) failed.\n", g_failures);
    return 1;
}
