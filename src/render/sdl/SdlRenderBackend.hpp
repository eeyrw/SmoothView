#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>

#include "smoothview/render/RenderBackend.hpp"

namespace sv {

class SdlRenderBackend final : public RenderBackend {
public:
    static std::unique_ptr<SdlRenderBackend> create(SDL_Window* window, bool allowSoftware,
                                                     std::string* error);

    ~SdlRenderBackend() override;

    std::string name() const override { return name_; }
    std::string driverDetails() const override { return details_; }

    void beginFrame(int logicalWidth, int logicalHeight, float pixelScale) override;
    void endFrame() override;

    void clear(Color color) override;

    void fillRect(const Rect& rect, Color color) override;
    void strokeRect(const Rect& rect, Color color, float thickness = 1.0f) override;
    void fillRoundedRect(const Rect& rect, float radius, Color color) override;
    void strokeRoundedRect(const Rect& rect, float radius, Color color,
                           float thickness = 1.0f) override;
    void fillVerticalGradient(const Rect& rect, float radius, Color top, Color bottom) override;

    void fillCircle(Vec2 center, float radius, Color color) override;
    void strokeCircle(Vec2 center, float radius, Color color, float thickness = 1.0f) override;
    void fillTriangle(Vec2 a, Vec2 b, Vec2 c, Color color) override;

    void drawLine(Vec2 a, Vec2 b, Color color, float thickness = 1.0f) override;
    void drawPolyline(const std::vector<Vec2>& points, Color color, float thickness,
                      bool closed = false) override;
    void drawLineSegments(const std::vector<Vec2>& endpoints, Color color,
                          float thickness = 1.0f) override;
    void drawDashedLine(Vec2 a, Vec2 b, Color color, float thickness, float dash,
                        float gap) override;
    void drawArc(Vec2 center, float radius, float startAngleRadians,
                 float endAngleRadians, Color color, float thickness = 1.0f) override;

    void pushClip(const Rect& rect) override;
    void popClip() override;

    void drawText(std::string_view text, Vec2 anchor, const TextStyle& style) override;
    Vec2 measureText(std::string_view text, const TextStyle& style) override;

    bool saveScreenshot(const std::string& path, std::string* error = nullptr) override;

private:
    SdlRenderBackend(SDL_Window* window, SDL_Renderer* renderer, std::string name,
                     std::string details);

    struct FontKey {
        int face = 0;
        int weight = 0;
        int sizeTenths = 0;

        bool operator==(const FontKey& other) const {
            return face == other.face && weight == other.weight && sizeTenths == other.sizeTenths;
        }
    };

    struct FontKeyHash {
        size_t operator()(const FontKey& key) const noexcept {
            size_t h = static_cast<size_t>(key.face) * 1315423911u;
            h ^= static_cast<size_t>(key.weight) + 0x9e3779b9u + (h << 6) + (h >> 2);
            h ^= static_cast<size_t>(key.sizeTenths) + 0x9e3779b9u + (h << 6) + (h >> 2);
            return h;
        }
    };

    struct TextKey {
        FontKey font;
        uint8_t r = 255;
        uint8_t g = 255;
        uint8_t b = 255;
        uint8_t a = 255;
        std::string text;

        bool operator==(const TextKey& other) const {
            return font == other.font && r == other.r && g == other.g && b == other.b &&
                   a == other.a && text == other.text;
        }
    };

    struct TextKeyHash {
        size_t operator()(const TextKey& key) const noexcept {
            size_t h = FontKeyHash{}(key.font);
            h ^= static_cast<size_t>(key.r) << 24 | static_cast<size_t>(key.g) << 16 |
                 static_cast<size_t>(key.b) << 8 | static_cast<size_t>(key.a);
            h *= 1099511628211ull;
            for (unsigned char c : key.text) {
                h ^= c;
                h *= 1099511628211ull;
            }
            return h;
        }
    };

    struct CachedText {
        SDL_Texture* texture = nullptr;
        float width = 0.0f;
        float height = 0.0f;
    };

    FontKey makeFontKey(const TextStyle& style) const;
    TTF_Font* fontFor(const FontKey& key);
    std::string resolveFontPath(FontFace face, FontWeight weight) const;
    const CachedText& cachedText(std::string_view text, const TextStyle& style);
    void clearTextCache();
    void clearFonts();
    void resetClip();
    void submitGeometry(const std::vector<SDL_Vertex>& vertices,
                        const std::vector<int>& indices);
    void fillGradientInternal(const Rect& rect, float radius, Color top, Color bottom);

    SDL_Window* window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    std::string name_;
    std::string details_;

    int logicalWidth_ = 0;
    int logicalHeight_ = 0;
    float pixelScale_ = 1.0f;
    float textureScale_ = 0.0f;

    std::vector<SDL_Rect> clipStack_;
    std::unordered_map<FontKey, TTF_Font*, FontKeyHash> fonts_;
    std::unordered_map<TextKey, CachedText, TextKeyHash> textCache_;
};

} // namespace sv
