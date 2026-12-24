#pragma once

#include <memory>
#include <string>

#include "smoothview/waveform/Waveform.hpp"

namespace sv {

/// A source that can produce complete captures on demand.
///
/// The UI is agnostic to where captures come from: the built-in demo ring is
/// handled directly by App, while hardware sources (for example DSCope over
/// USB) implement this interface and are injected through AppOptions.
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
