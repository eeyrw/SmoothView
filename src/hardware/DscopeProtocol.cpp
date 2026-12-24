#include "smoothview/hardware/DscopeProtocol.hpp"

#include <algorithm>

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
    const size_t required = base + (enabledChannels == 2 ? 170u : 120u);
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
    if (enabledChannels == 2) {
        metadata.ch1Max = m[130];
        metadata.ch1Min = m[131];
        metadata.hwOffset1 = m[166];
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
