#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "smoothview/core/Types.hpp"

namespace sv {

enum class FontFace { Sans, Mono };
enum class FontWeight { Regular, Medium, SemiBold, Bold };
enum class HAlign { Left, Center, Right };
enum class VAlign { Top, Middle, Bottom };

struct TextStyle {
    FontFace face = FontFace::Sans;
    FontWeight weight = FontWeight::Regular;
    float size = 13.0f;
    Color color = Color::fromHex(0xE8EEF8);
    HAlign hAlign = HAlign::Left;
    VAlign vAlign = VAlign::Top;
};

/// Small, backend-neutral 2D vector drawing interface.
///
/// The application speaks in logical pixels. The backend is responsible for
/// mapping logical pixels to the render target (including HiDPI scaling) and
/// for anti-aliased primitives.
class RenderBackend {
public:
    virtual ~RenderBackend() = default;

    virtual std::string name() const = 0;
    virtual std::string driverDetails() const { return {}; }

    virtual void beginFrame(int logicalWidth, int logicalHeight, float pixelScale) = 0;
    virtual void endFrame() = 0;

    virtual void clear(Color color) = 0;

    virtual void fillRect(const Rect& rect, Color color) = 0;
    virtual void strokeRect(const Rect& rect, Color color, float thickness = 1.0f) = 0;
    virtual void fillRoundedRect(const Rect& rect, float radius, Color color) = 0;
    virtual void strokeRoundedRect(const Rect& rect, float radius, Color color,
                                   float thickness = 1.0f) = 0;
    virtual void fillVerticalGradient(const Rect& rect, float radius, Color top, Color bottom) = 0;

    virtual void fillCircle(Vec2 center, float radius, Color color) = 0;
    virtual void strokeCircle(Vec2 center, float radius, Color color, float thickness = 1.0f) = 0;
    virtual void fillTriangle(Vec2 a, Vec2 b, Vec2 c, Color color) = 0;

    virtual void drawLine(Vec2 a, Vec2 b, Color color, float thickness = 1.0f) = 0;
    virtual void drawPolyline(const std::vector<Vec2>& points, Color color, float thickness,
                              bool closed = false) = 0;
    /// Batched independent line segments. `endpoints` stores pairs (a, b).
    virtual void drawLineSegments(const std::vector<Vec2>& endpoints, Color color,
                                  float thickness = 1.0f) {
        for (size_t i = 0; i + 1 < endpoints.size(); i += 2) {
            drawLine(endpoints[i], endpoints[i + 1], color, thickness);
        }
    }
    virtual void drawDashedLine(Vec2 a, Vec2 b, Color color, float thickness, float dash,
                                float gap) = 0;
    virtual void drawArc(Vec2 center, float radius, float startAngleRadians,
                         float endAngleRadians, Color color, float thickness = 1.0f) = 0;

    virtual void pushClip(const Rect& rect) = 0;
    virtual void popClip() = 0;

    /// Draws a single line of text. `anchor` is interpreted according to the
    /// horizontal and vertical alignment in `style`.
    virtual void drawText(std::string_view text, Vec2 anchor, const TextStyle& style) = 0;
    virtual Vec2 measureText(std::string_view text, const TextStyle& style) = 0;

    /// Saves the current back buffer (including logical presentation scaling).
    virtual bool saveScreenshot(const std::string& path, std::string* error = nullptr) = 0;
};

} // namespace sv
