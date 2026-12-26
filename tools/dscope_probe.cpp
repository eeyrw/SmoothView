// Standalone, opt-in DSCope U2P20 protocol probe.
//
// This tool is intentionally separate from the waveform UI: it validates the
// USB/FPGA/ARM/capture chain against real hardware and prints raw diagnostic
// data. It requires libusb-1.0 and is only built when that dependency exists.
//
// It does not write EEPROM/NVM or firmware. When FPGA_DONE is clear it loads
// the user-supplied vendor bitstream through the documented FPGA configuration
// sequence.

#include <libusb-1.0/libusb.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include "smoothview/hardware/DscopeProtocol.hpp"

namespace {

using namespace sv::dscope;

struct Options {
    std::string bitstreamPath;
    uint64_t sampleRateHz = 1'000'000;
    uint64_t samples = 65'536;
    uint16_t vdivMv = 1000;
    uint16_t offset = 128;
    std::string csvPath;
};

void printUsage(const char* argv0) {
    std::printf(
        "Usage: %s [options]\n"
        "  --bitstream PATH   Optional FPGA bitstream override (bundled firmware used by default)\n"
        "  --rate HZ          Sample rate per channel (default 1000000; 10 kHz..100 MHz)\n"
        "  --samples N        Samples per channel (default 65536; multiple of 1024)\n"
        "  --vdiv MV          Vertical scale in mV/div (10..2000, default 1000)\n"
        "  --offset N         Front-end offset argument (10..245, default 128)\n"
        "  --csv PATH         Write raw interleaved samples as CSV\n"
        "  --help\n",
        argv0);
}

bool parseU64(const char* text, uint64_t& value) {
    if (!text || !*text) {
        return false;
    }
    char* end = nullptr;
    unsigned long long v = std::strtoull(text, &end, 10);
    if (end == text || *end != '\0') {
        return false;
    }
    value = static_cast<uint64_t>(v);
    return true;
}

bool parseArgs(int argc, char** argv, Options& options) {
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            printUsage(argv[0]);
            std::exit(0);
        }
        if (arg == "--bitstream" || arg == "--rate" || arg == "--samples" || arg == "--vdiv" ||
            arg == "--offset" || arg == "--csv") {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "error: %s requires a value\n", arg.c_str());
                return false;
            }
            const char* value = argv[++i];
            if (arg == "--bitstream") {
                options.bitstreamPath = value;
            } else if (arg == "--csv") {
                options.csvPath = value;
            } else {
                uint64_t number = 0;
                if (!parseU64(value, number)) {
                    std::fprintf(stderr, "error: invalid number for %s: %s\n", arg.c_str(), value);
                    return false;
                }
                if (arg == "--rate") {
                    options.sampleRateHz = number;
                } else if (arg == "--samples") {
                    options.samples = number;
                } else if (arg == "--vdiv") {
                    options.vdivMv = static_cast<uint16_t>(number);
                } else {
                    options.offset = static_cast<uint16_t>(number);
                }
            }
        } else {
            std::fprintf(stderr, "error: unknown option %s\n", arg.c_str());
            return false;
        }
    }
    if (options.sampleRateHz < 10'000 || options.sampleRateHz > 100'000'000) {
        std::fprintf(stderr, "error: --rate must be between 10 kHz and 100 MHz\n");
        return false;
    }
    if (options.samples < 1024 || options.samples % 1024 != 0 || options.samples > 4'000'000) {
        std::fprintf(stderr, "error: --samples must be a multiple of 1024 in [1024, 4000000]\n");
        return false;
    }
    if (vgainForVdiv(options.vdivMv) == 0) {
        std::fprintf(stderr, "error: unsupported --vdiv (use 10,20,50,100,200,500,1000,2000)\n");
        return false;
    }
    return true;
}

class Device {
public:
    ~Device() {
        if (handle_) {
            libusb_release_interface(handle_, 0);
            libusb_close(handle_);
        }
        if (context_) {
            libusb_exit(context_);
        }
    }

    bool open(std::string& error) {
        if (libusb_init(&context_) < 0) {
            error = "libusb_init failed";
            return false;
        }
        handle_ = libusb_open_device_with_vid_pid(context_, kVendorId, kU2P20ProductId);
        if (!handle_) {
            error = "DSCope U2P20 (2a0e:0027) not found";
            return false;
        }
        libusb_set_auto_detach_kernel_driver(handle_, 1);
        const int rc = libusb_claim_interface(handle_, 0);
        if (rc < 0) {
            error = std::string("claim interface failed: ") + libusb_error_name(rc);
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
        return libusb_control_transfer(handle_,
                                       static_cast<uint8_t>(static_cast<uint8_t>(LIBUSB_REQUEST_TYPE_VENDOR) |
                                                            static_cast<uint8_t>(LIBUSB_ENDPOINT_OUT)),
                                       kRequestCtlWrite, 0, 0,
                                       reinterpret_cast<unsigned char*>(&command),
                                       static_cast<int>(size + sizeof(CtlHeader)), 3000);
    }

    int ctlRead(CtlDest dest, uint16_t offset, void* data, uint8_t size) {
        CtlHeader header{};
        header.dest = static_cast<uint8_t>(dest);
        header.offset = offset;
        header.size = size;
        int rc = libusb_control_transfer(handle_,
                                         static_cast<uint8_t>(
                                             static_cast<uint8_t>(LIBUSB_REQUEST_TYPE_VENDOR) |
                                             static_cast<uint8_t>(LIBUSB_ENDPOINT_OUT)),
                                         kRequestCtlReadPrepare, 0, 0,
                                         reinterpret_cast<unsigned char*>(&header),
                                         static_cast<int>(sizeof(header)), 3000);
        if (rc < 0) {
            return rc;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        rc = libusb_control_transfer(handle_,
                                     static_cast<uint8_t>(
                                         static_cast<uint8_t>(LIBUSB_REQUEST_TYPE_VENDOR) |
                                         static_cast<uint8_t>(LIBUSB_ENDPOINT_IN)),
                                     kRequestCtlRead, 0, 0, static_cast<unsigned char*>(data), size,
                                     3000);
        return rc;
    }

    bool writeByte(CtlDest dest, uint8_t value) {
        return ctlWrite(dest, 0, &value, 1) >= 0;
    }

    bool readByte(CtlDest dest, uint8_t& value) {
        return ctlRead(dest, 0, &value, 1) == 1;
    }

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
        error = "timeout polling HW_STATUS bit " + std::to_string(bit);
        return false;
    }

    bool bulkOut(const void* data, int length, std::string& error, int timeoutMs = 3000) {
        int transferred = 0;
        const int rc = libusb_bulk_transfer(handle_, kBulkOutEndpoint,
                                            const_cast<unsigned char*>(
                                                static_cast<const unsigned char*>(data)),
                                            length, &transferred, timeoutMs);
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
        const int rc = libusb_bulk_transfer(handle_, kBulkInEndpoint,
                                            static_cast<unsigned char*>(data), length, &transferred,
                                            timeoutMs);
        if (rc < 0) {
            error = std::string("bulk IN failed: ") + libusb_error_name(rc);
            return false;
        }
        return true;
    }

private:
    libusb_context* context_ = nullptr;
    libusb_device_handle* handle_ = nullptr;
};

bool programFpga(Device& device, const std::string& path, std::string& error) {
    std::error_code ec;
    if (path.empty() || !std::filesystem::exists(path, ec)) {
        error = "FPGA is not configured and --bitstream was not provided or does not exist";
        return false;
    }
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        error = "cannot open bitstream: " + path;
        return false;
    }
    const std::streamsize size = file.tellg();
    if (size <= 0 || size > 4 * 1024 * 1024) {
        error = "invalid bitstream size";
        return false;
    }
    file.seekg(0, std::ios::beg);
    std::vector<uint8_t> bitstream(static_cast<size_t>(size));
    if (!file.read(reinterpret_cast<char*>(bitstream.data()), size)) {
        error = "failed to read bitstream";
        return false;
    }
    std::printf("Loading FPGA bitstream: %s (%zu bytes)\n", path.c_str(), bitstream.size());

    if (!device.writeByte(CtlDest::ProgB, static_cast<uint8_t>(~kWrProgB)) ||
        !device.writeByte(CtlDest::Led, static_cast<uint8_t>(~(kHwLedGreen | kHwLedRed))) ||
        !device.writeByte(CtlDest::ProgB, kWrProgB)) {
        error = "failed to drive PROG_B";
        return false;
    }
    if (!device.pollHwBit(kHwFpgaInitB, 3000, error)) {
        return false;
    }
    if (!device.writeByte(CtlDest::IntRdy, static_cast<uint8_t>(~kWrIntRdy))) {
        error = "failed to lower INTRDY";
        return false;
    }
    const uint32_t length = static_cast<uint32_t>(bitstream.size());
    const uint8_t lengthBytes[3] = {static_cast<uint8_t>(length & 0xFF),
                                    static_cast<uint8_t>((length >> 8) & 0xFF),
                                    static_cast<uint8_t>((length >> 16) & 0xFF)};
    if (device.ctlWrite(CtlDest::BulkWr, 0, lengthBytes, 3) < 0) {
        error = "failed to send FPGA BULK_WR command";
        return false;
    }
    if (!device.bulkOut(bitstream.data(), static_cast<int>(bitstream.size()), error)) {
        return false;
    }
    if (!device.writeByte(CtlDest::IntRdy, kWrIntRdy)) {
        error = "failed to raise INTRDY";
        return false;
    }
    if (!device.pollHwBit(kHwGpifDone, 6000, error)) {
        return false;
    }
    if (!device.writeByte(CtlDest::IntRdy, static_cast<uint8_t>(~kWrIntRdy))) {
        error = "failed to lower INTRDY after GPIF_DONE";
        return false;
    }
    if (!device.pollHwBit(kHwFpgaDone, 6000, error)) {
        return false;
    }
    if (!device.writeByte(CtlDest::Led, kHwLedGreen) ||
        !device.writeByte(CtlDest::WordWide, kWrWordWide)) {
        error = "failed to finalize FPGA configuration";
        return false;
    }
    return true;
}

bool configureDso(Device& device, const Options& options, uint32_t divider, std::string& error) {
    auto runCommand = [&](uint64_t command, const char* name) {
        if (!device.dsoCommand(command)) {
            error = std::string("DSO command failed: ") + name;
            return false;
        }
        return true;
    };

    if (!device.writeByte(CtlDest::Stop, 0)) {
        error = "STOP command failed";
        return false;
    }
    const uint8_t zero = 0;
    if (device.ctlWrite(CtlDest::I2cReg, 0x70, &zero, 1) < 0) {
        error = "failed to clear CTR0";
        return false;
    }
    if (!runCommand(0xA5A5A500ULL, "sync")) {
        return false;
    }
    for (int ch = 0; ch < 2; ++ch) {
        // Two-channel mode, DC coupling, channel enable/coupling subcommand.
        if (!runCommand(0x0E00ULL + (static_cast<uint64_t>(ch) << 7) + 0x100ULL, "enable/coupling")) {
            return false;
        }
    }
    if (!device.writeByte(CtlDest::DsoEn0, kCh0Enable) ||
        !device.writeByte(CtlDest::DsoEn1, kCh1Enable)) {
        error = "failed to enable analog channels";
        return false;
    }

    const uint32_t vgain = vgainForVdiv(options.vdivMv);
    for (int ch = 0; ch < 2; ++ch) {
        if (!runCommand(0x08ULL + (static_cast<uint64_t>(ch) << 7) + vgain, "vdiv")) {
            return false;
        }
        if (!runCommand(makeOffsetCommand(ch, options.offset), "offset")) {
            return false;
        }
    }
    if (!runCommand(0x18ULL + (static_cast<uint64_t>(divider) << 8), "samplerate")) {
        return false;
    }
    if (!runCommand(0x20ULL, "trigger position") || !runCommand(0x28ULL, "trigger slope") ||
        !runCommand(0x30ULL, "trigger source") ||
        !runCommand(0x38ULL + (static_cast<uint64_t>(kDefaultTriggerValue) << 8) +
                    (static_cast<uint64_t>(kDefaultTriggerValue) << 16), "trigger value") ||
        !runCommand(0x40ULL + (8ULL << 8), "trigger margin") || !runCommand(0x58ULL, "trigger holdoff")) {
        return false;
    }
    return true;
}

DslSetting buildSetting(const Options& options, uint32_t divider, uint64_t actualSamples) {
    DslSetting setting{};
    setting.sync = 0xF5A5F5A5u;
    setting.modeHeader = 0x0001;
    setting.mode = 0x0010; // DSO bit; trigger_en = 0 (auto/no trigger)
    setting.dividerHeader = 0x0102;
    setting.divL = static_cast<uint16_t>(divider & 0xFFFFu);
    setting.divH = static_cast<uint16_t>(divider >> 16);
    setting.countHeader = 0x0302;
    const uint64_t count = actualSamples >> 4; // dual channel: mode.num / ch_num = 1
    setting.cntL = static_cast<uint16_t>(count & 0xFFFFu);
    setting.cntH = static_cast<uint16_t>(count >> 16);
    setting.trigPosHeader = 0x0502;
    setting.trigGlbHeader = 0x0701;
    setting.trigGlb = 0x0200; // 2 enabled channels, 0 trigger stages
    setting.dsoCountHeader = 0x0802;
    const uint64_t dsoCount = options.samples;
    setting.dsoCntL = static_cast<uint16_t>(dsoCount & 0xFFFFu);
    setting.dsoCntH = static_cast<uint16_t>(dsoCount >> 16);
    setting.chEnHeader = 0x0A02;
    setting.chEnL = 0x0003;
    setting.fgainHeader = 0x0C01;
    setting.trigHeader = 0x40A0;
    setting.trigMask0[0] = 0x0003;
    setting.trigMask1[0] = 0x0003;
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

bool arm(Device& device, const DslSetting& setting, std::string& error) {
    if (!device.writeByte(CtlDest::WordWide, kWrWordWide)) {
        error = "WORDWIDE failed";
        return false;
    }
    const uint32_t armSize = static_cast<uint32_t>(sizeof(DslSetting) / sizeof(uint16_t));
    const uint8_t lengthBytes[3] = {static_cast<uint8_t>(armSize & 0xFF),
                                    static_cast<uint8_t>((armSize >> 8) & 0xFF),
                                    static_cast<uint8_t>((armSize >> 16) & 0xFF)};
    if (device.ctlWrite(CtlDest::BulkWr, 0, lengthBytes, 3) < 0) {
        error = "ARM BULK_WR command failed";
        return false;
    }
    if (!device.pollHwBit(kHwSysClr, 2000, error)) {
        return false;
    }
    if (!device.bulkOut(&setting, static_cast<int>(sizeof(setting)), error)) {
        return false;
    }
    if (!device.writeByte(CtlDest::IntRdy, kWrIntRdy)) {
        error = "INTRDY high failed";
        return false;
    }
    uint8_t status = 0;
    if (!device.readByte(CtlDest::HwStatus, status) || !(status & kHwGpifDone)) {
        error = "GPIF_DONE not set after ARM";
        return false;
    }
    return true;
}

} // namespace

int main(int argc, char** argv) {
    Options options;
    if (!parseArgs(argc, argv, options)) {
        return 2;
    }

    std::string error;
    Device device;
    if (!device.open(error)) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return 1;
    }

    uint8_t firmware[2] = {0, 0};
    const int fwRead = device.ctlRead(CtlDest::FwVersion, 0, firmware, 2);
    std::printf("DSCope U2P20 | firmware %u.%u (read %d)\n", firmware[0], firmware[1], fwRead);
    if (fwRead != 2 || firmware[0] != kRequiredFirmwareMajor) {
        std::fprintf(stderr, "error: unsupported firmware (need major %u)\n",
                     kRequiredFirmwareMajor);
        return 1;
    }

    uint8_t status = 0;
    if (!device.readByte(CtlDest::HwStatus, status)) {
        std::fprintf(stderr, "error: cannot read HW_STATUS\n");
        return 1;
    }
    std::printf("HW_STATUS before: 0x%02X (FPGA_DONE=%d)\n", status, (status & kHwFpgaDone) ? 1 : 0);
    if (!(status & kHwFpgaDone)) {
        const std::string bitstreamPath =
            resolveBitstreamPath(options.bitstreamPath, argc > 0 ? argv[0] : "");
        if (!programFpga(device, bitstreamPath, error)) {
            std::fprintf(stderr, "error: %s\n", error.c_str());
            return 1;
        }
        if (!device.readByte(CtlDest::HwStatus, status)) {
            std::fprintf(stderr, "error: cannot read HW_STATUS after FPGA load\n");
            return 1;
        }
        std::printf("HW_STATUS after FPGA load: 0x%02X\n", status);
    }

    uint8_t hdl[5] = {};
    // Clear CTR0 before reading I2C_STATUS like DSView / DscopeSource.open():
    // DSView may leave CTR0 in a special state that corrupts this read.
    const uint8_t zeroCtr0 = 0;
    if (device.ctlWrite(CtlDest::I2cReg, 0x70, &zeroCtr0, 1) < 0) {
        std::fprintf(stderr, "error: failed to clear CTR0 before HDL check\n");
        return 1;
    }
    if (device.ctlRead(CtlDest::I2cStatus, 0, hdl, sizeof(hdl)) != static_cast<int>(sizeof(hdl)) ||
        hdl[kHdlVersionAddr] != kExpectedHdlVersion) {
        std::fprintf(stderr, "error: HDL version mismatch (got 0x%02X, need 0x%02X)\n",
                     hdl[kHdlVersionAddr], kExpectedHdlVersion);
        return 1;
    }
    std::printf("HDL version: 0x%02X\n", hdl[kHdlVersionAddr]);

    const uint32_t divider = computeSampleDivider(static_cast<uint64_t>(kDsoModeMaxSampleRateHz),
                                                  options.sampleRateHz, 2);
    const uint64_t actualSamples = (options.samples + 1023ULL) & ~1023ULL;
    std::printf("Config: %llu Sa/s, %llu samples/ch, %u mV/div, offset=%u, divider=%u\n",
                static_cast<unsigned long long>(options.sampleRateHz),
                static_cast<unsigned long long>(options.samples), options.vdivMv, options.offset,
                divider);
    std::printf("Note: default front-end tables are used (EEPROM calibration/zero tuning not applied).\n");

    if (!configureDso(device, options, divider, error)) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return 1;
    }
    const DslSetting setting = buildSetting(options, divider, actualSamples);
    if (!arm(device, setting, error)) {
        std::fprintf(stderr, "error: ARM failed: %s\n", error.c_str());
        return 1;
    }
    std::printf("ARM ok (setting %zu bytes, BULK_WR value %zu)\n", sizeof(DslSetting),
                sizeof(DslSetting) / sizeof(uint16_t));

    // Reference code re-sends channel vdiv/offset after ARM.
    const uint32_t vgain = vgainForVdiv(options.vdivMv);
    for (int ch = 0; ch < 2; ++ch) {
        device.dsoCommand(0x08ULL + (static_cast<uint64_t>(ch) << 7) + vgain);
        device.dsoCommand(makeOffsetCommand(ch, options.offset));
    }

    const size_t bufferSize = static_cast<size_t>(alignUp(actualSamples * 2 + kUsb2HeaderSize, 512));
    std::vector<uint8_t> triggerBuffer(kUsb2HeaderSize, 0);
    std::vector<uint8_t> data(bufferSize, 0);

    if (!device.writeByte(CtlDest::Start, 0)) {
        std::fprintf(stderr, "error: START failed\n");
        return 1;
    }
    int got = 0;
    if (!device.bulkIn(triggerBuffer.data(), static_cast<int>(triggerBuffer.size()), got, error, 5000)) {
        std::fprintf(stderr, "error: trigger header read failed: %s\n", error.c_str());
        return 1;
    }
    TriggerPosition trigger{};
    std::memcpy(&trigger, triggerBuffer.data(), sizeof(trigger));
    std::printf("Trigger header: got=%d check_id=0x%08X\n", got, trigger.checkId);
    if (trigger.checkId != kTriggerCheckId) {
        std::fprintf(stderr, "error: bad trigger header check id\n");
        return 1;
    }
    if (!device.bulkIn(data.data(), static_cast<int>(data.size()), got, error, 10000)) {
        std::fprintf(stderr, "error: data read failed: %s\n", error.c_str());
        return 1;
    }
    std::printf("Data packet: got=%d bytes (expected %zu)\n", got, bufferSize);

    const DsoMetadata metadata =
        parseMetadata(data.data(), static_cast<size_t>(got), actualSamples, 2);
    if (!metadata.valid) {
        std::fprintf(stderr, "error: no valid DSO metadata block (pkt=0x%04X)\n", metadata.packetId);
        return 1;
    }
    std::printf("Metadata: pkt=0x%04X vlen=%u divider=%u trig_ch=%u trig_off=%u "
                "stream=%d measure_valid=%d tog=%d\n",
                metadata.packetId, metadata.vlen, metadata.sampleDivider, metadata.triggerChannel,
                metadata.triggerOffset, metadata.streamMode ? 1 : 0, metadata.measureValid ? 1 : 0,
                metadata.dividerToggle ? 1 : 0);
    std::printf("HW offsets (uncalibrated): ch0=%u ch1=%u | raw min/max: ch0[%u,%u] ch1[%u,%u]\n",
                metadata.hwOffset0, metadata.hwOffset1, metadata.ch0Min, metadata.ch0Max,
                metadata.ch1Min, metadata.ch1Max);
    if (metadata.sampleDivider != divider) {
        std::fprintf(stderr, "error: sample divider mismatch (packet %u, expected %u)\n",
                     metadata.sampleDivider, divider);
        return 1;
    }

    const uint64_t sampleCount = decodedSampleCount(metadata, options.samples, 2);
    const size_t firstSample = metadata.triggerOffset;
    if (sampleCount == 0 || (firstSample + sampleCount) * 2 > data.size() ||
        (firstSample + sampleCount) * 2 >
            std::min<size_t>(static_cast<size_t>(got), static_cast<size_t>(actualSamples * 2))) {
        std::fprintf(stderr, "error: sample region out of bounds\n");
        return 1;
    }

    std::vector<uint8_t> ch0(static_cast<size_t>(sampleCount));
    std::vector<uint8_t> ch1(static_cast<size_t>(sampleCount));
    for (uint64_t i = 0; i < sampleCount; ++i) {
        ch0[static_cast<size_t>(i)] = data[2 * (firstSample + i)];
        ch1[static_cast<size_t>(i)] = data[2 * (firstSample + i) + 1];
    }

    auto summarize = [&](const std::vector<uint8_t>& samples, int channel) {
        uint8_t lo = 255;
        uint8_t hi = 0;
        double sum = 0.0;
        double sumSq = 0.0;
        uint64_t transitions = 0;
        uint64_t lastEdge = 0;
        std::vector<uint64_t> edges;
        for (size_t i = 0; i < samples.size(); ++i) {
            const uint8_t v = samples[i];
            lo = std::min(lo, v);
            hi = std::max(hi, v);
            sum += v;
            sumSq += static_cast<double>(v) * v;
            if (i > 0 && std::abs(static_cast<int>(v) - static_cast<int>(samples[i - 1])) > 20) {
                ++transitions;
                if (edges.empty() || i - lastEdge > 8) {
                    edges.push_back(i);
                    lastEdge = i;
                }
            }
        }
        const double mean = sum / static_cast<double>(samples.size());
        const double rms = std::sqrt(sumSq / static_cast<double>(samples.size()));
        std::printf("Channel %d: raw min=%u max=%u mean=%.2f rms=%.2f transitions=%llu",
                    channel, lo, hi, mean, rms, static_cast<unsigned long long>(transitions));
        if (edges.size() >= 3) {
            // Consecutive edges of a square wave are half a period apart, so the
            // full-period estimate is twice the average edge spacing.
            const double spacingSamples =
                static_cast<double>(edges.back() - edges.front()) / static_cast<double>(edges.size() - 1);
            std::printf(" edge_spacing=%.1f samples (~%.3f Hz square)", spacingSamples,
                        0.5 * static_cast<double>(options.sampleRateHz) / spacingSamples);
        }
        std::printf("\n");
    };
    summarize(ch0, 0);
    summarize(ch1, 1);

    if (!options.csvPath.empty()) {
        std::ofstream csv(options.csvPath, std::ios::binary);
        if (!csv) {
            std::fprintf(stderr, "error: cannot write CSV: %s\n", options.csvPath.c_str());
            return 1;
        }
        csv << "sample,time_s,ch0_raw,ch1_raw\n";
        for (uint64_t i = 0; i < sampleCount; ++i) {
            csv << i << ','
                << static_cast<double>(i) / static_cast<double>(options.sampleRateHz) << ','
                << static_cast<unsigned>(ch0[static_cast<size_t>(i)]) << ','
                << static_cast<unsigned>(ch1[static_cast<size_t>(i)]) << '\n';
        }
        std::printf("Raw samples written to %s\n", options.csvPath.c_str());
    }

    std::printf("Probe finished successfully.\n");
    return 0;
}
