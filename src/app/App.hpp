#pragma once

#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <SDL3/SDL.h>

#include "smoothview/render/RenderBackend.hpp"
#include "smoothview/waveform/Analysis.hpp"
#include "smoothview/waveform/CaptureSource.hpp"
#include "smoothview/waveform/Waveform.hpp"

namespace sv {

struct ScheduledInput {
    int frame = 1;
    SDL_Event event{};
};

struct AppOptions {
    std::string screenshotPath;
    int screenshotFrames = 0;
    int screenshotDelayMs = 0; // >0 keeps pacing the loop so live capture can be tested
    bool startPaused = false;
    /// Enables the debounced zoom-to-hardware timebase. Tests that only check
    /// view transforms can disable it so slow debug/sanitizer renders do not
    /// trigger an asynchronous recapture mid-scenario.
    bool autoTimebase = true;

    /// Deterministic input injection for automated UI tests. Events are pushed
    /// into SDL's queue right before polling on the given frame index.
    std::vector<ScheduledInput> scheduledInputs;

    /// Capture source (for example DSCope USB). A source is required: the
    /// simulated demo generator has been removed from the application.
    std::shared_ptr<CaptureSource> captureSource;
    std::shared_ptr<Capture> initialCapture;
    CaptureRequest captureRequest;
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
    double captureDuration = 0.0;
    size_t captureSamples = 0;
    std::vector<double> channelOffsets;
    std::vector<bool> channelEnabled;
    std::vector<std::string> channelNames;
    std::vector<bool> channelOutOfRangeHigh;
    std::vector<bool> channelOutOfRangeLow;
    std::vector<Measurements> channelMeasurements;
    int triggerChannel = -1;
    Rect plot;
    /// Screen-space columns of the per-channel voltage rulers (time view).
    std::vector<Rect> rulerRects;
    /// Channel-referenced voltage at plot center for each visible ruler. Tests
    /// use this to verify ruler/offset/pan synchronisation.
    std::vector<double> rulerCenterVoltages;
    bool shiftDown = false;
    bool ctrlDown = false;

    CaptureRequest request;
    std::string mathOp;
    bool fftMode = false;
    Viewport fftView;
    bool spectrumValid = false;
    double peakFrequency = 0.0;
    double peakDbv = 0.0;
    bool triggerDragActive = false;
    std::string fftWindow;
    bool fftAverage = false;
    size_t fftSize = 0;
    bool triggerWaiting = false;
    std::string sourceError;
    bool autoActive = false;
    bool autoHorizontal = false;
    bool autoVertical = false;
    int autoSteps = 0;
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
    enum class DragMode {
        None,
        Pan,
        MoveChannel,
        OverviewMove,
        OverviewLeft,
        OverviewRight,
        TriggerLevel,
        TriggerPosition
    };
    enum class PlotMode { Time, Fft };
    enum class Action {
        None,
        RunToggle,
        SingleShot,
        FitX,
        FitY,
        AutoSet,
        ResetView,
        ToggleFft,
        CycleFftWindow,
        ToggleFftAverage,
        SelectChannel,
        ToggleChannel,
        ToggleCoupling,
        VdivDown,
        VdivUp,
        SetCaptureMode,
        SetMathOp,
        SetTriggerSource,
        SetTriggerSlope,
        AdjustTriggerLevel,
        AutoTriggerLevel,
        FixClippedRange,
        AdjustHoldoff,
        AdjustMargin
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
        Rect mathRow;
        Rect triggerPanel;
        Rect controlsCard;
        bool showControls = false;
        bool compactChannels = false;
        float channelCardH = 84.0f;
        float channelGap = 0.0f;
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
    void drawMathRow(const Layout& layout);
    void drawTriggerPanel(const Layout& layout);
    void drawMeasurements(const Layout& layout);
    void drawQuickControls(const Layout& layout);
    void drawCanvas(const Layout& layout, uint64_t nowNs);
    void drawPlot(const Layout& layout);
    void drawAxesAndGrid(const Layout& layout);
    void drawWaveforms(const Layout& layout);
    void drawRangeWarnings(const Layout& layout);
    void drawTriggerOverlay(const Layout& layout);
    void drawHoverOverlay(const Layout& layout);
    void drawFftPlot(const Layout& layout);
    void drawFftAxesAndGrid(const Layout& layout);
    void drawOverview(const Layout& layout);
    void drawFftOverview(const Layout& layout);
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
    void drawChoiceChip(const Rect& rect, std::string_view label, bool active, Action action,
                        int channel, Color accent, bool enabled = true);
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
    std::vector<int> rulerChannelIndices() const;
    Rect rulerColumnRect(const Layout& layout, size_t rulerIndex, size_t rulerCount) const;
    int rulerChannelAt(const Layout& layout, Vec2 point) const;
    void startCaptureWorker();
    void stopCaptureWorker();
    void captureWorkerLoop();
    void requestHardwareCapture();
    bool pollCaptureResult(uint64_t nowNs);
    bool isCaptureBusy() const;
    void copyDisplayState(const Capture& from, Capture& to) const;
    void ensureMinMaxCache();
    void markConfigChanged(bool recapture);
    void applyMathChannel();
    void toggleFftMode();
    void recomputeSpectrum();
    void clampFftView();
    Viewport& activeView();
    const Viewport& activeView() const;
    int triggerChannelIndex() const;
    double triggerChannelOffset() const;
    int triggerSignalChannelIndex() const;
    double suggestedTriggerLevel() const;
    void setTriggerLevelToSignal();
    void fixClippedRanges();
    bool triggerSourceUsable(TriggerSource source) const;
    void stepChannelVdiv(int channel, int direction);

    Viewport defaultView() const;
    void autoSet();
    void startAuto();
    void cancelAuto();
    void evaluateAuto();
    int autoReferenceHardwareChannel() const;
    uint16_t autoTargetVdivForChannel(int hardwareChannel,
                                      const Channel& channel) const;
    void scheduleAutoTimebase();
    void applyAutoTimebase();
    void setCaptureMode(uint8_t mask);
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

    std::shared_ptr<Capture> capture_;
    std::shared_ptr<CaptureSource> captureSource_;
    std::string sourceError_;
    bool triggerWaiting_ = false;
    float pixelScale_ = 1.0f;
    std::vector<MinMaxTree> minMaxCache_;
    uint64_t minMaxCacheCaptureId_ = 0;

    // Request / configuration state. Every setting change bumps configVersion_;
    // worker results carry the version they were captured with so stale results
    // automatically trigger one more capture with the latest settings.
    CaptureRequest request_;
    uint64_t configVersion_ = 0;
    uint64_t appliedRequestVersion_ = 0;
    CaptureRequest pendingRequest_;
    uint64_t pendingRequestVersion_ = 0;
    bool forceRecapture_ = false;
    uint64_t pendingAutoFitVersion_ = 0;
    bool pendingAutoFit_ = false;
    double pendingViewSpanX_ = 0.0;
    uint64_t pendingViewSpanVersion_ = 0;
    uint64_t pendingVerticalFitVersion_ = 0;
    bool pendingVerticalFit_ = false;
    // Closed-loop Auto state: one horizontal / vertical / trigger adjustment
    // per freshly applied capture, like DSView's auto_set() but with explicit
    // per-channel target storage and convergence tracking.
    bool autoActive_ = false;
    bool autoHorizontal_ = false;
    bool autoVertical_ = false;
    bool autoVerticalOver_[2] = {false, false};
    int autoOverCount_[2] = {0, 0};
    uint64_t autoDeadlineNs_ = 0;
    uint64_t autoEvaluatedCaptureId_ = 0;
    uint64_t autoStepCount_ = 0;
    uint16_t autoTargetVdivMv_[2] = {0, 0};
    bool autoChannelDone_[2] = {false, false};
    uint16_t lastAutoVdivMv_[2] = {0, 0};
    bool autoTimebasePending_ = false;
    uint64_t autoTimebaseDeadlineNs_ = 0;
    double lastAutoTimebaseSpanX_ = 0.0;

    // Asynchronous hardware capture. The worker thread is the only thread that
    // calls captureSource_->acquire() once the UI loop has started; results are
    // handed back to the UI thread and applied only between drag gestures.
    std::thread captureWorker_;
    mutable std::mutex captureMutex_;
    std::condition_variable captureCv_;
    bool captureWorkerStop_ = false;
    bool captureRequested_ = false;
    bool captureInFlight_ = false;
    bool captureResultReady_ = false;
    std::shared_ptr<Capture> captureResult_;
    std::string captureResultError_;
    CaptureFailure captureResultFailure_ = CaptureFailure::None;
    uint64_t captureResultVersion_ = 0;

    Viewport view_;
    PlotMode plotMode_ = PlotMode::Time;
    int selected_ = 0;
    int hoveredChannel_ = -1;
    std::vector<Measurements> channelMeasurements_;
    bool statsDirty_ = true;

    // Math channel
    MathOp mathOp_ = MathOp::Off;
    double mathOffset_ = 0.0;
    bool mathEnabled_ = true;

    // Spectrum / FFT view
    SpectrumResult spectrum_;
    Viewport fftView_{-1.0, 1.0, -150.0, 10.0};
    bool spectrumDirty_ = true;
    bool fftAutoView_ = true;
    SpectrumWindow fftWindow_ = SpectrumWindow::Hann;
    bool fftAverage_ = false;
    std::string spectrumContext_;

    // Trigger drag overlay hit boxes (rebuilt every frame)
    Rect triggerLevelHit_;
    Rect triggerPositionHit_;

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
    double dragStartTriggerLevel_ = 0.0;
    int dragStartTriggerPosition_ = 50;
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
