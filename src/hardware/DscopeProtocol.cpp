#include "smoothview/hardware/DscopeProtocol.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

namespace sv::dscope {
namespace {

uint16_t readLe16(const uint8_t* p) {
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) |
                                 (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t readLe32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

} // namespace

uint32_t vgainForVdiv(uint16_t vdivMv) {
    for (const VgaEntry& entry : kU2P20VgaTable) {
        if (entry.vdivMv == vdivMv) {
            return entry.vgain;
        }
    }
    return 0;
}

float voltageScaleVoltsPerCount(uint16_t vdivMv, uint16_t vFactor) {
    return static_cast<float>(static_cast<double>(vdivMv) * static_cast<double>(vFactor) * 10.0 /
                              static_cast<double>(kRefMax - kRefMin) / 1000.0);
}

uint32_t computeSampleDivider(uint64_t maxSamplerateHz, uint64_t sampleRateHz, int channels) {
    if (sampleRateHz == 0 || channels <= 0) {
        return 0;
    }
    const uint64_t denominator = sampleRateHz * static_cast<uint64_t>(channels);
    return static_cast<uint32_t>((maxSamplerateHz + denominator - 1) / denominator);
}

uint64_t computeOffsetLow(uint16_t offset, uint16_t vposTrans, uint16_t preoff,
                          double combCompensate) {
    const double pwm = (static_cast<double>(offset) + combCompensate) /
                       static_cast<double>(kOffsetMax) * static_cast<double>(vposTrans);
    return static_cast<uint64_t>(pwm) + preoff;
}

uint64_t makeOffsetCommand(int channel, uint16_t offset, uint16_t vposTrans, uint16_t preoff,
                           double combCompensate) {
    const uint64_t dsoOffset =
        (static_cast<uint64_t>(offset) << 32) + computeOffsetLow(offset, vposTrans, preoff, combCompensate);
    return 0x10ULL + (static_cast<uint64_t>(channel) << 7) + (dsoOffset << 8);
}

uint64_t makeCouplingCommand(int channel, bool acCoupling, bool singleChannel,
                             bool activeChannel0) {
    uint64_t base = 0x0E00ULL;
    if (singleChannel) {
        base = activeChannel0 ? 0x1600ULL : 0x1A00ULL;
    }
    return base + (static_cast<uint64_t>(channel) << 7) + (acCoupling ? 0ULL : 0x100ULL);
}

double combCompensateForOffset(uint16_t offset, int8_t combComp, int enabledChannels) {
    if (combComp == 0 || enabledChannels != 1) {
        return 0.0;
    }
    const double combOff =
        2.0 / (std::pow(10.0, 24.0 * static_cast<double>(combComp) / 20.0 / 4096.0) - 1.0);
    if (!(std::fabs(combOff) > 1e-12)) {
        return 0.0;
    }
    return (static_cast<double>(offset) - 128.0) / combOff;
}

uint8_t triggerCodeForVoltage(double levelVolts, uint16_t vdivMv, uint16_t zeroCode,
                              uint16_t vFactor) {
    const double scale = static_cast<double>(voltageScaleVoltsPerCount(vdivMv, vFactor));
    if (!(scale > 0.0)) {
        return zeroCode & 0xFFu;
    }
    const double raw = static_cast<double>(zeroCode) - levelVolts / scale;
    const long code = std::lround(raw);
    return static_cast<uint8_t>(std::clamp<long>(code, 0, 255));
}

uint64_t makeTriggerSourceCommand(uint8_t sourceLowNibble, uint8_t channelHighNibble) {
    const uint8_t value = static_cast<uint8_t>(((channelHighNibble & 0x0Fu) << 4) |
                                               (sourceLowNibble & 0x0Fu));
    return 0x30ULL + (static_cast<uint64_t>(value) << 8);
}

uint64_t makeTriggerValueCommand(uint8_t ch0Value, uint8_t ch1Value) {
    return 0x38ULL + (static_cast<uint64_t>(ch0Value) << 8) +
           (static_cast<uint64_t>(ch1Value) << 16);
}

uint64_t makeTriggerSlopeCommand(bool falling) {
    return 0x28ULL + (static_cast<uint64_t>(falling ? 1 : 0) << 8);
}

uint64_t makeTriggerPositionCommand(uint32_t triggerHpos) {
    return 0x20ULL + (static_cast<uint64_t>(triggerHpos) << 8);
}

uint64_t makeTriggerMarginCommand(uint8_t margin) {
    return 0x40ULL + (static_cast<uint64_t>(margin & 0x0Fu) << 8);
}

uint64_t makeTriggerHoldoffCommand(uint64_t holdoffTicks) {
    return 0x58ULL + (holdoffTicks << 8);
}

uint32_t computeTriggerHpos(int positionPercent, int channels, uint64_t limitSamples) {
    const int pct = std::clamp(positionPercent, 1, 99);
    return static_cast<uint32_t>(static_cast<double>(pct) * channels *
                                 static_cast<double>(limitSamples) / 200.0);
}

double hardwareCyclePeriodSeconds(uint32_t cycleTotalSamples, uint32_t cycleCount,
                                  int enabledChannels, double sampleRateHz) {
    if (cycleCount == 0 || enabledChannels <= 0 || !(sampleRateHz > 0.0)) {
        return 0.0;
    }
    // DSView: tfactor = (2 / enabled_channels) * 1e9 / samplerate (ns/sample).
    const double tfactor =
        (2.0 / static_cast<double>(enabledChannels)) * 1'000'000'000.0 / sampleRateHz;
    const double periodNs =
        (static_cast<double>(cycleTotalSamples) / static_cast<double>(cycleCount)) * tfactor;
    return periodNs * 1e-9;
}

std::string resolveBitstreamPath(const std::string& explicitPath,
                                 const std::string& executablePath) {
    namespace fs = std::filesystem;
    std::error_code ec;
    auto isFile = [&](const std::string& path) {
        if (path.empty()) {
            return false;
        }
        std::error_code existsError;
        return fs::is_regular_file(path, existsError);
    };
    if (!explicitPath.empty()) {
        // Preserve an explicit path even if missing so the caller can report
        // the exact file the user requested.
        return explicitPath;
    }

    std::vector<std::string> candidates;
    if (const char* envPath = std::getenv("SMOOTHVIEW_BITSTREAM")) {
        if (envPath[0] != '\0') {
            candidates.emplace_back(envPath);
        }
    }

    auto addExecutableDir = [&](const fs::path& exe) {
        if (exe.empty()) {
            return;
        }
        const fs::path dir = exe.parent_path();
        if (dir.empty()) {
            return;
        }
        candidates.push_back((dir / "firmware" / "DSCopeU2P20.bin").string());
        candidates.push_back((dir / ".." / "firmware" / "DSCopeU2P20.bin").string());
        candidates.push_back(
            (dir / ".." / "share" / "smoothview" / "firmware" / "DSCopeU2P20.bin").string());
    };
    if (!executablePath.empty()) {
        addExecutableDir(fs::absolute(executablePath, ec));
    }
#ifdef __linux__
    {
        std::error_code linkError;
        const fs::path self = fs::read_symlink("/proc/self/exe", linkError);
        if (!linkError) {
            addExecutableDir(self);
        }
    }
#endif
    const fs::path cwd = fs::current_path(ec);
    if (!ec) {
        candidates.push_back((cwd / "firmware" / "DSCopeU2P20.bin").string());
        candidates.push_back((cwd / "res" / "DSCopeU2P20.bin").string());
    }
#ifdef SMOOTHVIEW_BUNDLED_BITSTREAM
    candidates.emplace_back(SMOOTHVIEW_BUNDLED_BITSTREAM);
#endif
    for (const std::string& candidate : candidates) {
        if (isFile(candidate)) {
            return candidate;
        }
    }
    return {};
}

size_t metadataByteOffset(uint64_t actualSamples, int enabledChannels) {
    const int channelModeNum = 2; // DSL_DSO200x2 / DSL_DSO1000x2: two physical channels
    const int groups = std::max(1, channelModeNum / std::max(1, enabledChannels));
    return static_cast<size_t>(2ULL * (actualSamples / static_cast<uint64_t>(groups)));
}

DsoMetadata parseMetadata(const uint8_t* buffer, size_t length, uint64_t actualSamples,
                          int enabledChannels) {
    DsoMetadata metadata;
    if (!buffer || (enabledChannels != 1 && enabledChannels != 2)) {
        return metadata;
    }
    const size_t base = metadataByteOffset(actualSamples, enabledChannels);
    // The status block carries measurement slots for both physical channels
    // even when only one channel is captured.
    const size_t required = base + 170u;
    if (length < required) {
        return metadata;
    }

    const uint8_t* m = buffer + base;
    metadata.packetId = readLe16(m);
    const uint32_t vlenField = readLe32(m + 4);
    const uint32_t dividerField = readLe32(m + 8);
    metadata.vlen = vlenField & 0x0FFFFFFFu;
    metadata.measureValid = (vlenField & 0x40000000u) != 0;
    metadata.streamMode = (vlenField & 0x80000000u) != 0;
    metadata.sampleDivider = dividerField & 0x00FFFFFFu;
    metadata.triggerFlag = (dividerField & 0x40000000u) != 0;
    metadata.dividerToggle = (dividerField & 0x80000000u) != 0;
    metadata.triggerChannel = static_cast<uint8_t>((m[11] & 0x38u) >> 3);
    metadata.triggerOffset = static_cast<uint8_t>(m[11] & 0x07u);
    metadata.ch0Max = m[66];
    metadata.ch0Min = m[67];
    metadata.hwOffset0 = m[102];
    metadata.ch1Max = m[130];
    metadata.ch1Min = m[131];
    metadata.hwOffset1 = m[166];

    auto readU32 = [&](size_t offset) -> uint32_t {
        if (base + offset + 4u > length) {
            return 0;
        }
        return readLe32(m + offset);
    };
    auto readU64 = [&](size_t offset) -> uint64_t {
        if (base + offset + 8u > length) {
            return 0;
        }
        return static_cast<uint64_t>(m[offset]) |
               (static_cast<uint64_t>(m[offset + 1]) << 8) |
               (static_cast<uint64_t>(m[offset + 2]) << 16) |
               (static_cast<uint64_t>(m[offset + 3]) << 24) |
               (static_cast<uint64_t>(m[offset + 4]) << 32) |
               (static_cast<uint64_t>(m[offset + 5]) << 40) |
               (static_cast<uint64_t>(m[offset + 6]) << 48) |
               (static_cast<uint64_t>(m[offset + 7]) << 56);
    };
    for (int ch = 0; ch < 2; ++ch) {
        const size_t c = static_cast<size_t>(ch * 64);
        DsoMetadata::ChannelMeasure& measure = metadata.channel[ch];
        measure.maxRaw = m[c + 66];
        measure.minRaw = m[c + 67];
        measure.cycleCount = readU32(c + 68);
        measure.cycleTotalSamples = readU32(c + 72);
        measure.cyclePulseSamples = readU32(c + 76);
        measure.cycleLowSamples = readU32(c + 80);
        const uint32_t levelFlags = readU32(c + 84);
        measure.levelValid = (levelFlags & 0x00008000u) != 0;
        measure.pulseLevel = (levelFlags & 0x00004000u) != 0;
        measure.highLevel = m[c + 86];
        measure.lowLevel = m[c + 87];
        measure.riseSamples = readU32(c + 88);
        measure.fallSamples = readU32(c + 92);
        measure.accSquare = readU64(c + 96) & 0x0000FFFFFFFFFFFFULL;
        // DSView sums the four accumulator slots in normal (non-zero-branch)
        // mode. Guard partial reads at the end of short packets.
        const uint32_t mean0 = readU32(c + 104);
        const uint32_t mean1 = readU32(c + 108);
        const uint32_t mean2 = readU32(c + 112);
        const uint32_t mean3 = readU32(c + 116);
        measure.accMean = mean0 + mean1 + mean2 + mean3;
    }

    metadata.valid = metadata.packetId == kDsoPacketId && metadata.vlen != 0;
    return metadata;
}

uint64_t decodedSampleCount(const DsoMetadata& metadata, uint64_t limitSamples, int enabledChannels) {
    if (!metadata.valid || (enabledChannels != 1 && enabledChannels != 2)) {
        return 0;
    }
    const uint64_t fromPacket =
        static_cast<uint64_t>(2) * metadata.vlen / static_cast<uint64_t>(enabledChannels);
    return std::min(fromPacket, limitSamples);
}

} // namespace sv::dscope
