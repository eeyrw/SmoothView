#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

#include "app/App.hpp"
#include "render/sdl/SdlRenderBackend.hpp"

namespace {

constexpr const char* kVersion = "0.1.0";

struct CommandLine {
    int width = 1500;
    int height = 940;
    bool allowSoftware = false;
    bool startPaused = false;
    std::string screenshotPath;
    int screenshotFrames = 2;
};

void printUsage() {
    std::printf(
        "SmoothView %s — direct-manipulation oscilloscope waveform UI\n"
        "\n"
        "Usage: SmoothView [options]\n"
        "  --width N                 Initial window width (default 1500)\n"
        "  --height N                Initial window height (default 940)\n"
        "  --allow-software          Allow SDL's software renderer as a last resort\n"
        "  --paused                  Start with acquisition paused\n"
        "  --screenshot FILE.bmp     Render the UI, save a BMP screenshot and exit\n"
        "  --frames N                Frames to render before --screenshot (default 2)\n"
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
        "\n"
        "Keyboard:\n"
        "  Space  run / pause      S  single shot       1-4  select channel\n"
        "  X  fit time             Y  fit voltage       R    reset view\n"
        "  Esc  deselect channel   +/-  zoom time       Ctrl+C quit\n",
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
        } else if (arg == "--width" || arg == "--height" || arg == "--frames" ||
                   arg == "--screenshot") {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "SmoothView: %s requires a value\n", arg.c_str());
                return false;
            }
            const char* value = argv[++i];
            if (arg == "--screenshot") {
                options.screenshotPath = value;
            } else {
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
                } else {
                    options.screenshotFrames = number;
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
    return true;
}

} // namespace

int main(int argc, char** argv) {
    CommandLine options;
    if (!parseArgs(argc, argv, options)) {
        return 2;
    }

    SDL_SetAppMetadata("SmoothView", kVersion, "dev.smoothview.app");
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        std::fprintf(stderr, "SmoothView: SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }

    const bool screenshotMode = !options.screenshotPath.empty();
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

    if (!screenshotMode) {
        SDL_ShowWindow(window);
    }

    sv::AppOptions appOptions;
    appOptions.screenshotPath = options.screenshotPath;
    appOptions.screenshotFrames = options.screenshotFrames;
    appOptions.startPaused = options.startPaused;

    int exitCode = 0;
    try {
        sv::App app(*backend, window, appOptions);
        exitCode = app.run();
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "SmoothView: fatal: %s\n", ex.what());
        exitCode = 1;
    }

    if (exitCode == 0 && screenshotMode) {
        std::printf("Screenshot saved to %s\n", options.screenshotPath.c_str());
    }

    backend.reset();
    SDL_DestroyWindow(window);
    SDL_Quit();
    return exitCode;
}
