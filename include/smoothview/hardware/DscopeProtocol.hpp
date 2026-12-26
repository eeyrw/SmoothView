#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace sv::dscope {

// USB identity and endpoints (DSCope U2P20 / generic DSCope family)
inline constexpr uint16_t kVendorId = 0x2A0E;
inline constexpr uint16_t kU2P20ProductId = 0x0027;
inline constexpr uint8_t kBulkOutEndpoint = 0x02;
inline constexpr uint8_t kBulkInEndpoint = 0x86;

// EP0 vendor requests
inline constexpr uint8_t kRequestCtlWrite = 0xB0;
inline constexpr uint8_t kRequestCtlReadPrepare = 0xB1;
inline constexpr uint8_t kRequestCtlRead = 0xB2;

enum class CtlDest : uint8_t {
    FwVersion = 0,
    RevIdVersion = 1,
    HwStatus = 2,
    ProgB = 3,
    Sys = 4,
    Led = 5,
    IntRdy = 6,
    WordWide = 7,
    Start = 8,
    Stop = 9,
    BulkWr = 10,
    Reg = 11,
    Nvm = 12,
    I2cDso = 13,
    I2cReg = 14,
    I2cStatus = 15,
    DsoEn0 = 16,
    DsoDc0 = 17,
    DsoAtt0 = 18,
    DsoEn1 = 19,
    DsoDc1 = 20,
    DsoAtt1 = 21,
    AwgWr = 22,
    I2cProbe = 23,
    I2cExt = 24,
};

// HW_STATUS bits
inline constexpr uint8_t kHwGpifDone = 1u << 7;
inline constexpr uint8_t kHwFpgaDone = 1u << 6;
inline constexpr uint8_t kHwFpgaInitB = 1u << 5;
inline constexpr uint8_t kHwSysOverflow = 1u << 4;
inline constexpr uint8_t kHwSysClr = 1u << 3;
inline constexpr uint8_t kHwSysEn = 1u << 2;
inline constexpr uint8_t kHwLedRed = 1u << 1;
inline constexpr uint8_t kHwLedGreen = 1u << 0;

inline constexpr uint8_t kWrProgB = 1u << 2;
inline constexpr uint8_t kWrIntRdy = 1u << 7;
inline constexpr uint8_t kWrWordWide = 1u << 0;

inline constexpr uint8_t kCh0Enable = 1u << 7;
inline constexpr uint8_t kCh1Enable = 1u << 5;

inline constexpr uint8_t kHdlVersionAddr = 0x04;
inline constexpr uint8_t kExpectedHdlVersion = 0x0E;
inline constexpr uint8_t kRequiredFirmwareMajor = 2;

inline constexpr uint32_t kTriggerCheckId = 0x55555555u;
inline constexpr uint16_t kDsoPacketId = 0xA500u;

// U2P20 analog front-end constants from the DSView profile/default tables.
inline constexpr uint16_t kRefMin = 10;
inline constexpr uint16_t kRefMax = 245;
inline constexpr uint16_t kDefaultVposTrans = 930;
inline constexpr uint16_t kDefaultPreoff = 60;
inline constexpr uint16_t kOffsetMax = 255;
inline constexpr uint16_t kDefaultOffset = 128;
inline constexpr uint16_t kDefaultTriggerValue = 128;

inline constexpr double kDsoModeMaxSampleRateHz = 200'000'000.0;
inline constexpr uint32_t kUsb2HeaderSize = 512;
inline constexpr uint32_t kUsb3HeaderSize = 1024;

#pragma pack(push, 1)
struct CtlHeader {
    uint8_t dest;
    uint16_t offset;
    uint8_t size;
};
static_assert(sizeof(CtlHeader) == 4);

struct CtlWriteCommand {
    CtlHeader header;
    uint8_t data[60];
};
#pragma pack(pop)
static_assert(sizeof(CtlWriteCommand) == 64);

struct TriggerPosition {
    uint32_t checkId;
    uint32_t realPos;
    uint32_t ramSaddr;
    uint32_t remainCntL;
    uint32_t remainCntH;
    uint32_t status;
};
static_assert(sizeof(TriggerPosition) == 24);

inline constexpr int kTriggerStages = 16;
inline constexpr int kMaxTriggerProbes = 32;

/// Layout must match libsigrok4DSL `struct DSL_setting` (372 bytes on the
/// reference platform). The FPGA receives it verbatim over bulk OUT.
struct DslSetting {
    uint32_t sync;

    uint16_t modeHeader;
    uint16_t mode;
    uint16_t dividerHeader;
    uint16_t divL;
    uint16_t divH;
    uint16_t countHeader;
    uint16_t cntL;
    uint16_t cntH;
    uint16_t trigPosHeader;
    uint16_t tposL;
    uint16_t tposH;
    uint16_t trigGlbHeader;
    uint16_t trigGlb;
    uint16_t dsoCountHeader;
    uint16_t dsoCntL;
    uint16_t dsoCntH;
    uint16_t chEnHeader;
    uint16_t chEnL;
    uint16_t chEnH;
    uint16_t fgainHeader;
    uint16_t fgain;

    uint16_t trigHeader;
    uint16_t trigMask0[kTriggerStages];
    uint16_t trigMask1[kTriggerStages];
    uint16_t trigValue0[kTriggerStages];
    uint16_t trigValue1[kTriggerStages];
    uint16_t trigEdge0[kTriggerStages];
    uint16_t trigEdge1[kTriggerStages];
    uint16_t trigLogic0[kTriggerStages];
    uint16_t trigLogic1[kTriggerStages];
    uint32_t trigCount[kTriggerStages];

    uint32_t endSync;
};
static_assert(sizeof(DslSetting) == 372, "DSL_setting layout mismatch");
static_assert(offsetof(DslSetting, trigHeader) == 46);
static_assert(offsetof(DslSetting, endSync) == 368);

/// Metadata / measurement block starting at
/// 2 * (actualSamples / (channelModeNum / enabledChannels)).
struct DsoMetadata {
    bool valid = false;
    uint16_t packetId = 0;
    uint32_t vlen = 0;
    uint32_t sampleDivider = 0;
    bool streamMode = false;
    bool measureValid = false;
    bool triggerFlag = false;
    bool dividerToggle = false;
    uint8_t triggerChannel = 0;
    uint8_t triggerOffset = 0;
    uint8_t hwOffset0 = 0;
    uint8_t hwOffset1 = 0;
    uint8_t ch0Min = 0;
    uint8_t ch0Max = 0;
    uint8_t ch1Min = 0;
    uint8_t ch1Max = 0;

    struct ChannelMeasure {
        uint8_t minRaw = 0;
        uint8_t maxRaw = 0;
        uint8_t highLevel = 0;
        uint8_t lowLevel = 0;
        bool levelValid = false;
        bool pulseLevel = false;
        uint32_t cycleCount = 0;
        uint32_t cycleTotalSamples = 0;
        uint32_t cyclePulseSamples = 0;
        uint32_t cycleLowSamples = 0;
        uint32_t riseSamples = 0;
        uint32_t fallSamples = 0;
        uint64_t accSquare = 0;
        uint32_t accMean = 0;
    };
    ChannelMeasure channel[2]{};
};

/// A non-AUTO capture with no qualifying trigger edge ends with a valid
/// trigger header reporting status bit0 clear and an empty DSO status block
/// (pkt=0xA500, vlen=0, matching sample divider). That is a retryable waiting
/// state, not a malformed packet or hardware fault.
inline bool isDsoNoTriggerResponse(const TriggerPosition& trigger,
                                   const DsoMetadata& metadata, uint32_t expectedDivider) {
    // Slow/long-record no-trigger packets can set trigger status bit0 while
    // still carrying triggerFlag in the status block, so accept either sign
    // once the packet structure, divider and empty length match.
    const bool noTriggerFlag = metadata.triggerFlag || (trigger.status & 0x01u) == 0;
    return trigger.checkId == kTriggerCheckId && noTriggerFlag &&
           metadata.packetId == kDsoPacketId && metadata.vlen == 0 &&
           metadata.sampleDivider == expectedDivider;
}

struct VgaEntry {
    uint16_t vdivMv;
    uint32_t vgain;
};

inline constexpr VgaEntry kU2P20VgaTable[] = {
    {10, 0x1C6C00}, {20, 0x19E000}, {50, 0x16A800},   {100, 0x142800},
    {200, 0x0C7F00}, {500, 0x094000}, {1000, 0x06CF00}, {2000, 0x044F00},
};

inline constexpr uint64_t alignUp(uint64_t value, uint64_t alignment) {
    return (value + alignment - 1) / alignment * alignment;
}

uint32_t vgainForVdiv(uint16_t vdivMv);
float voltageScaleVoltsPerCount(uint16_t vdivMv, uint16_t vFactor = 1);

/// ceil(maxSamplerate / sampleRate / channels), using integer arithmetic.
uint32_t computeSampleDivider(uint64_t maxSamplerateHz, uint64_t sampleRateHz, int channels);

/// Returns the low 48-bit field (pwm_off + preoff) placed in the offset command.
/// `offset` is an 8-bit-range code: pwm_off = offset / 255 * vposTrans.
uint64_t computeOffsetLow(uint16_t offset, uint16_t vposTrans = kDefaultVposTrans,
                          uint16_t preoff = kDefaultPreoff, double combCompensate = 0.0);

/// Full 64-bit DSO OFFSET command word (see protocol notes section 4.3).
uint64_t makeOffsetCommand(int channel, uint16_t offset, uint16_t vposTrans = kDefaultVposTrans,
                           uint16_t preoff = kDefaultPreoff, double combCompensate = 0.0);

/// DSO channel enable/coupling command. Dual channel uses base 0x0E00;
/// single-channel mode uses 0x1600 (CH0 path) or 0x1A00 (CH1 path).
/// DC sets bit 8, AC leaves it clear.
uint64_t makeCouplingCommand(int channel, bool acCoupling, bool singleChannel = false,
                             bool activeChannel0 = true);

/// Offset compensation used by the single-channel combined path.
double combCompensateForOffset(uint16_t offset, int8_t combComp, int enabledChannels);

/// Trigger value code for a voltage level relative to the configured zero code.
uint8_t triggerCodeForVoltage(double levelVolts, uint16_t vdivMv,
                              uint16_t zeroCode = kDefaultOffset, uint16_t vFactor = 1);

/// Encodes source low nibble (0 auto, 1 ch0, 2 ch1, 3 ch0&ch1, 4 ch0|ch1)
/// and optional auto-trigger channel high nibble.
uint64_t makeTriggerSourceCommand(uint8_t sourceLowNibble, uint8_t channelHighNibble = 0);
uint64_t makeTriggerValueCommand(uint8_t ch0Value, uint8_t ch1Value);
/// Hardware trigger holdoff command takes 10 ns ticks (DSView UI divides its
/// nanosecond value by 10 before calling SR_CONF_TRIGGER_HOLDOFF).
inline constexpr uint64_t triggerHoldoffUnitNs = 10;
inline constexpr uint64_t triggerHoldoffTicksForNs(uint64_t holdoffNs) {
    return (holdoffNs + triggerHoldoffUnitNs / 2) / triggerHoldoffUnitNs;
}

/// Converts FPGA cycle counters into SI seconds. DSView's intermediate
/// `tfactor` yields nanoseconds; callers here want seconds so Auto compares
/// directly with viewport spans and horizontal divisions in seconds.
double hardwareCyclePeriodSeconds(uint32_t cycleTotalSamples, uint32_t cycleCount,
                                  int enabledChannels, double sampleRateHz);

uint64_t makeTriggerSlopeCommand(bool falling);
uint64_t makeTriggerPositionCommand(uint32_t triggerHpos);
uint64_t makeTriggerMarginCommand(uint8_t margin);
/// `holdoff` is in 10 ns hardware ticks, not nanoseconds.
uint64_t makeTriggerHoldoffCommand(uint64_t holdoffTicks);
uint32_t computeTriggerHpos(int positionPercent, int channels, uint64_t limitSamples);

/// Locates the DSCope U2P20 FPGA bitstream. `explicitPath` has priority;
/// otherwise SMOOTHVIEW_BITSTREAM, bundled firmware next to the executable /
/// install prefix / current directory and finally the build-tree fallback are
/// searched. `executablePath` is usually argv[0] (optional).
std::string resolveBitstreamPath(const std::string& explicitPath = {},
                                 const std::string& executablePath = {});

/// Byte offset of the metadata block inside a DSO bulk-IN buffer.
size_t metadataByteOffset(uint64_t actualSamples, int enabledChannels);

/// Parses the metadata block. Returns valid=false when the buffer is too short
/// or does not start with the DSO packet id.
DsoMetadata parseMetadata(const uint8_t* buffer, size_t length, uint64_t actualSamples,
                          int enabledChannels);

/// Number of interleaved sample pairs available in this packet.
uint64_t decodedSampleCount(const DsoMetadata& metadata, uint64_t limitSamples, int enabledChannels);

} // namespace sv::dscope
