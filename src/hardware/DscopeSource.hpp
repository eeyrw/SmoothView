#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "smoothview/waveform/CaptureSource.hpp"

namespace sv {

struct DscopeConfig {
    std::string bitstreamPath;
    uint64_t sampleRateHz = 1'000'000;
    uint64_t samplesPerChannel = 8192;
    uint16_t vdivMv = 1000;
    uint16_t offset = 128;
};

/// DSCope U2P20 acquisition source (USB 2.0, dual channel, 8-bit DSO mode).
///
/// The device is opened and configured once by open(); acquire() performs
/// STOP -> configure -> ARM -> START -> bulk IN and converts raw 8-bit samples
/// to volts with the DSView-derived scale. EEPROM calibration / automatic zero
/// tuning are not applied yet, so absolute accuracy is experimental.
class DscopeSource final : public CaptureSource {
public:
    explicit DscopeSource(DscopeConfig config);
    ~DscopeSource() override;

    DscopeSource(const DscopeSource&) = delete;
    DscopeSource& operator=(const DscopeSource&) = delete;

    /// Opens 2a0e:0027, validates firmware, programs the FPGA if needed and
    /// checks the HDL version. Returns false with a message on failure.
    bool open(std::string* error);

    std::string name() const override { return "DSCope U2P20"; }
    std::shared_ptr<Capture> acquire(const CaptureRequest& request,
                                     std::string* error) override;
    CaptureFailure lastFailure() const override { return lastFailure_; }

private:
    struct Impl;
    DscopeConfig config_;
    std::unique_ptr<Impl> impl_;
    bool opened_ = false;
    CaptureFailure lastFailure_ = CaptureFailure::None;
};

} // namespace sv
