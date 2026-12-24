#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace sv {

struct Color {
    uint8_t r = 0;
    uint8_t g = 0;
    uint8_t b = 0;
    uint8_t a = 255;

    constexpr Color() = default;
    constexpr Color(uint8_t red, uint8_t green, uint8_t blue, uint8_t alpha = 255)
        : r(red), g(green), b(blue), a(alpha) {}

    static constexpr Color fromHex(uint32_t rgb, uint8_t alpha = 255) {
        return Color(static_cast<uint8_t>((rgb >> 16) & 0xFF),
                     static_cast<uint8_t>((rgb >> 8) & 0xFF),
                     static_cast<uint8_t>(rgb & 0xFF), alpha);
    }

    constexpr Color withAlpha(float alpha) const {
        const float clamped = std::clamp(alpha, 0.0f, 1.0f);
        return Color(r, g, b, static_cast<uint8_t>(std::lround(clamped * a)));
    }

    constexpr Color opaque() const { return Color(r, g, b, 255); }
};

inline constexpr Color mix(Color a, Color b, float t) {
    const float k = std::clamp(t, 0.0f, 1.0f);
    auto blend = [k](uint8_t x, uint8_t y) {
        return static_cast<uint8_t>(std::lround(static_cast<float>(x) +
                                                (static_cast<float>(y) - static_cast<float>(x)) * k));
    };
    return Color(blend(a.r, b.r), blend(a.g, b.g), blend(a.b, b.b), blend(a.a, b.a));
}

struct Vec2 {
    float x = 0.0f;
    float y = 0.0f;
};

struct Rect {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;

    constexpr float right() const { return x + w; }
    constexpr float bottom() const { return y + h; }
    constexpr float centerX() const { return x + w * 0.5f; }
    constexpr float centerY() const { return y + h * 0.5f; }

    constexpr bool contains(float px, float py) const {
        return px >= x && py >= y && px < x + w && py < y + h;
    }
    constexpr bool contains(Vec2 p) const { return contains(p.x, p.y); }
    constexpr bool valid() const { return w > 0.0f && h > 0.0f; }

    constexpr Rect inset(float dx, float dy) const {
        return Rect{x + dx, y + dy, std::max(0.0f, w - dx * 2.0f), std::max(0.0f, h - dy * 2.0f)};
    }
    constexpr Rect inset(float amount) const { return inset(amount, amount); }
    constexpr Rect translated(float dx, float dy) const { return Rect{x + dx, y + dy, w, h}; }
    constexpr Rect withHeight(float newHeight) const { return Rect{x, y, w, newHeight}; }
    constexpr Rect withWidth(float newWidth) const { return Rect{x, y, newWidth, h}; }
};

inline float clamp01(float v) { return std::clamp(v, 0.0f, 1.0f); }

inline float easeOutCubic(float t) {
    const float u = 1.0f - clamp01(t);
    return 1.0f - u * u * u;
}

} // namespace sv
