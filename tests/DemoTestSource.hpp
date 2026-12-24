#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "smoothview/waveform/CaptureSource.hpp"

namespace sv::test {

/// Test-only deterministic capture source used by the headless UI tests.
/// It is intentionally compiled only into smoothview_ui_tests, never into the
/// SmoothView application.
class DemoTestSource final : public CaptureSource {
public:
    DemoTestSource();

    std::string name() const override { return "Demo test source"; }
    std::shared_ptr<Capture> initialCapture() const;
    std::shared_ptr<Capture> acquire(const CaptureRequest& /*request*/,
                                     std::string* error) override;

    int acquireCount() const { return acquireCount_; }

private:
    std::shared_ptr<const Capture> frame(size_t index) const;

    const std::vector<std::shared_ptr<Capture>>* frames_ = nullptr;
    size_t index_ = 0;
    int acquireCount_ = 0;
};

} // namespace sv::test
