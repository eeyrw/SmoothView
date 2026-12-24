#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "smoothview/core/Types.hpp"
#include "smoothview/waveform/Waveform.hpp"
#include "waveform/DemoSource.hpp"

namespace {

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
        std::fprintf(stderr, "FAIL %s:%d: %s (actual %.9g, expected %.9g, tol %.3g)\n", file, line,
                     expression, actual, expected, tolerance);
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __FILE__, __LINE__)
#define CHECK_NEAR(actual, expected, tolerance) \
    checkNear((actual), (expected), (tolerance), #actual, __FILE__, __LINE__)

void testViewportMapping() {
    sv::Viewport view;
    view.xMin = 0.0;
    view.xMax = 0.01;
    view.yMin = -4.0;
    view.yMax = 4.0;
    const sv::Rect plot{100.0f, 50.0f, 1000.0f, 600.0f};

    CHECK_NEAR(view.timeAtX(100.0, plot), 0.0, 1e-12);
    CHECK_NEAR(view.timeAtX(1100.0, plot), 0.01, 1e-12);
    CHECK_NEAR(view.voltageAtY(50.0, plot), 4.0, 1e-12);
    CHECK_NEAR(view.voltageAtY(650.0, plot), -4.0, 1e-12);
    CHECK_NEAR(view.yForVoltage(0.0, plot), 350.0, 1e-9);
    CHECK_NEAR(view.xForTime(0.005, plot), 600.0, 1e-9);
}

void testDemoCapture() {
    const auto frames = sv::demo::makeDemoFrames();
    CHECK(frames.size() == static_cast<size_t>(sv::demo::kFrameCount));
    CHECK(!frames.empty());
    if (frames.empty()) {
        return;
    }
    const auto& capture = *frames.front();
    CHECK(capture.channels.size() == 4);
    CHECK(capture.sampleCount() == sv::demo::kSampleCount);
    CHECK_NEAR(capture.sampleRate, 25'000'000.0, 1e-6);
    CHECK_NEAR(capture.duration(), 0.01, 1e-6);
    for (const auto& channel : capture.channels) {
        CHECK(channel.enabled);
        CHECK(channel.samples.size() == sv::demo::kSampleCount);
    }
    if (capture.channels.size() == 4) {
        CHECK(capture.channels[0].name == "CH1");
        CHECK(capture.channels[0].samples[0] != capture.channels[1].samples[0] ||
              capture.channels[0].samples[10] != capture.channels[1].samples[10]);
    }
}

void testMeasurements() {
    sv::Channel channel;
    channel.name = "test";
    channel.offset = 5.0;
    const double sampleRate = 1000.0;
    const int n = 1000; // one second, 10 Hz sine with 1 V amplitude
    channel.samples.resize(n);
    for (int i = 0; i < n; ++i) {
        channel.samples[i] = static_cast<float>(std::sin(2.0 * 3.14159265358979323846 * 10.0 *
                                                          static_cast<double>(i) / sampleRate));
    }
    const sv::Measurements m = sv::measureVisible(channel, sampleRate, 0.0, 0.999);
    CHECK(m.valid);
    CHECK_NEAR(m.vpp, 2.0, 0.02);
    CHECK_NEAR(m.maximum, 1.0, 0.01);
    CHECK_NEAR(m.minimum, -1.0, 0.01);
    CHECK_NEAR(m.mean, 0.0, 0.02);
    CHECK_NEAR(m.rms, 1.0 / std::sqrt(2.0), 0.02);
    CHECK_NEAR(m.frequency, 10.0, 0.05);
}

void testTraceDecimation() {
    sv::Channel channel;
    channel.offset = 0.0;
    const double sampleRate = 1'000'000.0;
    channel.samples.resize(100'000);
    for (size_t i = 0; i < channel.samples.size(); ++i) {
        channel.samples[i] = std::sin(2.0 * 3.14159265358979323846 * 1000.0 *
                                      static_cast<double>(i) / sampleRate);
    }
    sv::Viewport view;
    view.xMin = 0.0;
    view.xMax = 0.1; // 0.1 s of data
    view.yMin = -1.2;
    view.yMax = 1.2;
    const sv::Rect plot{0.0f, 0.0f, 500.0f, 300.0f};

    const auto trace = sv::buildTrace(channel, view, plot, sampleRate, 50.0f);
    CHECK(trace.size() >= 100);
    CHECK(trace.size() <= 1010); // decimated to at most two points per pixel column
    bool inside = true;
    for (const auto& p : trace) {
        if (p.x < -1.0f || p.x > 501.0f || p.y < -51.0f || p.y > 351.0f) {
            inside = false;
        }
    }
    CHECK(inside);

    // Zoomed in: one point per sample, connected in order.
    view.xMin = 0.00500;
    view.xMax = 0.00505; // 50 samples
    const auto zoomed = sv::buildTrace(channel, view, plot, sampleRate, 50.0f);
    CHECK(zoomed.size() >= 50);
    CHECK(zoomed.size() <= 55);

    // Hit-test span at x should cover the waveform at the center of the plot.
    view.xMin = 0.0;
    view.xMax = 0.1;
    const sv::VerticalSpan span = sv::traceSpanAtX(channel, view, plot, sampleRate, 250.0f);
    CHECK(span.valid);
    CHECK(span.top < span.bottom);
    CHECK(span.top >= -10.0f || span.bottom <= 310.0f);
}

void testGeometry() {
    const sv::Rect r{10.0f, 20.0f, 100.0f, 50.0f};
    CHECK(r.contains(10.0f, 20.0f));
    CHECK(!r.contains(110.0f, 70.0f));
    CHECK_NEAR(r.right(), 110.0, 1e-6);
    CHECK_NEAR(r.centerY(), 45.0, 1e-6);
    const sv::Rect inner = r.inset(5.0f);
    CHECK_NEAR(inner.x, 15.0, 1e-6);
    CHECK_NEAR(inner.w, 90.0, 1e-6);
    const sv::Color c = sv::Color::fromHex(0x4DD9FF, 128);
    CHECK(c.r == 0x4D && c.g == 0xD9 && c.b == 0xFF && c.a == 128);
    CHECK_NEAR(c.withAlpha(0.5f).a, 64.0, 1.0);
}

} // namespace

int main() {
    testGeometry();
    testViewportMapping();
    testDemoCapture();
    testMeasurements();
    testTraceDecimation();

    if (g_failures == 0) {
        std::printf("All SmoothView tests passed.\n");
        return 0;
    }
    std::fprintf(stderr, "%d test(s) failed.\n", g_failures);
    return 1;
}
