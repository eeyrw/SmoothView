#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>

#include "smoothview/core/Types.hpp"
#include "smoothview/hardware/DscopeProtocol.hpp"
#include "smoothview/waveform/Analysis.hpp"
#include "smoothview/waveform/CaptureSource.hpp"
#include "smoothview/waveform/Waveform.hpp"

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

    const sv::TraceGeometry dense =
        sv::buildTraceGeometry(channel, view, plot, sampleRate, 50.0f);
    CHECK(dense.polyline.empty());
    CHECK(dense.envelopeSegments.size() >= 500); // ~2 endpoints per pixel column
    bool inside = true;
    for (const auto& p : dense.envelopeSegments) {
        if (p.x < -1.0f || p.x > 501.0f || p.y < -51.0f || p.y > 351.0f) {
            inside = false;
        }
    }
    CHECK(inside);
    for (size_t i = 0; i + 1 < dense.envelopeSegments.size(); i += 2) {
        CHECK(dense.envelopeSegments[i].x == dense.envelopeSegments[i + 1].x);
        CHECK(dense.envelopeSegments[i].y <= dense.envelopeSegments[i + 1].y);
    }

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
    auto put64 = [&](size_t offset, uint64_t value) {
        for (int i = 0; i < 8; ++i) {
            buffer[offset + static_cast<size_t>(i)] =
                static_cast<uint8_t>((value >> (8 * i)) & 0xFF);
        }
    };
    put16(base + 0, kDsoPacketId);
    put16(base + 2, 0x005A);
    put32(base + 4, static_cast<uint32_t>(actualSamples) | 0x40000000u | 0x80000000u);
    put32(base + 8, 100u | 0x80000000u);
    buffer[base + 11] = static_cast<uint8_t>(0x80u | (2u << 3) | 3u); // toggle bit + trig channel/offset
    buffer[base + 66] = 133;
    buffer[base + 67] = 131;
    put32(base + 68, 4u);    // ch0 cyc_cnt
    put32(base + 72, 400u);  // ch0 cyc_tlen
    put32(base + 76, 200u);  // ch0 cyc_plen
    put32(base + 80, 0u);    // ch0 cyc_llen
    put32(base + 84, 0x0000C000u); // level_valid | plevel
    buffer[base + 86] = 200;
    buffer[base + 87] = 40;
    put32(base + 88, 10u);
    put32(base + 92, 12u);
    put64(base + 96, 123456789ULL);
    put32(base + 104, 1000u);
    put32(base + 108, 2u);
    put32(base + 112, 3u);
    put32(base + 116, 4u);
    buffer[base + 102] = 210;
    buffer[base + 130] = 137;
    buffer[base + 131] = 134;
    put32(base + 132, 5u);   // ch1 cyc_cnt
    put32(base + 136, 500u); // ch1 cyc_tlen
    put32(base + 140, 250u);
    put32(base + 144, 0u);
    put32(base + 148, 0x00008000u);
    buffer[base + 150] = 190;
    buffer[base + 151] = 60;
    put32(base + 168, 2000u); // ch1 acc_mean (first slot)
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
    CHECK(meta.channel[0].maxRaw == 133 && meta.channel[0].minRaw == 131);
    CHECK(meta.channel[0].cycleCount == 4u);
    CHECK(meta.channel[0].cycleTotalSamples == 400u);
    CHECK(meta.channel[0].cyclePulseSamples == 200u);
    CHECK(meta.channel[0].cycleLowSamples == 0u);
    CHECK(meta.channel[0].levelValid);
    CHECK(meta.channel[0].pulseLevel);
    CHECK(meta.channel[0].highLevel == 200 && meta.channel[0].lowLevel == 40);
    CHECK(meta.channel[0].riseSamples == 10u && meta.channel[0].fallSamples == 12u);
    CHECK(meta.channel[0].accSquare == 123456789ULL);
    CHECK(meta.channel[0].accMean == 1009u);
    CHECK(meta.channel[1].maxRaw == 137 && meta.channel[1].minRaw == 134);
    CHECK(meta.channel[1].cycleCount == 5u);
    CHECK(meta.channel[1].cycleTotalSamples == 500u);
    CHECK(meta.channel[1].levelValid);
    CHECK(!meta.channel[1].pulseLevel);
    CHECK(meta.channel[1].highLevel == 190 && meta.channel[1].lowLevel == 60);
    CHECK(meta.channel[1].accMean == 2000u);
    CHECK(decodedSampleCount(meta, limitSamples, 2) == 65536u);
    CHECK(decodedSampleCount(meta, 1000, 2) == 1000u);

    // Single-channel layout: metadata starts after one byte per sample and
    // decoded samples double vlen.
    CHECK(metadataByteOffset(actualSamples, 1) == actualSamples);
    std::vector<uint8_t> single(base, 0);
    const size_t singleBase = actualSamples;
    auto put16s = [&](size_t offset, uint16_t value) {
        single[offset] = static_cast<uint8_t>(value & 0xFF);
        single[offset + 1] = static_cast<uint8_t>(value >> 8);
    };
    auto put32s = [&](size_t offset, uint32_t value) {
        single[offset] = static_cast<uint8_t>(value & 0xFF);
        single[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xFF);
        single[offset + 2] = static_cast<uint8_t>((value >> 16) & 0xFF);
        single[offset + 3] = static_cast<uint8_t>((value >> 24) & 0xFF);
    };
    put16s(singleBase + 0, kDsoPacketId);
    put32s(singleBase + 4, static_cast<uint32_t>(actualSamples / 2) | 0x40000000u);
    put32s(singleBase + 8, 200u);
    single[singleBase + 102] = 128;
    single[singleBase + 166] = 128;
    const DsoMetadata singleMeta =
        parseMetadata(single.data(), single.size(), actualSamples, 1);
    CHECK(singleMeta.valid);
    CHECK(singleMeta.sampleDivider == 200u);
    CHECK(singleMeta.hwOffset0 == 128 && singleMeta.hwOffset1 == 128);
    CHECK(decodedSampleCount(singleMeta, 2'000'000, 1) == 65536u);

    // Bundled bitstream resolution: default finds firmware/DSCopeU2P20.bin;
    // an explicit path is preserved so callers can report exact errors.
    const std::string bundled = resolveBitstreamPath("");
    std::error_code bitstreamError;
    CHECK(!bundled.empty());
    CHECK(std::filesystem::is_regular_file(bundled, bitstreamError));
    CHECK(bundled.find("DSCopeU2P20.bin") != std::string::npos);
    CHECK(resolveBitstreamPath("/nonexistent/DSCopeU2P20.bin") ==
          "/nonexistent/DSCopeU2P20.bin");

    // Truncated buffer and wrong packet id must both be rejected.
    CHECK(!parseMetadata(buffer.data(), base + 100, actualSamples, 2).valid);
    CHECK(!parseMetadata(single.data(), singleBase + 100, actualSamples, 1).valid);
    put16(base + 0, 0x1234);
    CHECK(!parseMetadata(buffer.data(), buffer.size(), actualSamples, 2).valid);

    // Trigger source / channel-mask consistency (the UI and the hardware
    // backend must both reject impossible combinations).
    CHECK(sv::triggerSourceMatchesChannels(sv::TriggerSource::Auto, 0x01));
    CHECK(sv::triggerSourceMatchesChannels(sv::TriggerSource::Ch0, 0x01));
    CHECK(!sv::triggerSourceMatchesChannels(sv::TriggerSource::Ch0, 0x02));
    CHECK(sv::triggerSourceMatchesChannels(sv::TriggerSource::Ch1, 0x03));
    CHECK(!sv::triggerSourceMatchesChannels(sv::TriggerSource::Ch1, 0x01));
    CHECK(sv::triggerSourceMatchesChannels(sv::TriggerSource::Ch0AndCh1, 0x03));
    CHECK(!sv::triggerSourceMatchesChannels(sv::TriggerSource::Ch0AndCh1, 0x01));
    CHECK(!sv::triggerSourceMatchesChannels(static_cast<sv::TriggerSource>(9), 0x03));

    // No-trigger status packet: valid header with status bit0 clear, packet
    // id 0xA500, vlen=0 and matching divider. Any deviation must not be
    // misclassified as a retryable trigger wait.
    TriggerPosition noTrigger{};
    noTrigger.checkId = kTriggerCheckId;
    noTrigger.status = 0;
    DsoMetadata emptyMeta = meta;
    emptyMeta.vlen = 0;
    CHECK(isDsoNoTriggerResponse(noTrigger, emptyMeta, 100u));
    noTrigger.status = 1;
    CHECK(!isDsoNoTriggerResponse(noTrigger, emptyMeta, 100u));
    emptyMeta.triggerFlag = true;
    CHECK(isDsoNoTriggerResponse(noTrigger, emptyMeta, 100u));
    emptyMeta.triggerFlag = false;
    noTrigger.status = 0;
    CHECK(!isDsoNoTriggerResponse(noTrigger, emptyMeta, 99u));
    emptyMeta.packetId = 0x1234;
    CHECK(!isDsoNoTriggerResponse(noTrigger, emptyMeta, 100u));
    emptyMeta.packetId = kDsoPacketId;
    emptyMeta.vlen = 1;
    CHECK(!isDsoNoTriggerResponse(noTrigger, emptyMeta, 100u));
    noTrigger.checkId = 0x11111111u;
    emptyMeta.vlen = 0;
    CHECK(!isDsoNoTriggerResponse(noTrigger, emptyMeta, 100u));
}

void testRisingEdgeTraceOrdering() {
    // 10 pixel columns, 1000 samples each. Column 4 is a rising step from -1 V
    // to +1 V. Dense rendering must keep one continuous mean point per column
    // (no missing segments) and emit an independent vertical min/max segment
    // for the transition column instead of folding a connected polygon.
    sv::Channel channel;
    channel.samples.resize(10000);
    for (size_t i = 0; i < 10000; ++i) {
        const size_t column = i / 1000;
        if (column < 4) {
            channel.samples[i] = -1.0f;
        } else if (column == 4) {
            channel.samples[i] = (i % 1000) < 500 ? -1.0f : 1.0f;
        } else {
            channel.samples[i] = 1.0f;
        }
    }
    sv::Viewport view;
    view.xMin = 0.0;
    view.xMax = 0.01;
    view.yMin = -1.2;
    view.yMax = 1.2;
    const sv::Rect plot{0.0f, 0.0f, 10.0f, 100.0f};
    const sv::TraceGeometry geometry =
        sv::buildTraceGeometry(channel, view, plot, 1'000'000.0, 96.0f);
    CHECK(geometry.polyline.empty());
    CHECK(geometry.envelopeSegments.size() == 20); // one independent bar per column
    bool foundEdgeColumn = false;
    for (size_t i = 0; i + 1 < geometry.envelopeSegments.size(); i += 2) {
        const sv::Vec2 top = geometry.envelopeSegments[i];
        const sv::Vec2 bottom = geometry.envelopeSegments[i + 1];
        CHECK_NEAR(top.x, bottom.x, 1e-6);
        CHECK(top.y <= bottom.y);
        if (i >= 2) {
            const sv::Vec2 previous = geometry.envelopeSegments[i - 2];
            CHECK(top.x - previous.x < 1.5f);
        }
        if (top.x > 4.2f && top.x < 4.8f) {
            foundEdgeColumn = true;
            CHECK(bottom.y - top.y > 50.0f);
        }
    }
    CHECK(foundEdgeColumn);
}

void testDenseEnvelopeNoMissingColumns() {
    // Full-swing high-frequency alternation: every physical pixel column gets
    // one min/max bar; constant columns keep a minimum 1-pixel height so the
    // trace never disappears or breaks horizontally.
    sv::Channel channel;
    channel.samples.resize(40000);
    for (size_t i = 0; i < channel.samples.size(); ++i) {
        channel.samples[i] = (i & 1u) ? 1.0f : -1.0f;
    }
    sv::Viewport view;
    view.xMin = 0.0;
    view.xMax = 0.04;
    view.yMin = -1.2;
    view.yMax = 1.2;
    const sv::Rect plot{0.0f, 0.0f, 40.0f, 100.0f};
    const sv::TraceGeometry geometry =
        sv::buildTraceGeometry(channel, view, plot, 1'000'000.0, 96.0f);
    CHECK(geometry.polyline.empty());
    CHECK(geometry.envelopeSegments.size() == 80);
    for (size_t i = 0; i + 1 < geometry.envelopeSegments.size(); i += 2) {
        CHECK(geometry.envelopeSegments[i].y < geometry.envelopeSegments[i + 1].y);
        CHECK(geometry.envelopeSegments[i + 1].y - geometry.envelopeSegments[i].y > 50.0f);
    }

    sv::Channel flat;
    flat.samples.assign(40000, 0.25f);
    const sv::TraceGeometry flatGeometry =
        sv::buildTraceGeometry(flat, view, plot, 1'000'000.0, 96.0f, 2.0f);
    CHECK(flatGeometry.polyline.empty());
    CHECK(flatGeometry.envelopeSegments.size() == 160); // 80 physical columns at DPR2
    for (size_t i = 0; i + 1 < flatGeometry.envelopeSegments.size(); i += 2) {
        const float height =
            flatGeometry.envelopeSegments[i + 1].y - flatGeometry.envelopeSegments[i].y;
        CHECK(height >= 0.5f - 1e-4f); // one physical pixel in logical units
    }
}

void testMinMaxTreeQueries() {
    std::vector<float> samples(10000);
    for (size_t i = 0; i < samples.size(); ++i) {
        samples[i] = static_cast<float>((static_cast<int64_t>(i * 7919) % 2003) - 1000);
    }
    sv::MinMaxTree tree;
    tree.build(samples);
    CHECK(tree.validFor(samples));
    const std::pair<size_t, size_t> ranges[] = {
        {0, 0}, {0, 15}, {0, 16}, {0, 9999}, {5, 15}, {5, 16},
        {5, 20}, {16, 31}, {17, 9998}, {9990, 9999}, {123, 4567},
    };
    for (const auto& [begin, end] : ranges) {
        float expectedMin = std::numeric_limits<float>::infinity();
        float expectedMax = -std::numeric_limits<float>::infinity();
        for (size_t i = begin; i <= end; ++i) {
            expectedMin = std::min(expectedMin, samples[i]);
            expectedMax = std::max(expectedMax, samples[i]);
        }
        float actualMin = 0.0f;
        float actualMax = 0.0f;
        tree.query(samples, begin, end, actualMin, actualMax);
        CHECK_NEAR(actualMin, expectedMin, 1e-6);
        CHECK_NEAR(actualMax, expectedMax, 1e-6);
    }
}

void testMathAndSpectrum() {
    using namespace sv;
    std::vector<float> a = {1.0f, 2.0f, 3.0f, 4.0f};
    std::vector<float> b = {0.5f, 0.0f, -2.0f, 2.0f};
    std::vector<float> out;
    CHECK(computeMathSamples(MathOp::Add, a, b, out));
    CHECK(out.size() == 4 && std::abs(out[0] - 1.5f) < 1e-6f && std::abs(out[2] - 1.0f) < 1e-6f);
    CHECK(computeMathSamples(MathOp::Subtract, a, b, out));
    CHECK(std::abs(out[0] - 0.5f) < 1e-6f && std::abs(out[2] - 5.0f) < 1e-6f);
    CHECK(computeMathSamples(MathOp::Multiply, a, b, out));
    CHECK(std::abs(out[3] - 8.0f) < 1e-6f);
    CHECK(computeMathSamples(MathOp::Divide, a, b, out));
    CHECK(std::abs(out[0] - 2.0f) < 1e-6f);
    CHECK(std::abs(out[1]) < 1e-6f); // near-zero denominator guarded
    CHECK(std::abs(out[2] + 1.5f) < 1e-6f);
    CHECK(!computeMathSamples(MathOp::Off, a, b, out));

    // Bin-centered sine: 128 Hz at fs=4096, N=4096 -> 1 V peak = -3.0103 dBV.
    Channel sine;
    sine.name = "sine";
    sine.samples.resize(4096);
    const double fs = 4096.0;
    for (size_t i = 0; i < sine.samples.size(); ++i) {
        sine.samples[i] = static_cast<float>(std::sin(2.0 * 3.14159265358979323846 * 128.0 *
                                                      static_cast<double>(i) / fs));
    }
    SpectrumResult spec = computeSpectrum(sine, fs, 0.0, 1.0);
    CHECK(spec.valid);
    CHECK(spec.fftSize == 4096u);
    CHECK_NEAR(spec.resolutionHz, 1.0, 1e-9);
    CHECK_NEAR(spec.peakFrequency, 128.0, 0.6);
    CHECK_NEAR(spec.peakDbv, -3.0103, 0.15);
    CHECK(spec.noiseFloorDbv < -100.0);

    // DC bin is an RMS/DC level: a constant 1.0 V signal is 0 dBV at bin 0,
    // not -3.01 dBV (which applies to AC sine amplitudes).
    Channel dc;
    dc.samples.assign(4096, 1.0f);
    SpectrumResult dcSpec = computeSpectrum(dc, fs, 0.0, 1.0, 4096u,
                                            SpectrumWindow::Rectangular);
    CHECK(dcSpec.valid);
    CHECK_NEAR(dcSpec.dbv[0], 0.0, 1e-4);
    CHECK(dcSpec.noiseFloorDbv < -60.0);

    // Non-bin-centered 130 Hz: parabolic interpolation must land close.
    for (size_t i = 0; i < sine.samples.size(); ++i) {
        sine.samples[i] = static_cast<float>(std::sin(2.0 * 3.14159265358979323846 * 130.0 *
                                                      static_cast<double>(i) / fs));
    }
    SpectrumResult offBin = computeSpectrum(sine, fs, 0.0, 1.0);
    CHECK(offBin.valid);
    CHECK_NEAR(offBin.peakFrequency, 130.0, 1.0);
    CHECK_NEAR(offBin.peakDbv, -3.0103, 0.6);

    // A visible slice shorter than 256 samples zero-pads to 256 points.
    Channel tiny;
    tiny.samples.assign(64, 1.0f);
    SpectrumResult shortSpec = computeSpectrum(tiny, fs, 0.0, 63.0 / fs);
    CHECK(shortSpec.valid);
    CHECK(shortSpec.fftSize == 256u);

    // Window selection, strongest-peak list, and power averaging.
    Channel twoTone;
    twoTone.samples.resize(8192);
    for (size_t i = 0; i < twoTone.samples.size(); ++i) {
        const double t = static_cast<double>(i) / 8192.0;
        twoTone.samples[i] = static_cast<float>(
            std::sin(2.0 * 3.14159265358979323846 * 1000.0 * t) +
            0.5 * std::sin(2.0 * 3.14159265358979323846 * 3000.0 * t));
    }
    SpectrumResult hann = computeSpectrum(twoTone, 8192.0, 0.0, 8191.0 / 8192.0, 8192,
                                          SpectrumWindow::Hann);
    CHECK(hann.valid && hann.fftSize == 8192u && hann.usedSamples == 8192u);
    CHECK(hann.window == SpectrumWindow::Hann);
    CHECK(hann.peaks.size() >= 2);
    if (hann.peaks.size() >= 2) {
        CHECK_NEAR(hann.peaks[0].frequencyHz, 1000.0, 5.0);
        CHECK_NEAR(hann.peaks[1].frequencyHz, 3000.0, 5.0);
    }
    SpectrumResult hamming = computeSpectrum(twoTone, 8192.0, 0.0, 8191.0 / 8192.0, 8192,
                                             SpectrumWindow::Hamming);
    CHECK(hamming.valid && hamming.window == SpectrumWindow::Hamming);
    CHECK_NEAR(hamming.peakFrequency, 1000.0, 5.0);
    CHECK(std::abs(hamming.peakDbv - hann.peakDbv) < 1.0);
    CHECK(std::string(spectrumWindowName(SpectrumWindow::Blackman)) == "Blackman");

    SpectrumResult averaged = hann;
    CHECK(averageSpectrum(averaged, hann, 0.5));
    CHECK(averaged.valid && averaged.fftSize == hann.fftSize);
    CHECK_NEAR(averaged.peakFrequency, 1000.0, 5.0);
    CHECK_NEAR(averaged.peakDbv, hann.peakDbv, 0.05);
    SpectrumResult incompatible = hamming;
    CHECK(!averageSpectrum(incompatible, hann, 0.5));

    // Non-power-of-two visible slice stays valid with all/most samples used.
    Channel nonPow2;
    nonPow2.samples.resize(1000);
    constexpr double kPi2 = 3.14159265358979323846;
    for (size_t i = 0; i < nonPow2.samples.size(); ++i) {
        nonPow2.samples[i] =
            static_cast<float>(std::sin(2.0 * kPi2 * 125.0 * static_cast<double>(i) / 8000.0));
    }
    SpectrumResult nonPow = computeSpectrum(nonPow2, 8000.0, 0.0, 999.0 / 8000.0, 8192,
                                            SpectrumWindow::Hann);
    CHECK(nonPow.valid);
    CHECK(nonPow.fftSize >= 512u);
    CHECK(nonPow.usedSamples >= 512u);
    CHECK_NEAR(nonPow.peakFrequency, 125.0, 4.0);
}

void testTriggerAndCouplingCommands() {
    using namespace sv::dscope;
    CHECK(makeCouplingCommand(0, false) == 0x0F00ULL);
    CHECK(makeCouplingCommand(0, true) == 0x0E00ULL);
    CHECK(makeCouplingCommand(1, false) == 0x0F80ULL);
    CHECK(makeCouplingCommand(1, true) == 0x0E80ULL);
    CHECK(makeCouplingCommand(0, false, true, true) == 0x1700ULL);
    CHECK(makeCouplingCommand(0, true, true, true) == 0x1600ULL);
    CHECK(makeCouplingCommand(1, false, true, true) == 0x1780ULL);
    CHECK(makeCouplingCommand(0, false, true, false) == 0x1B00ULL);
    CHECK(makeCouplingCommand(1, true, true, false) == 0x1A80ULL);
    CHECK(computeSampleDivider(200'000'000, 100'000'000, 1) == 2u);
    CHECK(computeSampleDivider(200'000'000, 200'000'000, 1) == 1u);
    CHECK_NEAR(combCompensateForOffset(128, 22, 1), 0.0, 1e-12);
    CHECK_NEAR(combCompensateForOffset(180, 22, 2), 0.0, 1e-12);
    CHECK(combCompensateForOffset(180, 22, 1) > 0.0);
    CHECK(combCompensateForOffset(60, 22, 1) < 0.0);

    CHECK(triggerCodeForVoltage(0.0, 1000) == 128u);
    CHECK(triggerCodeForVoltage(1.5, 1000) == 93u);
    CHECK(triggerCodeForVoltage(-1.5, 1000) == 163u);
    CHECK(triggerCodeForVoltage(100.0, 1000) == 0u);
    CHECK(triggerCodeForVoltage(-100.0, 1000) == 255u);

    CHECK(makeTriggerSourceCommand(1, 0) == (0x30ULL + (1ULL << 8)));
    CHECK(makeTriggerSourceCommand(2, 1) == (0x30ULL + (0x12ULL << 8)));
    CHECK(makeTriggerValueCommand(93, 93) == (0x38ULL + (93ULL << 8) + (93ULL << 16)));
    CHECK(makeTriggerSlopeCommand(false) == 0x28ULL);
    CHECK(makeTriggerSlopeCommand(true) == (0x28ULL + (1ULL << 8)));
    CHECK(makeTriggerPositionCommand(4096) == (0x20ULL + (4096ULL << 8)));
    CHECK(makeTriggerMarginCommand(8) == (0x40ULL + (8ULL << 8)));
    CHECK(makeTriggerHoldoffCommand(0) == 0x58ULL);
    CHECK(makeTriggerHoldoffCommand(10'000) == (0x58ULL + (10'000ULL << 8)));
    CHECK(triggerHoldoffTicksForNs(0) == 0u);
    CHECK(triggerHoldoffTicksForNs(100'000) == 10'000u); // 100 us UI step
    CHECK(triggerHoldoffTicksForNs(5'000'000) == 500'000u);
    CHECK(computeTriggerHpos(50, 2, 8192) == 4096u);
    CHECK(computeTriggerHpos(25, 2, 8192) == 2048u);
    CHECK(computeTriggerHpos(1, 2, 8192) == 81u);
    CHECK(computeTriggerHpos(99, 2, 8192) == 8110u);
    // Hardware cycle period conversion must return seconds (not nanoseconds):
    // 249708 samples / 10 cycles at 25 MSa/s dual = ~0.9988 ms = ~1 kHz.
    CHECK_NEAR(hardwareCyclePeriodSeconds(249708, 10, 2, 25'000'000.0), 0.000998832, 1e-12);
    CHECK_NEAR(hardwareCyclePeriodSeconds(7989, 8, 2, 1'000'000.0), 0.000998625, 1e-12);
    CHECK_NEAR(1.0 / hardwareCyclePeriodSeconds(249708, 10, 2, 25'000'000.0), 1001.1695,
               0.01);
    CHECK(hardwareCyclePeriodSeconds(100, 0, 2, 25'000'000.0) == 0.0);
    CHECK(hardwareCyclePeriodSeconds(100, 2, 0, 25'000'000.0) == 0.0);
}

} // namespace

int main() {
    testGeometry();
    testViewportMapping();
    testMeasurements();
    testTraceDecimation();
    testRisingEdgeTraceOrdering();
    testDenseEnvelopeNoMissingColumns();
    testMinMaxTreeQueries();
    testMathAndSpectrum();
    testTriggerAndCouplingCommands();
    testDscopeProtocol();

    if (g_failures == 0) {
        std::printf("All SmoothView tests passed.\n");
        return 0;
    }
    std::fprintf(stderr, "%d test(s) failed.\n", g_failures);
    return 1;
}
