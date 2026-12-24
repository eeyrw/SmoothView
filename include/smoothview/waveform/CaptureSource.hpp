#pragma once

#include <memory>
#include <string>

#include "smoothview/waveform/Waveform.hpp"

namespace sv {

/// A source that can produce complete captures on demand.
///
/// The UI is agnostic to where captures come from: DSCope USB implements this
/// interface in production, while smoothview_ui_tests injects deterministic
/// test-only sources. SmoothView itself contains no simulated signal source.
class CaptureSource {
public:
    virtual ~CaptureSource() = default;

    virtual std::string name() const = 0;

    /// Performs one blocking acquisition. Returns nullptr and fills `error`
    /// when the device could not deliver a valid capture. May be called
    /// repeatedly (live run, single shot).
    virtual std::shared_ptr<Capture> acquire(std::string* error) = 0;
};

} // namespace sv
