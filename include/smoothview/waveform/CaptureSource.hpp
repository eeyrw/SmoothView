#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "smoothview/waveform/Waveform.hpp"

namespace sv {

enum class TriggerSource : uint8_t {
    Auto = 0,       // free-running / auto trigger
    Ch0 = 1,        // rising/falling edge on channel 0
    Ch1 = 2,        // rising/falling edge on channel 1
    Ch0AndCh1 = 3,  // both channels must satisfy the condition
    Ch0OrCh1 = 4,   // either channel satisfies the condition
};

/// Far-edge trigger sources need their referenced channels enabled; selecting
/// a trigger on a disabled channel makes the hardware wait forever.
inline bool triggerSourceMatchesChannels(TriggerSource source, uint8_t channelMask) {
    switch (source) {
    case TriggerSource::Auto: return true;
    case TriggerSource::Ch0: return (channelMask & 0x01u) != 0;
    case TriggerSource::Ch1: return (channelMask & 0x02u) != 0;
    case TriggerSource::Ch0AndCh1:
    case TriggerSource::Ch0OrCh1:
        return (channelMask & 0x03u) == 0x03u;
    default: return false;
    }
}

struct ChannelSettings {
    bool acCoupling = false; // false = DC, true = AC
    /// Hardware vertical scale for this channel. 0 means "use CaptureRequest::vdivMv".
    uint16_t vdivMv = 0;
    /// Hardware front-end offset code; 128 centres zero. Kept per channel so
    /// auto-range can centre each signal in the ADC window independently.
    uint16_t offsetCode = 128;
};

struct TriggerSettings {
    TriggerSource source = TriggerSource::Auto;
    bool falling = false;
    double levelVolts = 1.5;
    int positionPercent = 50; // horizontal trigger position, 1..99 %
    uint8_t margin = 8;       // noise sensitivity 0..15
    uint64_t holdoffNs = 0;   // nanoseconds (converted to 10 ns DSO ticks)
    /// Physical channel selected for free-running AUTO trigger (high nibble
    /// of the hardware trigger-source command, matching DSView's
    /// SR_CONF_TRIGGER_CHANNEL).
    uint8_t autoChannel = 0;
};

struct CaptureRequest {
    uint16_t vdivMv = 1000;
    uint64_t sampleRateHz = 1'000'000;
    uint64_t samplesPerChannel = 8192;
    /// Hardware channel mask: bit0 = CH0, bit1 = CH1. 0x03 is dual channel;
    /// 0x01 / 0x02 selects single-channel mode with 2 Mpts record memory.
    uint8_t channelMask = 0x03;
    ChannelSettings channels[2];
    TriggerSettings trigger;
};

/// Vertical scales exposed by the DSCope U2P20 analog front end.
inline constexpr uint16_t kCaptureVdivChoicesMv[] = {10,   20,   50,   100,
                                                    200,  500,  1000, 2000};
/// Sample rates that divide the U2P20 200 MHz timebase cleanly for two channels.
inline constexpr uint64_t kCaptureSampleRateChoicesHz[] = {
    10'000,   20'000,   50'000,    100'000,  200'000,  500'000,  1'000'000,
    2'000'000, 4'000'000, 5'000'000, 10'000'000, 20'000'000, 25'000'000,
    50'000'000, 100'000'000, 200'000'000};
/// Maximum record length per channel in two-channel DSO mode (2 Mpts shared).
inline constexpr uint64_t kCaptureMaxSamplesPerChannel = 1'000'000;
/// Maximum record length in single-channel mode (full 2 Mpts memory).
inline constexpr uint64_t kCaptureSingleMaxSamplesPerChannel = 2'000'000;
/// The U2P20 single-buffer capture path returns a complete record only for
/// windows up to roughly 130–140 ms; longer records switch to streaming
/// snapshots (or an empty timeout packet). Keep smart-timebase windows within
/// a safe single-capture limit.
inline constexpr double kCaptureMaxSnapshotDurationSeconds = 0.12;

/// Reason for the most recent failed acquire(). TriggerTimeout is a normal
/// waiting state (no edge crossed the configured level yet) rather than a
/// hardware fault.
enum class CaptureFailure : uint8_t {
    None = 0,
    General,
    TriggerTimeout,
};

/// A source that can produce complete captures on demand.
///
/// The UI is agnostic to where captures come from: DSCope USB implements this
/// interface in production, while smoothview_ui_tests injects deterministic
/// test-only sources. SmoothView itself contains no simulated signal source.
class CaptureSource {
public:
    virtual ~CaptureSource() = default;

    virtual std::string name() const = 0;

    /// Performs one blocking acquisition using the supplied settings. Returns
    /// nullptr and fills `error` when the device could not deliver a valid
    /// capture. May be called repeatedly (live run, single shot, retry).
    /// After nullptr, lastFailure() classifies the failure so callers can
    /// distinguish a normal wait for a trigger edge from a hardware error.
    virtual std::shared_ptr<Capture> acquire(const CaptureRequest& request,
                                             std::string* error) = 0;

    /// Classification of the last failed acquire() on the calling thread.
    virtual CaptureFailure lastFailure() const { return CaptureFailure::None; }
};

} // namespace sv
