#include "DemoTestSource.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace sv::test {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 2.0 * kPi;
constexpr double kSampleRate = 25'000'000.0;
constexpr size_t kSampleCount = 250'000; // 10 ms at 25 MSa/s
constexpr int kFrameCount = 6;

class Noise {
public:
    explicit Noise(uint32_t seed) : state_(seed ? seed : 0x9E3779B9u) {}

    double next() {
        state_ ^= state_ << 13;
        state_ ^= state_ >> 17;
        state_ ^= state_ << 5;
        return static_cast<double>(state_ & 0xFFFFFFu) / static_cast<double>(0x7FFFFFu) - 1.0;
    }

private:
    uint32_t state_;
};

double smoothWindow(double x) {
    const double t = std::clamp(x, 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

double sineSignal(double t, Noise& noise) {
    const double w = kTwoPi * 1200.0 * t;
    return 0.86 * std::sin(w) + 0.085 * std::sin(3.0 * w + 0.35) +
           0.032 * std::sin(5.0 * w - 0.7) + 0.014 * std::sin(7.0 * w + 1.1) +
           0.010 * noise.next();
}

double squareSignal(double t, Noise& noise) {
    const double w = kTwoPi * 750.0 * t + 0.22;
    double sum = 0.0;
    for (int harmonic = 1; harmonic <= 11; harmonic += 2) {
        sum += std::sin(static_cast<double>(harmonic) * w) / static_cast<double>(harmonic);
    }
    return 0.720 * (4.0 / kPi) * sum + 0.008 * noise.next();
}

double triangleSignal(double t, Noise& noise) {
    const double f = 330.0;
    double phase = std::fmod(f * t + 0.125, 1.0);
    if (phase < 0.0) {
        phase += 1.0;
    }
    const double triangle = 1.0 - 4.0 * std::abs(phase - 0.5);
    const double rounded = triangle + 0.035 * std::sin(6.0 * kPi * f * t);
    return 0.520 * rounded + 0.008 * noise.next();
}

double burstSignal(double t, Noise& noise) {
    const double fps = 11200.0;
    const double burstPeriod = 0.00320;
    const double burstLength = 0.00122;
    double p = std::fmod(t + 0.00018, burstPeriod);
    if (p < 0.0) {
        p += burstPeriod;
    }
    double gate = 0.0;
    if (p < burstLength) {
        const double attack = smoothWindow(p / 0.00006);
        const double release = smoothWindow((burstLength - p) / 0.00012);
        gate = attack * release;
    }
    const double envelope = 0.90 + 0.10 * std::sin(kTwoPi * 420.0 * t);
    double value = gate * 0.500 * envelope * std::sin(kTwoPi * fps * t);
    value += 0.010 * noise.next() + 0.006 * std::sin(kTwoPi * 190.0 * t);

    const double glitchPeriod = 0.00410;
    double g = std::fmod(t + 0.00052, glitchPeriod);
    if (g < 0.0) {
        g += glitchPeriod;
    }
    if (g < 0.00110) {
        value += 0.560 * std::exp(-g / 0.00020) * std::sin(kTwoPi * 36000.0 * g);
    }
    return value;
}

std::shared_ptr<Capture> generateFrame(uint64_t index) {
    auto capture = std::make_shared<Capture>();
    capture->id = 1000 + index;
    capture->sourceName = "Demo test source";
    capture->sampleRate = kSampleRate;

    const double phase = static_cast<double>(index) * 0.00055;
    struct ChannelSpec {
        const char* name;
        const char* subtitle;
        Color color;
        double offset;
    };
    const ChannelSpec specs[4] = {
        {"CH1", "Sine \xC2\xB7 1.20 kHz", Color::fromHex(0x4DD9FF), 2.82},
        {"CH2", "Square \xC2\xB7 750 Hz", Color::fromHex(0xFFB454), 0.94},
        {"CH3", "Triangle \xC2\xB7 330 Hz", Color::fromHex(0xFF6FA8), -0.94},
        {"CH4", "Burst \xC2\xB7 11.2 kHz", Color::fromHex(0x7BE495), -2.82},
    };

    capture->channels.resize(4);
    for (size_t ch = 0; ch < 4; ++ch) {
        Channel& channel = capture->channels[ch];
        channel.name = specs[ch].name;
        channel.subtitle = specs[ch].subtitle;
        channel.color = specs[ch].color;
        channel.offset = specs[ch].offset;
        channel.enabled = true;
        channel.samples.resize(kSampleCount);

        Noise noise(0xA341316Cu + static_cast<uint32_t>(ch * 977 + index * 131));
        for (size_t i = 0; i < kSampleCount; ++i) {
            const double t = phase + static_cast<double>(i) / kSampleRate;
            double value = 0.0;
            switch (ch) {
            case 0: value = sineSignal(t, noise); break;
            case 1: value = squareSignal(t, noise); break;
            case 2: value = triangleSignal(t, noise); break;
            default: value = burstSignal(t, noise); break;
            }
            channel.samples[i] = static_cast<float>(value);
        }
    }
    return capture;
}

const std::vector<std::shared_ptr<Capture>>& demoFrames() {
    static const std::vector<std::shared_ptr<Capture>> frames = [] {
        std::vector<std::shared_ptr<Capture>> result;
        result.reserve(kFrameCount);
        for (int i = 0; i < kFrameCount; ++i) {
            result.push_back(generateFrame(static_cast<uint64_t>(i)));
        }
        return result;
    }();
    return frames;
}

} // namespace

DemoTestSource::DemoTestSource() : frames_(&demoFrames()) {}

std::shared_ptr<const Capture> DemoTestSource::frame(size_t index) const {
    return (*frames_)[index % frames_->size()];
}

std::shared_ptr<Capture> DemoTestSource::initialCapture() const {
    return std::make_shared<Capture>(*frame(0));
}

std::shared_ptr<Capture> DemoTestSource::acquire(const CaptureRequest& /*request*/,
                                                 std::string* /*error*/) {
    index_ = (index_ + 1) % frames_->size();
    ++acquireCount_;
    return std::make_shared<Capture>(*frame(index_));
}

} // namespace sv::test
