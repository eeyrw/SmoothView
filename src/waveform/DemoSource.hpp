#pragma once

#include <memory>
#include <vector>

#include "smoothview/waveform/Waveform.hpp"

namespace sv::demo {

inline constexpr double kSampleRate = 25'000'000.0;
inline constexpr size_t kSampleCount = 250'000; // 10 ms at 25 MSa/s
inline constexpr int kFrameCount = 6;

/// Generates a small ring of realistic demo captures. Cycling through the ring
/// gives the UI a live acquisition without allocating or recomputing samples
/// during interaction.
std::vector<std::shared_ptr<Capture>> makeDemoFrames();

} // namespace sv::demo
