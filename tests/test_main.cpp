#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "smoothview/core/Types.hpp"
#include "smoothview/hardware/DscopeProtocol.hpp"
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

void testDscopeProtocol() {
    using namespace sv::dscope;

    CHECK(sizeof(CtlHeader) == 4);
    CHECK(sizeof(CtlWriteCommand) == 64);
    CHECK(sizeof(TriggerPosition) == 24);
    CHECK(sizeof(DslSetting) == 372);
    CHECK(alignUp(1, 512) == 512);
    CHECK(alignUp(513, 512) == 1024);
    CHECK(alignUp(2'000'988 + 512, 512) == 2'001'920);

    CHECK(vgainForVdiv(1000) == 0x06CF00u);
    CHECK(vgainForVdiv(2000) == 0x044F00u);
    CHECK(vgainForVdiv(123) == 0u);
    CHECK_NEAR(voltageScaleVoltsPerCount(1000), 10.0 / 235.0, 1e-7);

    CHECK(computeSampleDivider(200'000'000, 1'000'000, 2) == 100u);
    CHECK(computeSampleDivider(200'000'000, 100'000'000, 2) == 1u);
    CHECK(computeSampleDivider(200'000'000, 50'000'000, 2) == 2u);
    CHECK(computeSampleDivider(200'000'000, 0, 2) == 0u);

    CHECK(computeOffsetLow(128, 930, 60) == 526u);
    CHECK(makeOffsetCommand(0, 128, 930, 60) ==
          (0x10ULL + ((((128ULL << 32) + 526ULL)) << 8)));
    CHECK(computeOffsetLow(512, 930, 60) == 1927u);
    CHECK(computeOffsetLow(245, 920, 50) == 933u);
    CHECK(makeOffsetCommand(0, 512, 930, 60) ==
          (0x10ULL + ((((512ULL << 32) + 1927ULL)) << 8)));
    CHECK(makeOffsetCommand(1, 512, 930, 60) ==
          (0x80ULL + 0x10ULL + ((((512ULL << 32) + 1927ULL)) << 8)));

    // Synthetic two-channel packet with 65536 samples per channel.
    const uint64_t actualSamples = 65536;
    const uint64_t limitSamples = 65536;
    const size_t base = metadataByteOffset(actualSamples, 2);
    CHECK(base == 131072u);
    std::vector<uint8_t> buffer(base + 172, 0);
    auto put16 = [&](size_t offset, uint16_t value) {
        buffer[offset] = static_cast<uint8_t>(value & 0xFF);
        buffer[offset + 1] = static_cast<uint8_t>(value >> 8);
    };
    auto put32 = [&](size_t offset, uint32_t value) {
        buffer[offset] = static_cast<uint8_t>(value & 0xFF);
        buffer[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xFF);
        buffer[offset + 2] = static_cast<uint8_t>((value >> 16) & 0xFF);
        buffer[offset + 3] = static_cast<uint8_t>((value >> 24) & 0xFF);
    };
    put16(base + 0, kDsoPacketId);
    put16(base + 2, 0x005A);
    put32(base + 4, static_cast<uint32_t>(actualSamples) | 0x40000000u | 0x80000000u);
    put32(base + 8, 100u | 0x80000000u);
    buffer[base + 11] = static_cast<uint8_t>(0x80u | (2u << 3) | 3u); // toggle bit + trig channel/offset
    buffer[base + 66] = 133;
    buffer[base + 67] = 131;
    buffer[base + 102] = 210;
    buffer[base + 130] = 137;
    buffer[base + 131] = 134;
    buffer[base + 166] = 200;

    const DsoMetadata meta = parseMetadata(buffer.data(), buffer.size(), actualSamples, 2);
    CHECK(meta.valid);
    CHECK(meta.packetId == kDsoPacketId);
    CHECK(meta.vlen == 65536u);
    CHECK(meta.sampleDivider == 100u);
    CHECK(meta.measureValid);
    CHECK(meta.streamMode);
    CHECK(meta.triggerFlag == false);
    CHECK(meta.dividerToggle);
    CHECK(meta.triggerChannel == 2);
    CHECK(meta.triggerOffset == 3);
    CHECK(meta.ch0Max == 133 && meta.ch0Min == 131);
    CHECK(meta.ch1Max == 137 && meta.ch1Min == 134);
    CHECK(meta.hwOffset0 == 210 && meta.hwOffset1 == 200);
    CHECK(decodedSampleCount(meta, limitSamples, 2) == 65536u);
    CHECK(decodedSampleCount(meta, 1000, 2) == 1000u);

    // Truncated buffer and wrong packet id must both be rejected.
    CHECK(!parseMetadata(buffer.data(), base + 100, actualSamples, 2).valid);
    put16(base + 0, 0x1234);
    CHECK(!parseMetadata(buffer.data(), buffer.size(), actualSamples, 2).valid);
}

} // namespace

int main() {
    testGeometry();
    testViewportMapping();
    testDemoCapture();
    testMeasurements();
    testTraceDecimation();
    testDscopeProtocol();

    if (g_failures == 0) {
        std::printf("All SmoothView tests passed.\n");
        return 0;
    }
    std::fprintf(stderr, "%d test(s) failed.\n", g_failures);
    return 1;
}
