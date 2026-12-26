#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

#include "app/App.hpp"
#include "render/sdl/SdlRenderBackend.hpp"
#ifdef SMOOTHVIEW_HAVE_LIBUSB
#include "smoothview/hardware/DscopeProtocol.hpp"
#include "hardware/DscopeSource.hpp"
#endif

namespace {

constexpr const char* kVersion = "0.7.16";

struct CommandLine {
    int width = 1500;
    int height = 940;
    bool allowSoftware = false;
    bool startPaused = false;
    bool noDialog = false;
    std::string screenshotPath;
    int screenshotFrames = 2;
    int screenshotDelayMs = 0;

    std::string source = "dscope";
    std::string channels = "2";
    std::string bitstreamPath;
    uint64_t sampleRateHz = 25'000'000;
    uint64_t samplesPerChannel = 262'144;
    int vdivMv = 1000;
    int offset = 128;
};

void printUsage() {
    std::printf(
        "SmoothView %s — direct-manipulation DSCope oscilloscope UI\n"
        "\n"
        "Usage: SmoothView [options]\n"
        "  --width N                 Initial window width (default 1500)\n"
        "  --height N                Initial window height (default 940)\n"
        "  --allow-software          Allow SDL's software renderer as a last resort\n"
        "  --paused                  Capture and show the first frame, then stay paused\n"
        "  --source dscope           Capture source (only real DSCope hardware is supported)\n"
        "  --channels 2|ch0|ch1      Capture mode (default 2; ch0/ch1 = single-channel 2 Mpts)\n"
        "  --bitstream PATH          Optional FPGA bitstream override (bundled firmware used by default)\n"
        "  --rate HZ                 Sample rate/ch (default 25000000; 100 MHz dual / 200 MHz single)\n"
        "  --samples N               Samples/ch (default 262144; max 1 Mpts dual / 2 Mpts single)\n"
        "  --vdiv MV                 DSCope vertical scale in mV/div (default 1000)\n"
        "  --offset N                DSCope front-end offset code 0..255 (default 128)\n"
        "  --screenshot FILE.bmp     Render the UI, save a BMP screenshot and exit\n"
        "  --frames N                Frames to render before --screenshot (default 2)\n"
        "  --screenshot-delay-ms N   Keep the loop paced for N ms before screenshotting\n"
        "  --no-dialog               Do not show the graphical device-error dialog\n"
        "  --version                 Print version and exit\n"
        "  --help                    Show this help\n"
        "\n"
        "Canvas controls:\n"
        "  Wheel                     Zoom the time (X) axis around the pointer\n"
        "  Shift + wheel             Zoom the voltage (Y) axis around the pointer\n"
        "  Ctrl  + wheel             Zoom both axes\n"
        "  Wheel over the Y axis     Zoom voltage; over the X axis zooms time\n"
        "  Drag empty canvas         Pan time and voltage together\n"
        "  Drag a trace              Select it and move that channel vertically\n"
        "  Drag overview window      Move the visible time window; drag its edges to resize\n"
        "  Double-click canvas       Reset the view\n"
        "  Wheel time zoom           Auto-select hardware sample rate after zoom settles\n"
        "  AUTO button / A key       Auto range record window and V/div\n"
        "\n"
        "Keyboard:\n"
        "  Space  run / pause      S  single shot       1-4  select channel\n"
        "  A  auto range           X  fit time          Y    fit voltage\n"
        "  R  reset view           F  FFT mode          Esc  deselect channel\n"
        "  +/-  zoom time\n",
        kVersion);
}

bool parseInt(const char* text, int& out) {
    if (!text || !*text) {
        return false;
    }
    errno = 0;
    char* end = nullptr;
    const long value = std::strtol(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0' || value < 0 || value > 20000) {
        return false;
    }
    out = static_cast<int>(value);
    return true;
}

bool parseU64(const char* text, uint64_t& out) {
    if (!text || !*text) {
        return false;
    }
    errno = 0;
    char* end = nullptr;
    const unsigned long long value = std::strtoull(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0') {
        return false;
    }
    out = static_cast<uint64_t>(value);
    return true;
}

bool isSupportedVdiv(uint64_t mv) {
    return mv == 10 || mv == 20 || mv == 50 || mv == 100 || mv == 200 || mv == 500 ||
           mv == 1000 || mv == 2000;
}

bool parseArgs(int argc, char** argv, CommandLine& options) {
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            printUsage();
            std::exit(0);
        }
        if (arg == "--version") {
            std::printf("SmoothView %s\n", kVersion);
            std::exit(0);
        }
        if (arg == "--allow-software") {
            options.allowSoftware = true;
        } else if (arg == "--paused") {
            options.startPaused = true;
        } else if (arg == "--no-dialog") {
            options.noDialog = true;
        } else if (arg == "--width" || arg == "--height" || arg == "--frames" ||
                   arg == "--screenshot" || arg == "--screenshot-delay-ms" ||
                   arg == "--source" || arg == "--channels" || arg == "--bitstream" || arg == "--rate" ||
                   arg == "--samples" || arg == "--vdiv" || arg == "--offset") {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "SmoothView: %s requires a value\n", arg.c_str());
                return false;
            }
            const char* value = argv[++i];
            if (arg == "--screenshot") {
                options.screenshotPath = value;
            } else if (arg == "--source") {
                options.source = value;
            } else if (arg == "--channels") {
                options.channels = value;
            } else if (arg == "--bitstream") {
                options.bitstreamPath = value;
            } else if (arg == "--width" || arg == "--height" || arg == "--frames" ||
                       arg == "--screenshot-delay-ms") {
                int number = 0;
                if (!parseInt(value, number)) {
                    std::fprintf(stderr, "SmoothView: invalid value for %s: %s\n", arg.c_str(),
                                 value);
                    return false;
                }
                if (arg == "--width") {
                    options.width = number;
                } else if (arg == "--height") {
                    options.height = number;
                } else if (arg == "--frames") {
                    options.screenshotFrames = number;
                } else {
                    options.screenshotDelayMs = number;
                }
            } else {
                uint64_t number = 0;
                if (!parseU64(value, number)) {
                    std::fprintf(stderr, "SmoothView: invalid value for %s: %s\n", arg.c_str(),
                                 value);
                    return false;
                }
                if (arg == "--rate") {
                    options.sampleRateHz = number;
                } else if (arg == "--samples") {
                    options.samplesPerChannel = number;
                } else if (arg == "--vdiv") {
                    options.vdivMv = static_cast<int>(number);
                } else {
                    options.offset = static_cast<int>(number);
                }
            }
        } else {
            std::fprintf(stderr, "SmoothView: unknown option: %s\n", arg.c_str());
            return false;
        }
    }
    if (options.width < 800 || options.height < 600) {
        std::fprintf(stderr, "SmoothView: window size must be at least 800x600\n");
        return false;
    }
    if (options.source != "dscope") {
        std::fprintf(stderr,
                     "SmoothView: only --source dscope (real DSCope hardware) is supported; "
                     "the simulated demo source has been removed\n");
        return false;
    }
    const bool singleChannel = options.channels == "ch0" || options.channels == "ch1";
    if (options.channels != "2" && !singleChannel) {
        std::fprintf(stderr, "SmoothView: --channels must be 2, ch0 or ch1\n");
        return false;
    }
    const uint64_t maxRate = singleChannel ? 200'000'000ULL : 100'000'000ULL;
    if (options.sampleRateHz < 10'000 || options.sampleRateHz > maxRate) {
        std::fprintf(stderr, "SmoothView: --rate must be between 10 kHz and %s MHz\n",
                     singleChannel ? "200" : "100");
        return false;
    }
    const uint64_t maxSamples = singleChannel ? 2'000'000 : 1'000'000;
    if (options.samplesPerChannel < 1024 || options.samplesPerChannel % 1024 != 0 ||
        options.samplesPerChannel > maxSamples) {
        std::fprintf(stderr,
                     "SmoothView: --samples must be a multiple of 1024 in [1024, %llu]\n",
                     static_cast<unsigned long long>(maxSamples));
        return false;
    }
    if (!isSupportedVdiv(static_cast<uint64_t>(options.vdivMv))) {
        std::fprintf(stderr,
                     "SmoothView: --vdiv must be one of 10,20,50,100,200,500,1000,2000\n");
        return false;
    }
    if (options.offset < 0 || options.offset > 255) {
        std::fprintf(stderr, "SmoothView: --offset must be in [0, 255]\n");
        return false;
    }
    return true;
}

bool stderrIsTerminal() {
#ifdef _WIN32
    return _isatty(_fileno(stderr)) != 0;
#else
    return isatty(STDERR_FILENO) != 0;
#endif
}

bool promptHardwareRetry(const std::string& details) {
    const SDL_MessageBoxButtonData buttons[] = {
        {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Quit"},
        {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "Retry"},
    };
    const std::string message =
        "SmoothView could not open the DSCope U2P20 oscilloscope.\n\n"
        "Check that the oscilloscope is connected by USB and is not in use by another "
        "application (for example DSView), then click Retry.\n\n"
        "Details: " + details;
    SDL_MessageBoxData data{};
    data.flags = SDL_MESSAGEBOX_ERROR;
    data.window = nullptr;
    data.title = "SmoothView - Oscilloscope not connected";
    data.message = message.c_str();
    data.numbuttons = 2;
    data.buttons = buttons;
    data.colorScheme = nullptr;
    int buttonId = 0;
    if (!SDL_ShowMessageBox(&data, &buttonId)) {
        std::fprintf(stderr, "SmoothView: could not show error dialog: %s\n", SDL_GetError());
        return false;
    }
    return buttonId == 1;
}

} // namespace

int main(int argc, char** argv) {
    CommandLine options;
    if (!parseArgs(argc, argv, options)) {
        return 2;
    }

    const bool screenshotMode = !options.screenshotPath.empty();

    SDL_SetAppMetadata("SmoothView", kVersion, "dev.smoothview.app");
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        std::fprintf(stderr, "SmoothView: SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }

    // Acquire real hardware data before creating the main window. There is no
    // simulated-signal fallback; failures are reported to stderr and, when
    // launched from the desktop menu (no terminal), via a Retry/Quit dialog so
    // a missing oscilloscope never leaves the launcher looking hung.
    const char* noDialogEnv = std::getenv("SMOOTHVIEW_NO_DIALOG");
    const bool dialogDisabled = options.noDialog ||
                                (noDialogEnv && noDialogEnv[0] != '\0' && std::string(noDialogEnv) != "0");
    const bool canPrompt = !screenshotMode && !dialogDisabled && !stderrIsTerminal();
    std::shared_ptr<sv::CaptureSource> captureSource;
    std::shared_ptr<sv::Capture> initialCapture;
    sv::CaptureRequest initialRequest;
#ifdef SMOOTHVIEW_HAVE_LIBUSB
    sv::DscopeConfig config;
    config.bitstreamPath = options.bitstreamPath.empty()
                               ? sv::dscope::resolveBitstreamPath("", argc > 0 ? argv[0] : "")
                               : options.bitstreamPath;
    config.sampleRateHz = options.sampleRateHz;
    config.samplesPerChannel = options.samplesPerChannel;
    config.vdivMv = static_cast<uint16_t>(options.vdivMv);
    config.offset = static_cast<uint16_t>(options.offset);
    initialRequest.vdivMv = config.vdivMv;
    initialRequest.sampleRateHz = config.sampleRateHz;
    initialRequest.samplesPerChannel = config.samplesPerChannel;
    initialRequest.channels[0].vdivMv = config.vdivMv;
    initialRequest.channels[1].vdivMv = config.vdivMv;
    initialRequest.channels[0].offsetCode = config.offset;
    initialRequest.channels[1].offsetCode = config.offset;
    if (options.channels == "ch0") {
        initialRequest.channelMask = 0x01;
    } else if (options.channels == "ch1") {
        initialRequest.channelMask = 0x02;
    } else {
        initialRequest.channelMask = 0x03;
    }
    for (;;) {
        auto source = std::make_shared<sv::DscopeSource>(config);
        std::string sourceError;
        if (!source->open(&sourceError)) {
            std::fprintf(stderr, "SmoothView: DSCope U2P20 unavailable: %s\n",
                         sourceError.c_str());
            if (canPrompt && promptHardwareRetry(sourceError)) {
                continue;
            }
            SDL_Quit();
            return 1;
        }
        initialCapture = source->acquire(initialRequest, &sourceError);
        if (!initialCapture) {
            std::fprintf(stderr, "SmoothView: DSCope initial capture failed: %s\n",
                         sourceError.c_str());
            if (canPrompt && promptHardwareRetry(sourceError)) {
                continue;
            }
            SDL_Quit();
            return 1;
        }
        captureSource = source;
        break;
    }
    std::printf("Source: DSCope U2P20 | %llu Sa/s | %llu samples/ch | %d mV/div | offset %d\n",
                static_cast<unsigned long long>(config.sampleRateHz),
                static_cast<unsigned long long>(config.samplesPerChannel), config.vdivMv,
                config.offset);
    std::printf("Note: EEPROM front-end tables are used when available; automatic zero tuning is "
                "not applied yet (voltage accuracy experimental).\n");
#else
    (void)options;
    std::fprintf(stderr,
                 "SmoothView: this build has no DSCope hardware capture source (libusb-1.0 was "
                 "not found at configure time). Simulated demo waveforms are no longer included.\n");
    SDL_Quit();
    return 1;
#endif
    SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (screenshotMode) {
        flags |= SDL_WINDOW_HIDDEN;
    }
    SDL_Window* window = SDL_CreateWindow("SmoothView - Oscilloscope", options.width,
                                          options.height, flags);
    if (!window) {
        std::fprintf(stderr, "SmoothView: SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }
    SDL_SetWindowMinimumSize(window, 1120, 720);
    if (!screenshotMode) {
        SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
    }

    std::string error;
    auto backend = sv::SdlRenderBackend::create(window, options.allowSoftware, &error);
    if (!backend) {
        std::fprintf(stderr, "SmoothView: %s\n", error.c_str());
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 1;
    }

    std::printf("SmoothView %s | renderer: %s\n", kVersion, backend->driverDetails().c_str());
    std::fflush(stdout);
    std::fflush(stderr);

    if (!screenshotMode) {
        SDL_ShowWindow(window);
    }

    sv::AppOptions appOptions;
    appOptions.screenshotPath = options.screenshotPath;
    appOptions.screenshotFrames = options.screenshotFrames;
    appOptions.screenshotDelayMs = options.screenshotDelayMs;
    appOptions.startPaused = options.startPaused;
    appOptions.captureSource = captureSource;
    appOptions.initialCapture = initialCapture;
    appOptions.captureRequest = initialRequest;

    int exitCode = 0;
    try {
        sv::App app(*backend, window, appOptions);
        exitCode = app.run();
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "SmoothView: fatal: %s\n", ex.what());
        exitCode = 1;
    }

    appOptions.captureSource.reset();
    appOptions.initialCapture.reset();
    captureSource.reset();
    initialCapture.reset();

    if (exitCode == 0 && screenshotMode) {
        std::printf("Screenshot saved to %s\n", options.screenshotPath.c_str());
    }

    backend.reset();
    SDL_DestroyWindow(window);
    SDL_Quit();
    return exitCode;
}
