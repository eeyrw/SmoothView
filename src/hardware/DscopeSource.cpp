#include "hardware/DscopeSource.hpp"

#include <libusb-1.0/libusb.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include "smoothview/core/Types.hpp"
#include "smoothview/hardware/DscopeProtocol.hpp"

namespace sv {
namespace {

using namespace dscope;

constexpr int kChannels = 2;
constexpr int kFirmwareReadSize = 2;
constexpr int kHdlReadSize = 5;
constexpr size_t kZeroInfoSize = 30;
constexpr size_t kVgaInfoSize = 17;
constexpr uint16_t kZeroBaseAddr = 0x40;
constexpr uint16_t kZeroBigAddr = 0x20;
constexpr uint16_t kZeroBigBase = static_cast<uint16_t>(kZeroBigAddr << 8);
// The U2P20 AC-coupling network needs ~100 ms to remove the input DC bias.
// Capturing immediately after switching from DC leaves a ~+0.45 V transient,
// which makes the waveform sit above its 0 V reference. The front-end switch
// is reset by the DSO sync/arm path on every acquisition, so AC captures wait
// for the coupling network to settle before arming.
constexpr int kAcCouplingSettleMs = 150;

constexpr int kVdivCount = static_cast<int>(sizeof(kU2P20VgaTable) / sizeof(kU2P20VgaTable[0]));

struct FrontendConfig {
    uint16_t preoff = kDefaultPreoff;
    uint16_t vposTrans = kDefaultVposTrans;
    uint32_t vgain = 0;
    int8_t combComp = 22;
    bool fromEeprom = false;
};

struct ChannelCalibration {
    int8_t combDiffTop = 0;
    int8_t combDiffBottom = 0;
    uint16_t digiFineGain = 0;
    bool fromEeprom = false;
};

constexpr uint8_t kCombAddr = 0x68;
constexpr uint8_t kAdcCalAddr = 0x48;

int vdivIndex(uint16_t vdivMv) {
    for (int i = 0; i < kVdivCount; ++i) {
        if (kU2P20VgaTable[i].vdivMv == vdivMv) {
            return i;
        }
    }
    return -1;
}

constexpr uint16_t clampOffsetCode(uint16_t code) {
    return code < 10 ? 10 : (code > 245 ? 245 : code);
}

std::string formatVdiv(uint16_t vdivMv) {
    char text[32];
    if (vdivMv >= 1000) {
        std::snprintf(text, sizeof(text), "%.3f V/div",
                      static_cast<double>(vdivMv) / 1000.0);
    } else {
        std::snprintf(text, sizeof(text), "%u mV/div", vdivMv);
    }
    return text;
}

uint16_t readLe16(const uint8_t* p) {
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) |
                                 (static_cast<uint16_t>(p[1]) << 8));
}

bool sameTriggerSettings(const TriggerSettings& a, const TriggerSettings& b) {
    return a.source == b.source && a.falling == b.falling &&
           a.levelVolts == b.levelVolts && a.positionPercent == b.positionPercent &&
           a.margin == b.margin && a.holdoffNs == b.holdoffNs &&
           a.autoChannel == b.autoChannel;
}

bool sameRequest(const CaptureRequest& a, const CaptureRequest& b) {
    if (a.vdivMv != b.vdivMv || a.sampleRateHz != b.sampleRateHz ||
        a.samplesPerChannel != b.samplesPerChannel || a.channelMask != b.channelMask ||
        !sameTriggerSettings(a.trigger, b.trigger)) {
        return false;
    }
    for (int ch = 0; ch < 2; ++ch) {
        if (a.channels[ch].acCoupling != b.channels[ch].acCoupling ||
            a.channels[ch].vdivMv != b.channels[ch].vdivMv ||
            a.channels[ch].offsetCode != b.channels[ch].offsetCode) {
            return false;
        }
    }
    return true;
}

} // namespace

struct DscopeSource::Impl {
    libusb_context* context = nullptr;
    libusb_device_handle* handle = nullptr;
    DscopeConfig config;
    uint32_t divider = 0;
    uint64_t actualSamples = 0;
    uint64_t limitSamples = 0;
    size_t bufferSize = 0;
    double actualSampleRate = 0.0;
    uint8_t channelMask = 0x03;
    int enabledChannels = kChannels;
    uint16_t currentVdiv[kChannels] = {1000, 1000};
    uint16_t currentOffset[kChannels] = {kDefaultOffset, kDefaultOffset};
    uint32_t captureCounter = 2000;
    bool hasAppliedConfig = false;
    CaptureRequest appliedConfig{};
    bool acSettlingNeeded = false;
    uint32_t currentTriggerHpos = 0;
    uint8_t currentAutoChannel = 0;
    std::array<std::array<FrontendConfig, kVdivCount>, kChannels> frontend{};
    std::array<ChannelCalibration, kChannels> calibration{};

    ~Impl() { close(); }

    void close() {
        if (handle) {
            libusb_release_interface(handle, 0);
            libusb_close(handle);
            handle = nullptr;
        }
        if (context) {
            libusb_exit(context);
            context = nullptr;
        }
    }

    bool openDevice(std::string& error) {
        if (libusb_init(&context) < 0) {
            error = "libusb_init failed";
            return false;
        }
        handle = libusb_open_device_with_vid_pid(context, kVendorId, kU2P20ProductId);
        if (!handle) {
            error = "DSCope U2P20 (2a0e:0027) not found";
            return false;
        }
        libusb_set_auto_detach_kernel_driver(handle, 1);
        const int rc = libusb_claim_interface(handle, 0);
        if (rc < 0) {
            error = std::string("cannot claim USB interface: ") + libusb_error_name(rc) +
                    " (is DSView using the device?)";
            return false;
        }
        return true;
    }

    int ctlWrite(CtlDest dest, uint16_t offset, const void* data, uint8_t size) {
        CtlWriteCommand command{};
        command.header.dest = static_cast<uint8_t>(dest);
        command.header.offset = offset;
        command.header.size = size;
        if (data && size > 0) {
            std::memcpy(command.data, data, size);
        }
        return libusb_control_transfer(
            handle,
            static_cast<uint8_t>(static_cast<uint8_t>(LIBUSB_REQUEST_TYPE_VENDOR) |
                                 static_cast<uint8_t>(LIBUSB_ENDPOINT_OUT)),
            kRequestCtlWrite, 0, 0, reinterpret_cast<unsigned char*>(&command),
            static_cast<int>(size + sizeof(CtlHeader)), 3000);
    }

    int ctlRead(CtlDest dest, uint16_t offset, void* data, uint8_t size) {
        CtlHeader header{};
        header.dest = static_cast<uint8_t>(dest);
        header.offset = offset;
        header.size = size;
        int rc = libusb_control_transfer(
            handle,
            static_cast<uint8_t>(static_cast<uint8_t>(LIBUSB_REQUEST_TYPE_VENDOR) |
                                 static_cast<uint8_t>(LIBUSB_ENDPOINT_OUT)),
            kRequestCtlReadPrepare, 0, 0, reinterpret_cast<unsigned char*>(&header),
            static_cast<int>(sizeof(header)), 3000);
        if (rc < 0) {
            return rc;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return libusb_control_transfer(
            handle,
            static_cast<uint8_t>(static_cast<uint8_t>(LIBUSB_REQUEST_TYPE_VENDOR) |
                                 static_cast<uint8_t>(LIBUSB_ENDPOINT_IN)),
            kRequestCtlRead, 0, 0, static_cast<unsigned char*>(data), size, 3000);
    }

    bool writeByte(CtlDest dest, uint8_t value) { return ctlWrite(dest, 0, &value, 1) >= 0; }

    bool readByte(CtlDest dest, uint8_t& value) { return ctlRead(dest, 0, &value, 1) == 1; }

    bool dsoCommand(uint64_t command) {
        uint8_t payload[8];
        for (int i = 0; i < 8; ++i) {
            payload[i] = static_cast<uint8_t>(command >> (8 * i));
        }
        return ctlWrite(CtlDest::I2cDso, 0, payload, sizeof(payload)) >= 0;
    }

    bool pollHwBit(uint8_t bit, int timeoutMs, std::string& error) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        while (std::chrono::steady_clock::now() < deadline) {
            uint8_t status = 0;
            if (!readByte(CtlDest::HwStatus, status)) {
                error = "failed to read HW_STATUS while polling";
                return false;
            }
            if (status & bit) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        error = "timeout waiting for HW_STATUS bit " + std::to_string(bit);
        return false;
    }

    bool bulkOut(const void* data, int length, std::string& error, int timeoutMs = 3000) {
        int transferred = 0;
        const int rc = libusb_bulk_transfer(
            handle, kBulkOutEndpoint,
            const_cast<unsigned char*>(static_cast<const unsigned char*>(data)), length,
            &transferred, timeoutMs);
        if (rc < 0) {
            error = std::string("bulk OUT failed: ") + libusb_error_name(rc);
            return false;
        }
        if (transferred != length) {
            error = "bulk OUT short transfer: " + std::to_string(transferred) + "/" +
                    std::to_string(length);
            return false;
        }
        return true;
    }

    bool bulkIn(void* data, int length, int& transferred, std::string& error, int timeoutMs) {
        transferred = 0;
        const int rc = libusb_bulk_transfer(handle, kBulkInEndpoint,
                                            static_cast<unsigned char*>(data), length, &transferred,
                                            timeoutMs);
        if (rc < 0) {
            error = std::string("bulk IN failed: ") + libusb_error_name(rc);
            return false;
        }
        return true;
    }

    bool programFpga(std::string& error) {
        const std::string path = resolveBitstreamPath(config.bitstreamPath);
        std::error_code ec;
        if (path.empty() || !std::filesystem::exists(path, ec)) {
            if (!config.bitstreamPath.empty()) {
                error = "FPGA is not configured and bitstream not found: " + config.bitstreamPath;
            } else {
                error = "FPGA is not configured and no bundled DSCopeU2P20.bin was found "
                        "(pass --bitstream PATH or keep firmware/DSCopeU2P20.bin next to "
                        "the executable)";
            }
            return false;
        }
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (!file) {
            error = "cannot open FPGA bitstream: " + path;
            return false;
        }
        const std::streamsize size = file.tellg();
        if (size <= 0 || size > 4 * 1024 * 1024) {
            error = "invalid FPGA bitstream size";
            return false;
        }
        file.seekg(0, std::ios::beg);
        std::vector<uint8_t> bitstream(static_cast<size_t>(size));
        if (!file.read(reinterpret_cast<char*>(bitstream.data()), size)) {
            error = "failed to read FPGA bitstream";
            return false;
        }

        if (!writeByte(CtlDest::ProgB, static_cast<uint8_t>(~kWrProgB)) ||
            !writeByte(CtlDest::Led, static_cast<uint8_t>(~(kHwLedGreen | kHwLedRed))) ||
            !writeByte(CtlDest::ProgB, kWrProgB)) {
            error = "failed to drive PROG_B";
            return false;
        }
        if (!pollHwBit(kHwFpgaInitB, 3000, error)) {
            return false;
        }
        if (!writeByte(CtlDest::IntRdy, static_cast<uint8_t>(~kWrIntRdy))) {
            error = "failed to lower INTRDY";
            return false;
        }
        const uint32_t length = static_cast<uint32_t>(bitstream.size());
        const uint8_t lengthBytes[3] = {static_cast<uint8_t>(length & 0xFF),
                                        static_cast<uint8_t>((length >> 8) & 0xFF),
                                        static_cast<uint8_t>((length >> 16) & 0xFF)};
        if (ctlWrite(CtlDest::BulkWr, 0, lengthBytes, 3) < 0) {
            error = "failed to send FPGA BULK_WR command";
            return false;
        }
        if (!bulkOut(bitstream.data(), static_cast<int>(bitstream.size()), error)) {
            return false;
        }
        if (!writeByte(CtlDest::IntRdy, kWrIntRdy)) {
            error = "failed to raise INTRDY";
            return false;
        }
        if (!pollHwBit(kHwGpifDone, 6000, error)) {
            return false;
        }
        if (!writeByte(CtlDest::IntRdy, static_cast<uint8_t>(~kWrIntRdy))) {
            error = "failed to lower INTRDY";
            return false;
        }
        if (!pollHwBit(kHwFpgaDone, 6000, error)) {
            return false;
        }
        return writeByte(CtlDest::Led, kHwLedGreen) && writeByte(CtlDest::WordWide, kWrWordWide);
    }

    bool loadFrontendConfig() {
        bool anyEeprom = false;
        for (int ch = 0; ch < kChannels; ++ch) {
            for (int i = 0; i < kVdivCount; ++i) {
                FrontendConfig& fe = frontend[static_cast<size_t>(ch)][static_cast<size_t>(i)];
                fe.preoff = kDefaultPreoff;
                fe.vposTrans = kDefaultVposTrans;
                fe.vgain = kU2P20VgaTable[i].vgain;
                fe.combComp = 22;
                fe.fromEeprom = false;
            }
            const uint16_t zeroAddr =
                static_cast<uint16_t>(kZeroBaseAddr + ch * (kZeroInfoSize + kVgaInfoSize));
            const uint16_t vgaAddr = static_cast<uint16_t>(zeroAddr + kZeroInfoSize);
            uint8_t zeroInfo[kZeroInfoSize] = {};
            uint8_t vgaInfo[kVgaInfoSize] = {};
            if (ctlRead(CtlDest::Nvm, static_cast<uint16_t>(kZeroBigBase + zeroAddr), zeroInfo,
                        static_cast<uint8_t>(sizeof(zeroInfo))) != static_cast<int>(sizeof(zeroInfo)) ||
                zeroInfo[0] != zeroAddr) {
                continue;
            }
            if (ctlRead(CtlDest::Nvm, static_cast<uint16_t>(kZeroBigBase + vgaAddr), vgaInfo,
                        static_cast<uint8_t>(sizeof(vgaInfo))) != static_cast<int>(sizeof(vgaInfo)) ||
                vgaInfo[0] != vgaAddr) {
                continue;
            }
            const uint16_t vposTrans = readLe16(zeroInfo + 19);
            if (vposTrans == 0) {
                continue;
            }
            const int8_t combComp = static_cast<int8_t>(zeroInfo[21]);
            ChannelCalibration& cal = calibration[static_cast<size_t>(ch)];
            cal.combDiffTop = static_cast<int8_t>(zeroInfo[17]);
            cal.combDiffBottom = static_cast<int8_t>(zeroInfo[18]);
            cal.digiFineGain = static_cast<uint16_t>(
                static_cast<uint16_t>(zeroInfo[22]) |
                (static_cast<uint16_t>(zeroInfo[23]) << 8));
            cal.fromEeprom = true;
            for (int i = 0; i < kVdivCount; ++i) {
                const uint16_t preoff = readLe16(zeroInfo + 1 + 2 * i);
                const uint32_t vgain = static_cast<uint32_t>(readLe16(vgaInfo + 1 + 2 * i)) << 8;
                if (vgain == 0) {
                    continue;
                }
                FrontendConfig& fe = frontend[static_cast<size_t>(ch)][static_cast<size_t>(i)];
                fe.preoff = preoff;
                fe.vposTrans = vposTrans;
                fe.vgain = vgain;
                fe.combComp = combComp;
                fe.fromEeprom = true;
                anyEeprom = true;
            }
        }
        return anyEeprom;
    }

    bool writeI2cRegister(uint8_t address, uint8_t value) {
        return ctlWrite(CtlDest::I2cReg, address, &value, 1) >= 0;
    }

    // Program the COMB lookup RAM and digital fine-gain registers from the
    // EEPROM calibration block. Without this, the time-interleaved single
    // channel path (especially 200 MSa/s) shows strong even/odd sample
    // mismatch (a regular zig-zag on zoomed edges).
    bool programFrontendCalibration(std::string& error) {
        for (int ch = 0; ch < kChannels; ++ch) {
            const ChannelCalibration& cal = calibration[static_cast<size_t>(ch)];
            const double diffTop =
                cal.fromEeprom ? static_cast<double>(cal.combDiffTop) : 0.0;
            const double diffBottom =
                cal.fromEeprom ? static_cast<double>(cal.combDiffBottom) : 0.0;
            const double slope = (diffBottom - diffTop) / (2.0 * 255.0);
            const uint8_t indexAddr = static_cast<uint8_t>(kCombAddr + ch * 2);
            const uint8_t valueAddr = static_cast<uint8_t>(kCombAddr + ch * 2 + 1);
            for (int i = 0; i < 256; ++i) {
                int value = static_cast<int>(std::lround(
                    static_cast<double>(i) + static_cast<double>(i) * slope + diffTop * 0.5));
                value = std::clamp(value, 0, 255);
                if (!writeI2cRegister(indexAddr, static_cast<uint8_t>(i)) ||
                    !writeI2cRegister(valueAddr, static_cast<uint8_t>(value))) {
                    error = "failed to program COMB calibration table";
                    return false;
                }
            }
        }
        return applyDigitalCalibration(error);
    }

    bool applyDigitalCalibration(std::string& error) {
        for (int ch = 0; ch < kChannels; ++ch) {
            const ChannelCalibration& cal = calibration[static_cast<size_t>(ch)];
            const uint16_t fgain = cal.fromEeprom ? cal.digiFineGain : 0;
            const uint8_t addr = static_cast<uint8_t>(kAdcCalAddr + (ch == 0 ? 3 : 5));
            if (!writeI2cRegister(addr, static_cast<uint8_t>(fgain & 0xFF)) ||
                !writeI2cRegister(static_cast<uint8_t>(addr + 1),
                                  static_cast<uint8_t>(fgain >> 8))) {
                error = "failed to program digital fine gain";
                return false;
            }
        }
        return true;
    }

    const FrontendConfig& frontendFor(int ch, uint16_t vdivMv) const {
        const int index = vdivIndex(vdivMv);
        return frontend[static_cast<size_t>(ch)][static_cast<size_t>(std::max(0, index))];
    }

    bool prepareSettings(const CaptureRequest& request, std::string& error) {
        const uint8_t mask = static_cast<uint8_t>(request.channelMask & 0x03u);
        if (mask != 0x01 && mask != 0x02 && mask != 0x03) {
            error = "invalid channel mask (expected 2CH, CH0 or CH1)";
            return false;
        }
        switch (request.trigger.source) {
        case TriggerSource::Auto:
        case TriggerSource::Ch0:
        case TriggerSource::Ch1:
        case TriggerSource::Ch0AndCh1:
        case TriggerSource::Ch0OrCh1:
            break;
        default:
            error = "unsupported trigger source";
            return false;
        }
        if (!triggerSourceMatchesChannels(request.trigger.source, mask)) {
            error = "trigger source references a disabled channel";
            return false;
        }
        channelMask = mask;
        enabledChannels = ((mask & 1u) ? 1 : 0) + ((mask & 2u) ? 1 : 0);
        const bool single = enabledChannels == 1;
        const uint64_t maxRate = single ? 200'000'000ULL : 100'000'000ULL;
        uint64_t rate = request.sampleRateHz ? request.sampleRateHz : config.sampleRateHz;
        if (rate < 10'000 || rate > maxRate) {
            error = "unsupported sample rate " + std::to_string(rate) + " Hz";
            return false;
        }
        const uint64_t maxSamples = single ? kCaptureSingleMaxSamplesPerChannel
                                           : kCaptureMaxSamplesPerChannel;
        uint64_t samples = request.samplesPerChannel ? request.samplesPerChannel
                                                     : config.samplesPerChannel;
        if (samples > maxSamples) {
            samples = maxSamples;
        }
        if (samples < 1024) {
            samples = 1024;
        }
        for (int ch = 0; ch < kChannels; ++ch) {
            const uint16_t vdiv = request.channels[ch].vdivMv
                                      ? request.channels[ch].vdivMv
                                      : request.vdivMv;
            if (vgainForVdiv(vdiv) == 0) {
                error = "unsupported vertical scale " + std::to_string(vdiv) + " mV/div";
                return false;
            }
            currentVdiv[ch] = vdiv;
            currentOffset[ch] = clampOffsetCode(request.channels[ch].offsetCode);
        }
        divider = computeSampleDivider(static_cast<uint64_t>(kDsoModeMaxSampleRateHz), rate,
                                       enabledChannels);
        if (divider == 0) {
            error = "invalid sample rate";
            return false;
        }
        limitSamples = samples;
        actualSamples = (samples + 1023ULL) & ~1023ULL;
        actualSampleRate = static_cast<double>(kDsoModeMaxSampleRateHz) /
                           static_cast<double>(divider) /
                           static_cast<double>(enabledChannels);
        bufferSize = static_cast<size_t>(alignUp(
            actualSamples * static_cast<uint64_t>(enabledChannels) + kUsb2HeaderSize, 512));
        currentTriggerHpos = computeTriggerHpos(
            request.trigger.positionPercent, enabledChannels, limitSamples);
        uint8_t autoChannel = request.trigger.autoChannel;
        if (autoChannel > 1 || !(mask & (1u << autoChannel))) {
            autoChannel = (mask == 0x02u) ? 1 : 0;
        }
        currentAutoChannel = autoChannel;
        return true;
    }

    bool configureDso(const CaptureRequest& request, std::string& error) {
        auto run = [&](uint64_t command, const char* what) {
            if (!dsoCommand(command)) {
                error = std::string("DSO command failed: ") + what;
                return false;
            }
            return true;
        };

        if (!prepareSettings(request, error)) {
            return false;
        }
        const bool sameConfig = hasAppliedConfig && sameRequest(appliedConfig, request);
        acSettlingNeeded = false;

        if (!writeByte(CtlDest::Stop, 0)) {
            error = "STOP command failed";
            return false;
        }
        if (sameConfig) {
            // Fast path: mirror DSView's repeat capture. Front-end, coupling,
            // sampling and trigger configuration persist; arm() is followed by
            // trigger-position/Vdiv/offset refresh in acquire().
            return true;
        }

        const bool sameAnalogTopology =
            hasAppliedConfig && appliedConfig.channelMask == request.channelMask &&
            appliedConfig.channels[0].acCoupling == request.channels[0].acCoupling &&
            appliedConfig.channels[1].acCoupling == request.channels[1].acCoupling;
        const bool single = enabledChannels == 1;
        auto sendVdiv = [&](int ch) -> bool {
            const FrontendConfig& fe = frontendFor(ch, currentVdiv[ch]);
            if (fe.vgain == 0) {
                error = "unsupported vertical scale for DSCope U2P20";
                return false;
            }
            uint64_t vgain = fe.vgain;
            if (single && fe.combComp != 0) {
                vgain += static_cast<uint64_t>(static_cast<uint8_t>(fe.combComp)) << 8;
            }
            return run(0x08ULL + (static_cast<uint64_t>(ch) << 7) + vgain, "vdiv");
        };
        auto sendOffset = [&](int ch) -> bool {
            const FrontendConfig& fe = frontendFor(ch, currentVdiv[ch]);
            const double comb =
                combCompensateForOffset(currentOffset[ch], fe.combComp, enabledChannels);
            return run(makeOffsetCommand(ch, currentOffset[ch], fe.vposTrans, fe.preoff, comb),
                       "offset");
        };
        auto sendTriggerValue = [&]() -> bool {
            const TriggerSettings& trigger = request.trigger;
            const uint8_t triggerCode[kChannels] = {
                triggerCodeForVoltage(trigger.levelVolts, currentVdiv[0], currentOffset[0]),
                triggerCodeForVoltage(trigger.levelVolts, currentVdiv[1], currentOffset[1])};
            return run(makeTriggerValueCommand(triggerCode[0], triggerCode[1]), "trigger value");
        };

        if (sameAnalogTopology) {
            // Medium path (DSView-style config setters): only front-end,
            // sampling, trigger and ARM-window settings changed. Do not clear
            // CTR0 / reprogram COMB / re-run sync or coupling, and do not pay
            // the AC settling delay again. This makes closed-loop Auto steps
            // much faster on real hardware.
            bool vdivChanged = false;
            bool offsetChanged = false;
            for (int ch = 0; ch < kChannels; ++ch) {
                const uint16_t requestedVdiv = request.channels[ch].vdivMv
                                                   ? request.channels[ch].vdivMv
                                                   : request.vdivMv;
                const uint16_t appliedVdiv = appliedConfig.channels[ch].vdivMv
                                                 ? appliedConfig.channels[ch].vdivMv
                                                 : appliedConfig.vdivMv;
                const uint16_t appliedOffset =
                    clampOffsetCode(appliedConfig.channels[ch].offsetCode);
                if (requestedVdiv != appliedVdiv) {
                    vdivChanged = true;
                }
                if (currentOffset[ch] != appliedOffset) {
                    offsetChanged = true;
                }
            }
            if (vdivChanged) {
                for (int ch = 0; ch < kChannels; ++ch) {
                    const uint16_t requestedVdiv = request.channels[ch].vdivMv
                                                       ? request.channels[ch].vdivMv
                                                       : request.vdivMv;
                    const uint16_t appliedVdiv = appliedConfig.channels[ch].vdivMv
                                                     ? appliedConfig.channels[ch].vdivMv
                                                     : appliedConfig.vdivMv;
                    if (requestedVdiv != appliedVdiv && !sendVdiv(ch)) {
                        return false;
                    }
                }
            }
            if (offsetChanged) {
                for (int ch = 0; ch < kChannels; ++ch) {
                    const uint16_t appliedOffset =
                        clampOffsetCode(appliedConfig.channels[ch].offsetCode);
                    if (currentOffset[ch] != appliedOffset && !sendOffset(ch)) {
                        return false;
                    }
                }
            }
            if (divider != computeSampleDivider(
                               static_cast<uint64_t>(kDsoModeMaxSampleRateHz),
                               appliedConfig.sampleRateHz ? appliedConfig.sampleRateHz
                                                          : config.sampleRateHz,
                               enabledChannels)) {
                if (!run(0x18ULL + (static_cast<uint64_t>(divider) << 8), "samplerate")) {
                    return false;
                }
            }
            const TriggerSettings& trigger = request.trigger;
            const TriggerSettings& oldTrigger = appliedConfig.trigger;
            if (trigger.positionPercent != oldTrigger.positionPercent ||
                request.samplesPerChannel != appliedConfig.samplesPerChannel ||
                request.channelMask != appliedConfig.channelMask) {
                if (!run(makeTriggerPositionCommand(currentTriggerHpos), "trigger position")) {
                    return false;
                }
            }
            if (trigger.falling != oldTrigger.falling &&
                !run(makeTriggerSlopeCommand(trigger.falling), "trigger slope")) {
                return false;
            }
            if ((trigger.source != oldTrigger.source || currentAutoChannel != oldTrigger.autoChannel) &&
                !run(makeTriggerSourceCommand(static_cast<uint8_t>(trigger.source),
                                              currentAutoChannel),
                     "trigger source")) {
                return false;
            }
            if ((trigger.levelVolts != oldTrigger.levelVolts || vdivChanged || offsetChanged) &&
                !sendTriggerValue()) {
                return false;
            }
            if (trigger.margin != oldTrigger.margin &&
                !run(makeTriggerMarginCommand(trigger.margin), "trigger margin")) {
                return false;
            }
            if (trigger.holdoffNs != oldTrigger.holdoffNs &&
                !run(makeTriggerHoldoffCommand(triggerHoldoffTicksForNs(trigger.holdoffNs)),
                     "trigger holdoff")) {
                return false;
            }
            appliedConfig = request;
            appliedConfig.trigger.autoChannel = currentAutoChannel;
            hasAppliedConfig = true;
            return true;
        }

        if (!applyDigitalCalibration(error)) {
            return false;
        }
        const uint8_t zero = 0;
        if (ctlWrite(CtlDest::I2cReg, 0x70, &zero, 1) < 0) {
            error = "failed to clear CTR0";
            return false;
        }
        {
            // Normal acquisition always restores COMB mode 0x03 (the values
            // 0x0D/0x0E are only used internally by DSView's zero-calibration
            // routine). Using 0x0D/0x0E during normal single-channel capture
            // interleaves the two ADC paths with an offset mismatch, which
            // shows up as a strong zig-zag on zoomed 200 MSa/s waveforms.
            const uint8_t combMode = 0x03;
            if (ctlWrite(CtlDest::I2cReg, 0x6E, &combMode, 1) < 0) {
                error = "failed to configure COMB mode";
                return false;
            }
        }
        if (!run(0xA5A5A500ULL, "sync")) {
            return false;
        }
        const bool activeChannel0 = (channelMask & 0x01u) != 0;
        for (int ch = 0; ch < kChannels; ++ch) {
            // Dual channel uses 0x0E00; single channel routes the active ADC
            // path through 0x1600 (CH0) or 0x1A00 (CH1). AC clears bit 8.
            const bool ac = request.channels[ch].acCoupling;
            if (!run(makeCouplingCommand(ch, ac, single, activeChannel0),
                     ac ? "AC coupling" : "DC coupling")) {
                return false;
            }
            if (ac) {
                acSettlingNeeded = true;
            }
        }
        const uint8_t en0 = (channelMask & 0x01u) ? kCh0Enable
                                                  : static_cast<uint8_t>(~kCh0Enable);
        const uint8_t en1 = (channelMask & 0x02u) ? kCh1Enable
                                                  : static_cast<uint8_t>(~kCh1Enable);
        if (!writeByte(CtlDest::DsoEn0, en0) || !writeByte(CtlDest::DsoEn1, en1)) {
            error = "failed to configure analog channel enables";
            return false;
        }
        for (int ch = 0; ch < kChannels; ++ch) {
            if (!sendVdiv(ch) || !sendOffset(ch)) {
                return false;
            }
        }
        if (!run(0x18ULL + (static_cast<uint64_t>(divider) << 8), "samplerate")) {
            return false;
        }

        const TriggerSettings& trigger = request.trigger;
        if (!run(makeTriggerPositionCommand(currentTriggerHpos), "trigger position") ||
            !run(makeTriggerSlopeCommand(trigger.falling), "trigger slope") ||
            !run(makeTriggerSourceCommand(static_cast<uint8_t>(trigger.source),
                                          currentAutoChannel),
                 "trigger source") ||
            !sendTriggerValue() ||
            !run(makeTriggerMarginCommand(trigger.margin), "trigger margin") ||
            !run(makeTriggerHoldoffCommand(triggerHoldoffTicksForNs(trigger.holdoffNs)),
                 "trigger holdoff")) {
            return false;
        }
        appliedConfig = request;
        appliedConfig.trigger.autoChannel = currentAutoChannel;
        hasAppliedConfig = true;
        return true;
    }

    DslSetting buildSetting() const {
        DslSetting setting{};
        setting.sync = 0xF5A5F5A5u;
        setting.modeHeader = 0x0001;
        setting.mode = 0x0010; // DSO, trigger disabled
        setting.dividerHeader = 0x0102;
        setting.divL = static_cast<uint16_t>(divider & 0xFFFFu);
        setting.divH = static_cast<uint16_t>(divider >> 16);
        setting.countHeader = 0x0302;
        const uint64_t groups = static_cast<uint64_t>(kChannels / enabledChannels);
        const uint64_t count = (actualSamples / groups) >> 4;
        setting.cntL = static_cast<uint16_t>(count & 0xFFFFu);
        setting.cntH = static_cast<uint16_t>(count >> 16);
        setting.trigPosHeader = 0x0502;
        setting.trigGlbHeader = 0x0701;
        setting.trigGlb = static_cast<uint16_t>((enabledChannels & 0x1F) << 8);
        setting.dsoCountHeader = 0x0802;
        const uint64_t dsoCount = limitSamples / groups;
        setting.dsoCntL = static_cast<uint16_t>(dsoCount & 0xFFFFu);
        setting.dsoCntH = static_cast<uint16_t>(dsoCount >> 16);
        setting.chEnHeader = 0x0A02;
        setting.chEnL = channelMask & 0x03u;
        setting.fgainHeader = 0x0C01;
        setting.trigHeader = 0x40A0;
        setting.trigMask0[0] = channelMask & 0x03u;
        setting.trigMask1[0] = channelMask & 0x03u;
        setting.trigLogic0[0] = 2;
        setting.trigLogic1[0] = 2;
        for (int i = 1; i < kTriggerStages; ++i) {
            setting.trigMask0[i] = 0xFFFF;
            setting.trigMask1[i] = 0xFFFF;
            setting.trigLogic0[i] = 2;
            setting.trigLogic1[i] = 2;
        }
        setting.endSync = 0xFA5AFA5Au;
        return setting;
    }

    bool arm(std::string& error) {
        if (!writeByte(CtlDest::WordWide, kWrWordWide)) {
            error = "WORDWIDE failed";
            return false;
        }
        const uint32_t armSize = static_cast<uint32_t>(sizeof(DslSetting) / sizeof(uint16_t));
        const uint8_t lengthBytes[3] = {static_cast<uint8_t>(armSize & 0xFF),
                                        static_cast<uint8_t>((armSize >> 8) & 0xFF),
                                        static_cast<uint8_t>((armSize >> 16) & 0xFF)};
        if (ctlWrite(CtlDest::BulkWr, 0, lengthBytes, 3) < 0) {
            error = "ARM BULK_WR command failed";
            return false;
        }
        if (!pollHwBit(kHwSysClr, 2000, error)) {
            return false;
        }
        const DslSetting setting = buildSetting();
        if (!bulkOut(&setting, static_cast<int>(sizeof(setting)), error)) {
            return false;
        }
        if (!writeByte(CtlDest::IntRdy, kWrIntRdy)) {
            error = "failed to raise INTRDY";
            return false;
        }
        uint8_t status = 0;
        if (!readByte(CtlDest::HwStatus, status) || !(status & kHwGpifDone)) {
            error = "GPIF_DONE not set after ARM";
            return false;
        }
        return true;
    }

    std::shared_ptr<Capture> acquire(const CaptureRequest& request, std::string& error,
                                     CaptureFailure& failure) {
        failure = CaptureFailure::None;
        if (!configureDso(request, error)) {
            return nullptr;
        }
        if (acSettlingNeeded) {
            std::this_thread::sleep_for(std::chrono::milliseconds(kAcCouplingSettleMs));
            acSettlingNeeded = false;
        }
        if (!arm(error)) {
            return nullptr;
        }
        // Reference driver re-sends trigger position and vertical settings
        // after ARM; all other configuration persists across repeats.
        dsoCommand(makeTriggerPositionCommand(currentTriggerHpos));
        const bool single = enabledChannels == 1;
        for (int ch = 0; ch < kChannels; ++ch) {
            const FrontendConfig& fe = frontendFor(ch, currentVdiv[ch]);
            uint64_t vgain = fe.vgain;
            if (single && fe.combComp != 0) {
                vgain += static_cast<uint64_t>(static_cast<uint8_t>(fe.combComp)) << 8;
            }
            const double comb =
                combCompensateForOffset(currentOffset[ch], fe.combComp, enabledChannels);
            dsoCommand(0x08ULL + (static_cast<uint64_t>(ch) << 7) + vgain);
            dsoCommand(makeOffsetCommand(ch, currentOffset[ch], fe.vposTrans, fe.preoff, comb));
        }

        std::vector<uint8_t> triggerBuffer(kUsb2HeaderSize, 0);
        std::vector<uint8_t> data(bufferSize, 0);
        if (!writeByte(CtlDest::Start, 0)) {
            error = "START command failed";
            return nullptr;
        }
        int got = 0;
        if (!bulkIn(triggerBuffer.data(), static_cast<int>(triggerBuffer.size()), got, error, 5000)) {
            return nullptr;
        }
        TriggerPosition trigger{};
        std::memcpy(&trigger, triggerBuffer.data(), sizeof(trigger));
        if (got < static_cast<int>(sizeof(TriggerPosition)) || trigger.checkId != kTriggerCheckId) {
            error = "invalid trigger header";
            return nullptr;
        }
        if (!bulkIn(data.data(), static_cast<int>(data.size()), got, error, 10000)) {
            return nullptr;
        }

        const DsoMetadata metadata =
            parseMetadata(data.data(), static_cast<size_t>(got), actualSamples, enabledChannels);
        if (!metadata.valid) {
            // With a real edge trigger source and no signal crossing the level,
            // the FPGA returns a valid trigger header with status bit0 clear
            // and an empty status block instead of a capture. Treat that as a
            // retryable "waiting for trigger" state rather than a hardware fault.
            if (request.trigger.source != TriggerSource::Auto &&
                isDsoNoTriggerResponse(trigger, metadata, divider)) {
                error = "no trigger event (check signal connection, trigger source and level)";
                failure = CaptureFailure::TriggerTimeout;
                return nullptr;
            }
            if (metadata.packetId == kDsoPacketId && metadata.sampleDivider != divider) {
                error = "sample divider mismatch (packet " +
                        std::to_string(metadata.sampleDivider) + ", expected " +
                        std::to_string(divider) + ")";
            } else if (metadata.packetId == kDsoPacketId && metadata.vlen == 0) {
                error = "empty DSO capture packet (vlen=0; record window may exceed "
                        "single-capture limit)";
            } else {
                error = "invalid DSO metadata packet";
            }
            return nullptr;
        }
        if (metadata.sampleDivider != divider) {
            error = "sample divider mismatch (packet " + std::to_string(metadata.sampleDivider) +
                    ", expected " + std::to_string(divider) + ")";
            return nullptr;
        }
        const uint64_t sampleCount =
            decodedSampleCount(metadata, limitSamples, enabledChannels);
        if (metadata.streamMode && sampleCount < limitSamples) {
            error = "record window too long for a complete DSO snapshot (" +
                    std::to_string(sampleCount) + "/" + std::to_string(limitSamples) +
                    " samples)";
            return nullptr;
        }
        const uint64_t payloadBytes = actualSamples * static_cast<uint64_t>(enabledChannels);
        const uint64_t byteOffset = 2ULL * metadata.triggerOffset;
        const uint64_t bytesNeeded =
            byteOffset + sampleCount * static_cast<uint64_t>(enabledChannels);
        if (sampleCount == 0 || bytesNeeded > payloadBytes ||
            bytesNeeded > static_cast<uint64_t>(got)) {
            error = "decoded samples out of range";
            return nullptr;
        }

        auto capture = std::make_shared<Capture>();
        capture->id = ++captureCounter;
        capture->sourceName = "DSCope U2P20";
        capture->sampleRate = actualSampleRate;

        auto fillHardwareMeasure = [&](Channel& channel, int metaIndex) {
            if (!metadata.measureValid || metaIndex < 0 || metaIndex > 1) {
                return;
            }
            const DsoMetadata::ChannelMeasure& measure = metadata.channel[metaIndex];
            channel.hardwareValid = true;
            channel.hardwareMinRaw = measure.minRaw;
            channel.hardwareMaxRaw = measure.maxRaw;
            channel.hardwareHighLevel = measure.highLevel;
            channel.hardwareLowLevel = measure.lowLevel;
            channel.hardwareLevelValid = measure.levelValid;
            channel.hardwarePulseLevel = measure.pulseLevel;
            channel.hardwareCycleCount = measure.cycleCount;
            channel.hardwareCycleTotalSamples = measure.cycleTotalSamples;
            channel.hardwareCyclePulseSamples = measure.cyclePulseSamples;
            channel.hardwareCycleLowSamples = measure.cycleLowSamples;
            // Same conversion as DSView DsoSignal::paint_mid: hardware cycle
            // counters are expressed in base-channel sample clocks.
            const double tfactor =
                (2.0 / static_cast<double>(enabledChannels)) * 1'000'000'000.0 /
                std::max(1.0, actualSampleRate);
            channel.hardwarePeriodSeconds =
                measure.cycleCount > 0
                    ? (static_cast<double>(measure.cycleTotalSamples) /
                       static_cast<double>(measure.cycleCount)) *
                          tfactor
                    : 0.0;
            channel.hardwareCycles =
                static_cast<double>(measure.cycleCount) +
                ((measure.pulseLevel && measure.cycleLowSamples == 0) ? 1.0 : 0.0);
        };

        const Color colors[kChannels] = {Color::fromHex(0x4DD9FF), Color::fromHex(0xFFB454)};
        if (enabledChannels == 2) {
            capture->channels.resize(kChannels);
            for (int ch = 0; ch < kChannels; ++ch) {
                Channel& channel = capture->channels[static_cast<size_t>(ch)];
                channel.name = "CH" + std::to_string(ch);
                channel.subtitle = "Input " + std::to_string(ch) + " \xC2\xB7 " +
                                   formatVdiv(currentVdiv[ch]);
                channel.color = colors[ch];
                channel.enabled = true;
                channel.offset = 0.0;
                fillHardwareMeasure(channel, ch);
                channel.samples.resize(static_cast<size_t>(sampleCount));
            }
            const int zero0 = metadata.hwOffset0;
            const int zero1 = metadata.hwOffset1;
            bool high0 = false, low0 = false, high1 = false, low1 = false;
            for (uint64_t i = 0; i < sampleCount; ++i) {
                const size_t base = static_cast<size_t>(byteOffset + 2 * i);
                const int raw0 = data[base];
                const int raw1 = data[base + 1];
                if (raw0 < kRefMin) {
                    high0 = true;
                } else if (raw0 > kRefMax) {
                    low0 = true;
                }
                if (raw1 < kRefMin) {
                    high1 = true;
                } else if (raw1 > kRefMax) {
                    low1 = true;
                }
                // DSView conversion: (hw_offset - raw) * vdiv * 10 / (ref_max-ref_min).
                capture->channels[0].samples[static_cast<size_t>(i)] = static_cast<float>(
                    (zero0 - raw0) * voltageScaleVoltsPerCount(currentVdiv[0]));
                capture->channels[1].samples[static_cast<size_t>(i)] = static_cast<float>(
                    (zero1 - raw1) * voltageScaleVoltsPerCount(currentVdiv[1]));
            }
            capture->channels[0].outOfRangeHigh = high0;
            capture->channels[0].outOfRangeLow = low0;
            capture->channels[1].outOfRangeHigh = high1;
            capture->channels[1].outOfRangeLow = low1;
            for (int ch = 0; ch < kChannels; ++ch) {
                Channel& channel = capture->channels[static_cast<size_t>(ch)];
                const int zero = ch == 0 ? zero0 : zero1;
                const float scale = voltageScaleVoltsPerCount(currentVdiv[ch]);
                channel.inputRangeKnown = true;
                channel.inputLimitHighVolts = static_cast<float>((zero - kRefMin) * scale);
                channel.inputLimitLowVolts = static_cast<float>((zero - kRefMax) * scale);
            }
        } else {
            const int active = (channelMask & 0x01u) ? 0 : 1;
            capture->channels.resize(1);
            Channel& channel = capture->channels[0];
            channel.name = "CH" + std::to_string(active);
            channel.subtitle = "Input " + std::to_string(active) + " \xC2\xB7 " +
                               formatVdiv(currentVdiv[active]) + " \xC2\xB7 2M";
            channel.color = colors[active];
            channel.enabled = true;
            channel.offset = 0.0;
            fillHardwareMeasure(channel, active);
            channel.samples.resize(static_cast<size_t>(sampleCount));
            const int zero = active == 0 ? metadata.hwOffset0 : metadata.hwOffset1;
            const float scale = voltageScaleVoltsPerCount(currentVdiv[active]);
            bool high = false, low = false;
            for (uint64_t i = 0; i < sampleCount; ++i) {
                const int raw = data[static_cast<size_t>(byteOffset + i)];
                if (raw < kRefMin) {
                    high = true;
                } else if (raw > kRefMax) {
                    low = true;
                }
                channel.samples[static_cast<size_t>(i)] =
                    static_cast<float>((zero - raw) * scale);
            }
            channel.outOfRangeHigh = high;
            channel.outOfRangeLow = low;
            channel.inputRangeKnown = true;
            channel.inputLimitHighVolts = static_cast<float>((zero - kRefMin) * scale);
            channel.inputLimitLowVolts = static_cast<float>((zero - kRefMax) * scale);
        }
        return capture;
    }
};

DscopeSource::DscopeSource(DscopeConfig config) : config_(std::move(config)) {}

DscopeSource::~DscopeSource() = default;

bool DscopeSource::open(std::string* errorOut) {
    std::string localError;
    std::string& error = errorOut ? *errorOut : localError;
    if (opened_) {
        return true;
    }
    impl_ = std::make_unique<Impl>();
    impl_->config = config_;
    if (!impl_->openDevice(error)) {
        impl_.reset();
        return false;
    }

    uint8_t firmware[kFirmwareReadSize] = {0, 0};
    if (impl_->ctlRead(CtlDest::FwVersion, 0, firmware, kFirmwareReadSize) != kFirmwareReadSize ||
        firmware[0] != kRequiredFirmwareMajor) {
        error = "unsupported DSCope firmware " + std::to_string(firmware[0]) + "." +
                std::to_string(firmware[1]) + " (need major " +
                std::to_string(kRequiredFirmwareMajor) + ")";
        impl_.reset();
        return false;
    }

    uint8_t status = 0;
    if (!impl_->readByte(CtlDest::HwStatus, status)) {
        error = "cannot read HW_STATUS";
        impl_.reset();
        return false;
    }
    if (!(status & kHwFpgaDone)) {
        if (!impl_->programFpga(error)) {
            impl_.reset();
            return false;
        }
        if (!impl_->readByte(CtlDest::HwStatus, status) || !(status & kHwFpgaDone)) {
            error = "FPGA configuration did not complete";
            impl_.reset();
            return false;
        }
    }

    // Match DSView's initialization: clear CTR0 before TVALID/I2C-status reads.
    // DSView may leave CTR0 in a special state; reading HDL version without
    // clearing it can return garbage.
    if (!impl_->writeI2cRegister(0x70, 0)) {
        error = "failed to clear CTR0 before HDL check";
        impl_.reset();
        return false;
    }
    uint8_t hdl[kHdlReadSize] = {};
    if (impl_->ctlRead(CtlDest::I2cStatus, 0, hdl, kHdlReadSize) != kHdlReadSize ||
        hdl[kHdlVersionAddr] != kExpectedHdlVersion) {
        error = "HDL version mismatch (got 0x" + std::to_string(hdl[kHdlVersionAddr]) +
                ", need 0x0E)";
        impl_.reset();
        return false;
    }

    const bool haveEepromCalibration = impl_->loadFrontendConfig();
    if (!haveEepromCalibration) {
        std::fprintf(stderr,
                     "SmoothView: EEPROM calibration unavailable, using default DSCope "
                     "front-end tables\n");
    }
    if (!impl_->programFrontendCalibration(error)) {
        impl_.reset();
        return false;
    }

    opened_ = true;
    return true;
}

std::shared_ptr<Capture> DscopeSource::acquire(const CaptureRequest& request, std::string* errorOut) {
    std::string localError;
    std::string& error = errorOut ? *errorOut : localError;
    if (!opened_ || !impl_) {
        error = "DSCope device is not open";
        lastFailure_ = CaptureFailure::General;
        return nullptr;
    }
    CaptureFailure failure = CaptureFailure::None;
    std::shared_ptr<Capture> result = impl_->acquire(request, error, failure);
    lastFailure_ = result ? CaptureFailure::None
                          : (failure == CaptureFailure::None ? CaptureFailure::General
                                                             : failure);
    return result;
}

} // namespace sv
