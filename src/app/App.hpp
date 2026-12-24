#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <SDL3/SDL.h>

#include "smoothview/render/RenderBackend.hpp"
#include "smoothview/waveform/Waveform.hpp"

namespace sv {

struct ScheduledInput {
    int frame = 1;
    SDL_Event event{};
};

struct AppOptions {
    std::string screenshotPath;
    int screenshotFrames = 0;
    bool startPaused = false;

    /// Deterministic input injection for automated UI tests. Events are pushed
    /// into SDL's queue right before polling on the given frame index.
    std::vector<ScheduledInput> scheduledInputs;
};

/// Read-only state snapshot used by automated interaction tests.
struct AppDebugState {
    Viewport view;
    int selected = -1;
    int hoveredChannel = -1;
    bool dragging = false;
    bool running = false;
    uint64_t captureId = 0;
    double sampleRate = 0.0;
    std::vector<double> channelOffsets;
    std::vector<bool> channelEnabled;
    Rect plot;
    bool shiftDown = false;
    bool ctrlDown = false;
};

class App {
public:
    App(RenderBackend& backend, SDL_Window* window, AppOptions options);
    ~App();

    App(const App&) = delete;
    App& operator=(const App&) = delete;

    /// Runs the application loop. Returns a process exit code.
    int run();

    /// Snapshot of view and interaction state (for tests and diagnostics).
    AppDebugState debugState() const;

private:
    enum class CursorKind { Default, Pointer, Grab, NSResize, EWResize, Crosshair };
    enum class DragMode { None, Pan, MoveChannel, OverviewMove, OverviewLeft, OverviewRight };
    enum class Action {
        None,
        RunToggle,
        SingleShot,
        FitX,
        FitY,
        ResetView,
        SelectChannel,
        ToggleChannel
    };

    struct HitTarget {
        Action action = Action::None;
        int channel = -1;
        Rect rect;
    };

    struct Layout {
        int windowW = 0;
        int windowH = 0;
        Rect topBar;
        Rect statusBar;
        Rect sidebar;
        Rect canvasCard;
        Rect plot;
        Rect xAxis;
        Rect yAxis;
        Rect overview;
        Rect overviewHeader;
        Rect controlsCard;
        bool showControls = false;
        bool compactChannels = false;
        float channelCardH = 84.0f;
        float channelGap = 8.0f;
        float metricsCardH = 150.0f;
        Rect metricsCard;
    };

    struct ButtonVisual {
        bool hovered = false;
        bool pressed = false;
    };

    // Frame lifecycle
    void handleEvent(const SDL_Event& event);
    void handleMouseDown(const SDL_MouseButtonEvent& event);
    void handleMouseUp(const SDL_MouseButtonEvent& event);
    void handleMouseMotion(const SDL_MouseMotionEvent& event);
    void handleMouseWheel(const SDL_MouseWheelEvent& event);
    void handleKeyDown(const SDL_KeyboardEvent& event);
    void update(uint64_t nowNs);
    void drawFrame(uint64_t nowNs);
    void updateCursor();

    // Layout and drawing
    Layout computeLayout() const;
    void drawBackground();
    void drawTopBar(const Layout& layout, uint64_t nowNs);
    void drawSidebar(const Layout& layout);
    void drawChannelCard(const Layout& layout, int index, const Rect& card, uint64_t nowNs);
    void drawMeasurements(const Layout& layout);
    void drawQuickControls(const Layout& layout);
    void drawCanvas(const Layout& layout, uint64_t nowNs);
    void drawPlot(const Layout& layout);
    void drawAxesAndGrid(const Layout& layout);
    void drawWaveforms(const Layout& layout);
    void drawHoverOverlay(const Layout& layout);
    void drawOverview(const Layout& layout);
    void drawStatusBar(const Layout& layout, uint64_t nowNs);

    // Small widgets
    void drawEyeIcon(Vec2 center, Color color, bool enabled, bool hovered);
    void drawGrip(Vec2 center, Color color);
    void drawPlayIcon(Vec2 center, Color color);
    void drawPauseIcon(Vec2 center, Color color);
    void drawSingleIcon(Vec2 center, Color color);
    void drawLogo(Vec2 center, float size);
    void drawChip(const Rect& rect, std::string_view label, Color dotColor, Color textColor,
                  Color background, Color borderColor);
    ButtonVisual buttonVisual(const Rect& rect, Action action, int channel = -1) const;
    void drawTextButton(const Rect& rect, std::string_view label, Action action, bool primary,
                        int channel = -1);
    void addTarget(Action action, const Rect& rect, int channel = -1);

    // Text helpers
    TextStyle sans(float size, Color color,
                   FontWeight weight = FontWeight::Regular,
                   HAlign hAlign = HAlign::Left,
                   VAlign vAlign = VAlign::Top) const;
    TextStyle mono(float size, Color color,
                   FontWeight weight = FontWeight::Medium,
                   HAlign hAlign = HAlign::Left,
                   VAlign vAlign = VAlign::Top) const;
    float capsWidth(std::string_view text, float size, FontWeight weight, float spacing) const;
    void drawCaps(std::string_view text, float x, float y, float size, Color color,
                  FontWeight weight = FontWeight::SemiBold, HAlign hAlign = HAlign::Left,
                  VAlign vAlign = VAlign::Top, float spacing = 1.15f);
    void drawText(std::string_view text, float x, float y, const TextStyle& style);

    // Interaction helpers
    bool mouseIn(const Rect& rect) const;
    const HitTarget* targetAt(Vec2 point) const;
    void activateTarget(const HitTarget& target);
    int hitTestChannel(Vec2 point) const;
    void advanceDemoFrame();
    void swapCapture(const std::shared_ptr<Capture>& next, bool preserveDisplayState);
    void copyDisplayState(const Capture& from, Capture& to) const;
    Viewport defaultView() const;
    void fitX();
    void fitY(bool visibleOnly);
    void resetView();
    void zoomX(double factor, float anchorX);
    void zoomY(double factor, float anchorY);
    void panXByPixels(float dx);
    void clampView();
    void recomputeMeasurements();
    std::pair<double, double> overviewYRange() const;
    Rect overviewViewportRect(const Layout& layout) const;
    double overviewTimeAtX(const Layout& layout, float x) const;

    // Formatting helpers
    std::string formatSi(double value, std::string_view unit, int decimals, bool showSign = false) const;

    RenderBackend& backend_;
    SDL_Window* window_ = nullptr;
    AppOptions options_;

    std::vector<std::shared_ptr<Capture>> frames_;
    std::shared_ptr<Capture> capture_;
    size_t frameIndex_ = 0;

    Viewport view_;
    int selected_ = 0;
    int hoveredChannel_ = -1;
    Measurements selectedMeasurements_;
    bool statsDirty_ = true;
    bool captureMeasurements_ = true; // true when metrics reflect current capture/view

    bool running_ = true;
    bool shiftDown_ = false;
    bool ctrlDown_ = false;
    uint64_t nextAcquireNs_ = 0;
    uint64_t lastAcquireNs_ = 0;
    uint64_t startNs_ = 0;
    double fps_ = 60.0;

    Vec2 mouse_{-1000.0f, -1000.0f};
    bool mouseDown_ = false;
    Vec2 dragStartMouse_{};
    DragMode dragMode_ = DragMode::None;
    int dragChannel_ = -1;
    Viewport dragStartView_{};
    double dragStartOffset_ = 0.0;
    bool dragMoved_ = false;

    Action activeAction_ = Action::None;
    int activeChannel_ = -1;
    std::vector<HitTarget> hitTargets_;
    Layout lastLayout_;
    bool hasLayout_ = false;

    CursorKind cursorKind_ = CursorKind::Default;
    SDL_Cursor* cursors_[6] = {};

    bool quit_ = false;
    bool screenshotTaken_ = false;
    int frameCounter_ = 0;
    uint64_t previousFrameNs_ = 0;
};

} // namespace sv
