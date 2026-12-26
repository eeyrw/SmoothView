#include "render/sdl/SdlRenderBackend.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <stdexcept>

#include <SDL3/SDL.h>

namespace sv {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 2.0f * kPi;
constexpr float kFeather = 0.65f;

SDL_FColor toFColor(Color c, float alpha = 1.0f) {
    return SDL_FColor{static_cast<float>(c.r) / 255.0f, static_cast<float>(c.g) / 255.0f,
                      static_cast<float>(c.b) / 255.0f,
                      static_cast<float>(c.a) / 255.0f * std::clamp(alpha, 0.0f, 1.0f)};
}

SDL_Vertex makeVertex(float x, float y, Color c, float alpha = 1.0f) {
    return SDL_Vertex{SDL_FPoint{x, y}, toFColor(c, alpha), SDL_FPoint{0.0f, 0.0f}};
}

struct RimPoint {
    float x = 0.0f;
    float y = 0.0f;
    float nx = 0.0f;
    float ny = 0.0f;
};

/// Perimeter of a rounded rectangle, clockwise on screen. `extra` expands the
/// shape outwards and is used to build an anti-aliasing fringe.
std::vector<RimPoint> roundedPerimeter(const Rect& rect, float radius, float extra, int segments,
                                       float* outRadius) {
    const float baseRadius = std::clamp(radius, 0.0f, std::min(rect.w, rect.h) * 0.5f);
    if (outRadius) {
        *outRadius = baseRadius;
    }
    const float r = baseRadius + extra;
    const float left = rect.x - extra;
    const float right = rect.right() + extra;
    const float top = rect.y - extra;
    const float bottom = rect.bottom() + extra;

    std::vector<RimPoint> points;
    points.reserve(static_cast<size_t>(segments * 4 + 12));

    const float cxL = rect.x + baseRadius;
    const float cxR = rect.right() - baseRadius;
    const float cyT = rect.y + baseRadius;
    const float cyB = rect.bottom() - baseRadius;

    auto add = [&](float x, float y, float nx, float ny) { points.push_back({x, y, nx, ny}); };
    auto addEdge = [&](float x0, float y0, float x1, float y1, float nx, float ny) {
        add((x0 + x1) * 0.5f, (y0 + y1) * 0.5f, nx, ny);
        add(x1, y1, nx, ny);
    };
    auto addArc = [&](float cx, float cy, float start, int count) {
        for (int k = 1; k <= count; ++k) {
            const float a = start + (kPi * 0.5f) * static_cast<float>(k) / static_cast<float>(segments);
            const float nx = std::cos(a);
            const float ny = std::sin(a);
            add(cx + r * nx, cy + r * ny, nx, ny);
        }
    };

    if (baseRadius <= 0.01f) {
        add(rect.x, rect.y, 0.0f, -1.0f);
        addEdge(rect.x, rect.y, rect.right(), rect.y, 0.0f, -1.0f);
        add(rect.right(), rect.y, 1.0f, 0.0f);
        addEdge(rect.right(), rect.y, rect.right(), rect.bottom(), 1.0f, 0.0f);
        add(rect.right(), rect.bottom(), 0.0f, 1.0f);
        addEdge(rect.right(), rect.bottom(), rect.x, rect.bottom(), 0.0f, 1.0f);
        add(rect.x, rect.bottom(), -1.0f, 0.0f);
        addEdge(rect.x, rect.bottom(), rect.x, rect.y, -1.0f, 0.0f);
        add(rect.x, rect.y, 0.0f, -1.0f);
        return points;
    }

    add(cxL, top, 0.0f, -1.0f);
    addEdge(cxL, top, cxR, top, 0.0f, -1.0f);
    addArc(cxR, cyT, -kPi * 0.5f, segments); // top-right
    addEdge(right, cyT, right, cyB, 1.0f, 0.0f);
    addArc(cxR, cyB, 0.0f, segments); // bottom-right
    addEdge(cxR, bottom, cxL, bottom, 0.0f, 1.0f);
    addArc(cxL, cyB, kPi * 0.5f, segments); // bottom-left
    addEdge(left, cyB, left, cyT, -1.0f, 0.0f);
    addArc(cxL, cyT, kPi, segments - 1); // top-left (closes implicitly)
    return points;
}

int cornerSegments(float radius) {
    return std::clamp(static_cast<int>(std::ceil(radius / 2.5f)), 4, 16);
}

} // namespace

std::unique_ptr<SdlRenderBackend> SdlRenderBackend::create(SDL_Window* window, bool allowSoftware,
                                                            std::string* error) {
    if (!TTF_Init()) {
        if (error) {
            *error = std::string("TTF_Init failed: ") + SDL_GetError();
        }
        return nullptr;
    }

    SDL_Renderer* renderer = nullptr;
    // "gpu" is SDL3's modern SDL_GPU-backed renderer. The rest are native
    // platform GPU APIs used as fallbacks.
    const char* preferred[] = {"gpu", "opengl", "vulkan", "direct3d11", "direct3d12", "metal"};
    for (const char* candidate : preferred) {
        renderer = SDL_CreateRenderer(window, candidate);
        if (renderer) {
            break;
        }
    }
    if (!renderer) {
        renderer = SDL_CreateRenderer(window, nullptr);
    }
    if (!renderer) {
        if (error) {
            *error = std::string("SDL_CreateRenderer failed: ") + SDL_GetError();
        }
        TTF_Quit();
        return nullptr;
    }

    const char* rendererName = SDL_GetRendererName(renderer);
    std::string name = rendererName ? rendererName : "unknown";
    if (name == "software" && !allowSoftware) {
        if (error) {
            *error = "No GPU-accelerated SDL renderer is available (only the software renderer "
                     "could be created). Pass --allow-software to use it anyway.";
        }
        SDL_DestroyRenderer(renderer);
        TTF_Quit();
        return nullptr;
    }

    SDL_SetRenderVSync(renderer, 1);
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);

    const char* videoDriver = SDL_GetCurrentVideoDriver();
    std::string details = name;
    if (videoDriver) {
        details += " \xC2\xB7 ";
        details += videoDriver;
    }
    return std::unique_ptr<SdlRenderBackend>(
        new SdlRenderBackend(window, renderer, name, details));
}

SdlRenderBackend::SdlRenderBackend(SDL_Window* window, SDL_Renderer* renderer, std::string name,
                                   std::string details)
    : window_(window), renderer_(renderer), name_(std::move(name)), details_(std::move(details)) {}

SdlRenderBackend::~SdlRenderBackend() {
    clearFonts();
    if (renderer_) {
        SDL_DestroyRenderer(renderer_);
        renderer_ = nullptr;
    }
    TTF_Quit();
}

void SdlRenderBackend::beginFrame(int logicalWidth, int logicalHeight, float pixelScale) {
    logicalWidth_ = std::max(1, logicalWidth);
    logicalHeight_ = std::max(1, logicalHeight);
    const float scale = std::max(0.25f, pixelScale);
    if (std::abs(scale - textureScale_) > 0.005f || fonts_.empty()) {
        clearFonts();
        textureScale_ = scale;
    }
    pixelScale_ = scale;

    SDL_SetRenderLogicalPresentation(renderer_, logicalWidth_, logicalHeight_,
                                     SDL_LOGICAL_PRESENTATION_STRETCH);
    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
    clipStack_.clear();
    resetClip();
}

void SdlRenderBackend::endFrame() {
    resetClip();
    SDL_RenderPresent(renderer_);
}

void SdlRenderBackend::resetClip() {
    SDL_SetRenderClipRect(renderer_, nullptr);
}

void SdlRenderBackend::clear(Color color) {
    SDL_SetRenderDrawColor(renderer_, color.r, color.g, color.b, color.a);
    SDL_RenderClear(renderer_);
}

void SdlRenderBackend::submitGeometry(const std::vector<SDL_Vertex>& vertices,
                                      const std::vector<int>& indices) {
    if (vertices.empty() || indices.empty()) {
        return;
    }
    SDL_RenderGeometry(renderer_, nullptr, vertices.data(), static_cast<int>(vertices.size()),
                       indices.data(), static_cast<int>(indices.size()));
}

void SdlRenderBackend::fillRect(const Rect& rect, Color color) {
    if (!rect.valid() || color.a == 0) {
        return;
    }
    SDL_SetRenderDrawColor(renderer_, color.r, color.g, color.b, color.a);
    const SDL_FRect r{rect.x, rect.y, rect.w, rect.h};
    SDL_RenderFillRect(renderer_, &r);
}

void SdlRenderBackend::strokeRect(const Rect& rect, Color color, float thickness) {
    if (!rect.valid()) {
        return;
    }
    const float t = std::max(0.5f, thickness);
    const Rect r = rect.inset(t * 0.5f);
    if (!r.valid()) {
        return;
    }
    const std::vector<Vec2> points = {{r.x, r.y},
                                      {r.right(), r.y},
                                      {r.right(), r.bottom()},
                                      {r.x, r.bottom()}};
    drawPolyline(points, color, t, true);
}

void SdlRenderBackend::fillGradientInternal(const Rect& rect, float radius, Color top, Color bottom) {
    if (!rect.valid()) {
        return;
    }
    const float r = std::clamp(radius, 0.0f, std::min(rect.w, rect.h) * 0.5f);
    std::vector<SDL_Vertex> vertices;
    std::vector<int> indices;

    if (r <= 0.5f) {
        vertices.reserve(4);
        vertices.push_back(makeVertex(rect.x, rect.y, top));
        vertices.push_back(makeVertex(rect.right(), rect.y, top));
        vertices.push_back(makeVertex(rect.right(), rect.bottom(), bottom));
        vertices.push_back(makeVertex(rect.x, rect.bottom(), bottom));
        indices = {0, 1, 2, 0, 2, 3};
        submitGeometry(vertices, indices);
        return;
    }

    const int segments = cornerSegments(r);
    const auto inner = roundedPerimeter(rect, r, 0.0f, segments, nullptr);
    const auto outer = roundedPerimeter(rect, r, kFeather, segments, nullptr);
    const int n = static_cast<int>(inner.size());
    vertices.reserve(static_cast<size_t>(n * 2 + 1));
    indices.reserve(static_cast<size_t>(n) * 15);

    auto gradientColor = [&](float y) {
        const float t = clamp01((y - rect.y) / rect.h);
        return mix(top, bottom, t);
    };

    vertices.push_back(makeVertex(rect.centerX(), rect.centerY(), mix(top, bottom, 0.5f)));
    for (const auto& p : inner) {
        vertices.push_back(makeVertex(p.x, p.y, gradientColor(p.y)));
    }
    for (const auto& p : outer) {
        Color c = gradientColor(p.y);
        c.a = 0;
        vertices.push_back(makeVertex(p.x, p.y, c));
    }

    const int innerBase = 1;
    const int outerBase = 1 + n;
    for (int i = 0; i < n; ++i) {
        const int j = (i + 1) % n;
        const int a = innerBase + i;
        const int b = innerBase + j;
        const int c = outerBase + i;
        const int d = outerBase + j;
        indices.insert(indices.end(), {0, a, b});
        indices.insert(indices.end(), {a, c, d, a, d, b});
    }
    submitGeometry(vertices, indices);
}

void SdlRenderBackend::fillRoundedRect(const Rect& rect, float radius, Color color) {
    fillGradientInternal(rect, radius, color, color);
}

void SdlRenderBackend::fillVerticalGradient(const Rect& rect, float radius, Color top, Color bottom) {
    fillGradientInternal(rect, radius, top, bottom);
}

void SdlRenderBackend::strokeRoundedRect(const Rect& rect, float radius, Color color,
                                         float thickness) {
    if (!rect.valid()) {
        return;
    }
    const float t = std::max(0.5f, thickness);
    const Rect r = rect.inset(t * 0.5f);
    const float innerRadius = std::max(0.0f, radius - t * 0.5f);
    if (!r.valid()) {
        return;
    }
    if (innerRadius <= 0.5f) {
        strokeRect(rect, color, thickness);
        return;
    }
    const int segments = cornerSegments(innerRadius);
    const auto rim = roundedPerimeter(r, innerRadius, 0.0f, segments, nullptr);
    std::vector<Vec2> points;
    points.reserve(rim.size());
    for (const auto& p : rim) {
        points.push_back({p.x, p.y});
    }
    drawPolyline(points, color, t, true);
}

void SdlRenderBackend::fillCircle(Vec2 center, float radius, Color color) {
    if (radius <= 0.05f || color.a == 0) {
        return;
    }
    const int segments = std::clamp(static_cast<int>(std::ceil(radius * 2.0f)), 16, 72);
    std::vector<SDL_Vertex> vertices;
    std::vector<int> indices;
    vertices.reserve(static_cast<size_t>(segments * 2 + 1));
    indices.reserve(static_cast<size_t>(segments) * 12);

    vertices.push_back(makeVertex(center.x, center.y, color));
    for (int i = 0; i < segments; ++i) {
        const float a = kTwoPi * static_cast<float>(i) / static_cast<float>(segments);
        const float cs = std::cos(a);
        const float sn = std::sin(a);
        vertices.push_back(makeVertex(center.x + cs * radius, center.y + sn * radius, color));
    }
    Color transparent = color;
    transparent.a = 0;
    for (int i = 0; i < segments; ++i) {
        const float a = kTwoPi * static_cast<float>(i) / static_cast<float>(segments);
        const float cs = std::cos(a);
        const float sn = std::sin(a);
        vertices.push_back(makeVertex(center.x + cs * (radius + kFeather),
                                      center.y + sn * (radius + kFeather), transparent));
    }
    const int outerBase = 1 + segments;
    for (int i = 0; i < segments; ++i) {
        const int j = (i + 1) % segments;
        indices.insert(indices.end(), {0, 1 + i, 1 + j});
        indices.insert(indices.end(),
                       {1 + i, outerBase + i, outerBase + j, 1 + i, outerBase + j, 1 + j});
    }
    submitGeometry(vertices, indices);
}

void SdlRenderBackend::strokeCircle(Vec2 center, float radius, Color color, float thickness) {
    drawArc(center, radius, 0.0f, kTwoPi, color, thickness);
}

void SdlRenderBackend::fillTriangle(Vec2 a, Vec2 b, Vec2 c, Color color) {
    std::vector<SDL_Vertex> vertices = {makeVertex(a.x, a.y, color), makeVertex(b.x, b.y, color),
                                        makeVertex(c.x, c.y, color)};
    const std::vector<int> indices = {0, 1, 2};
    submitGeometry(vertices, indices);
}

void SdlRenderBackend::drawLine(Vec2 a, Vec2 b, Color color, float thickness) {
    if (thickness <= 0.0f || color.a == 0) {
        return;
    }
    const std::vector<Vec2> points = {a, b};
    drawPolyline(points, color, thickness, false);
}

void SdlRenderBackend::drawPolyline(const std::vector<Vec2>& points, Color color, float thickness,
                                    bool closed) {
    if (points.size() < 2 || thickness <= 0.0f || color.a == 0) {
        return;
    }

    std::vector<Vec2> filtered;
    filtered.reserve(points.size() + 1);
    for (const auto& p : points) {
        if (filtered.empty() || std::abs(p.x - filtered.back().x) > 0.001f ||
            std::abs(p.y - filtered.back().y) > 0.001f) {
            filtered.push_back(p);
        }
    }
    if (closed && filtered.size() > 1 &&
        (std::abs(filtered.front().x - filtered.back().x) > 0.001f ||
         std::abs(filtered.front().y - filtered.back().y) > 0.001f)) {
        filtered.push_back(filtered.front());
    }
    if (filtered.size() < 2) {
        if (!filtered.empty()) {
            fillCircle(filtered.front(), thickness * 0.5f, color);
        }
        return;
    }

    const int count = static_cast<int>(filtered.size());
    std::vector<Vec2> normals(static_cast<size_t>(count - 1));
    for (int i = 0; i < count - 1; ++i) {
        const float dx = filtered[static_cast<size_t>(i + 1)].x - filtered[static_cast<size_t>(i)].x;
        const float dy = filtered[static_cast<size_t>(i + 1)].y - filtered[static_cast<size_t>(i)].y;
        const float length = std::sqrt(dx * dx + dy * dy);
        if (length > 1e-5f) {
            normals[static_cast<size_t>(i)] = Vec2{-dy / length, dx / length};
        } else {
            normals[static_cast<size_t>(i)] = Vec2{0.0f, 0.0f};
        }
    }

    const float coreHalf = thickness * 0.5f;
    const float outerOffset = coreHalf + kFeather;
    Color transparent = color;
    transparent.a = 0;

    std::vector<SDL_Vertex> vertices;
    vertices.reserve(static_cast<size_t>(count) * 4);
    for (int i = 0; i < count; ++i) {
        Vec2 normal;
        float scale = 1.0f;
        if (i == 0) {
            normal = normals[0];
        } else if (i == count - 1) {
            normal = normals[static_cast<size_t>(count - 2)];
        } else {
            const Vec2& n0 = normals[static_cast<size_t>(i - 1)];
            const Vec2& n1 = normals[static_cast<size_t>(i)];
            const float sx = n0.x + n1.x;
            const float sy = n0.y + n1.y;
            const float length = std::sqrt(sx * sx + sy * sy);
            if (length < 1e-4f) {
                normal = n1;
            } else {
                normal = Vec2{sx / length, sy / length};
                const float d = normal.x * n1.x + normal.y * n1.y;
                if (d > 0.3f) {
                    scale = std::min(1.0f / d, 2.2f);
                }
            }
        }
        // Fall back to the outgoing segment when the first normal is degenerate.
        if (normal.x == 0.0f && normal.y == 0.0f) {
            for (int k = i; k < count - 1; ++k) {
                if (normals[static_cast<size_t>(k)].x != 0.0f ||
                    normals[static_cast<size_t>(k)].y != 0.0f) {
                    normal = normals[static_cast<size_t>(k)];
                    break;
                }
            }
        }
        const float nx = normal.x * scale;
        const float ny = normal.y * scale;
        const Vec2& p = filtered[static_cast<size_t>(i)];
        const auto vertex = [&](float offset, Color c) {
            return makeVertex(p.x + nx * offset, p.y + ny * offset, c);
        };
        vertices.push_back(vertex(-outerOffset, transparent));
        vertices.push_back(vertex(-coreHalf, color));
        vertices.push_back(vertex(coreHalf, color));
        vertices.push_back(vertex(outerOffset, transparent));
    }

    std::vector<int> indices;
    indices.reserve(static_cast<size_t>(count - 1) * 18);
    for (int i = 0; i < count - 1; ++i) {
        const int a = i * 4;
        const int b = (i + 1) * 4;
        for (int k = 0; k < 3; ++k) {
            indices.insert(indices.end(), {a + k, a + k + 1, b + k + 1, a + k, b + k + 1, b + k});
        }
    }
    submitGeometry(vertices, indices);
}

void SdlRenderBackend::drawLineSegments(const std::vector<Vec2>& endpoints, Color color,
                                        float thickness) {
    if (endpoints.size() < 2 || thickness <= 0.0f || color.a == 0) {
        return;
    }
    const float coreHalf = thickness * 0.5f;
    const float outerOffset = coreHalf + kFeather;
    Color transparent = color;
    transparent.a = 0;

    const size_t segmentCount = endpoints.size() / 2;
    std::vector<SDL_Vertex> vertices;
    std::vector<int> indices;
    vertices.reserve(segmentCount * 4);
    indices.reserve(segmentCount * 18);
    for (size_t s = 0; s < segmentCount; ++s) {
        const Vec2 a = endpoints[s * 2];
        const Vec2 b = endpoints[s * 2 + 1];
        const float dx = b.x - a.x;
        const float dy = b.y - a.y;
        const float length = std::sqrt(dx * dx + dy * dy);
        if (length <= 1e-5f) {
            continue;
        }
        const float nx = -dy / length;
        const float ny = dx / length;
        const int base = static_cast<int>(vertices.size());
        vertices.push_back(makeVertex(a.x - nx * outerOffset, a.y - ny * outerOffset, transparent));
        vertices.push_back(makeVertex(a.x - nx * coreHalf, a.y - ny * coreHalf, color));
        vertices.push_back(makeVertex(a.x + nx * coreHalf, a.y + ny * coreHalf, color));
        vertices.push_back(makeVertex(a.x + nx * outerOffset, a.y + ny * outerOffset, transparent));
        vertices.push_back(makeVertex(b.x - nx * outerOffset, b.y - ny * outerOffset, transparent));
        vertices.push_back(makeVertex(b.x - nx * coreHalf, b.y - ny * coreHalf, color));
        vertices.push_back(makeVertex(b.x + nx * coreHalf, b.y + ny * coreHalf, color));
        vertices.push_back(makeVertex(b.x + nx * outerOffset, b.y + ny * outerOffset, transparent));
        for (int k = 0; k < 3; ++k) {
            indices.insert(indices.end(),
                           {base + k, base + k + 1, base + 4 + k + 1,
                            base + k, base + 4 + k + 1, base + 4 + k});
        }
    }
    submitGeometry(vertices, indices);
}

void SdlRenderBackend::drawDashedLine(Vec2 a, Vec2 b, Color color, float thickness, float dash,
                                      float gap) {
    if (dash <= 0.0f) {
        return;
    }
    const float dx = b.x - a.x;
    const float dy = b.y - a.y;
    const float length = std::sqrt(dx * dx + dy * dy);
    if (length < 0.01f) {
        return;
    }
    const float ux = dx / length;
    const float uy = dy / length;
    const float stride = dash + std::max(0.0f, gap);
    for (float t = 0.0f; t < length; t += stride) {
        const float tEnd = std::min(length, t + dash);
        drawLine({a.x + ux * t, a.y + uy * t}, {a.x + ux * tEnd, a.y + uy * tEnd}, color, thickness);
    }
}

void SdlRenderBackend::drawArc(Vec2 center, float radius, float startAngleRadians,
                               float endAngleRadians, Color color, float thickness) {
    if (radius <= 0.0f) {
        return;
    }
    const float sweep = endAngleRadians - startAngleRadians;
    if (std::abs(sweep) < 1e-4f) {
        return;
    }
    const int segments =
        std::clamp(static_cast<int>(std::ceil(std::abs(sweep) * radius / 4.0f)), 4, 128);
    std::vector<Vec2> points;
    points.reserve(static_cast<size_t>(segments + 1));
    for (int i = 0; i <= segments; ++i) {
        const float a = startAngleRadians + sweep * static_cast<float>(i) / static_cast<float>(segments);
        points.push_back({center.x + radius * std::cos(a), center.y + radius * std::sin(a)});
    }
    drawPolyline(points, color, thickness, false);
}

void SdlRenderBackend::pushClip(const Rect& rect) {
    if (!rect.valid()) {
        return;
    }
    SDL_Rect next{static_cast<int>(std::floor(rect.x)), static_cast<int>(std::floor(rect.y)),
                  static_cast<int>(std::ceil(rect.w)), static_cast<int>(std::ceil(rect.h))};
    if (!clipStack_.empty()) {
        const SDL_Rect& current = clipStack_.back();
        const int x0 = std::max(current.x, next.x);
        const int y0 = std::max(current.y, next.y);
        const int x1 = std::min(current.x + current.w, next.x + next.w);
        const int y1 = std::min(current.y + current.h, next.y + next.h);
        next = SDL_Rect{x0, y0, std::max(0, x1 - x0), std::max(0, y1 - y0)};
    }
    clipStack_.push_back(next);
    SDL_SetRenderClipRect(renderer_, &clipStack_.back());
}

void SdlRenderBackend::popClip() {
    if (clipStack_.empty()) {
        return;
    }
    clipStack_.pop_back();
    if (clipStack_.empty()) {
        SDL_SetRenderClipRect(renderer_, nullptr);
    } else {
        SDL_SetRenderClipRect(renderer_, &clipStack_.back());
    }
}

SdlRenderBackend::FontKey SdlRenderBackend::makeFontKey(const TextStyle& style) const {
    FontKey key;
    key.face = static_cast<int>(style.face);
    key.weight = static_cast<int>(style.weight);
    key.sizeTenths =
        std::max(10, static_cast<int>(std::lround(style.size * textureScale_ * 10.0f)));
    return key;
}

std::string SdlRenderBackend::resolveFontPath(FontFace face, FontWeight weight) const {
    namespace fs = std::filesystem;
    if (const char* overridePath = std::getenv(face == FontFace::Mono ? "SMOOTHVIEW_FONT_MONO"
                                                                      : "SMOOTHVIEW_FONT_SANS")) {
        std::error_code ec;
        if (overridePath[0] != '\0' && fs::exists(overridePath, ec)) {
            return overridePath;
        }
    }

    std::vector<std::string> candidates;
    if (face == FontFace::Sans) {
        switch (weight) {
        case FontWeight::Regular:
            candidates = {
                "/usr/share/fonts/truetype/lato/Lato-Regular.ttf",
                "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
                "/usr/share/fonts/truetype/liberation2/LiberationSans-Regular.ttf",
                "/usr/share/fonts/truetype/freefont/FreeSans.ttf",
                "C:/Windows/Fonts/segoeui.ttf",
                "/System/Library/Fonts/Supplemental/Arial.ttf",
            };
            break;
        case FontWeight::Medium:
            candidates = {
                "/usr/share/fonts/truetype/lato/Lato-Medium.ttf",
                "/usr/share/fonts/truetype/lato/Lato-Regular.ttf",
                "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
                "C:/Windows/Fonts/segoeuisl.ttf",
                "C:/Windows/Fonts/segoeui.ttf",
                "/System/Library/Fonts/Supplemental/Arial.ttf",
            };
            break;
        case FontWeight::SemiBold:
            candidates = {
                "/usr/share/fonts/truetype/lato/Lato-Semibold.ttf",
                "/usr/share/fonts/truetype/lato/Lato-Bold.ttf",
                "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
                "C:/Windows/Fonts/segoeuib.ttf",
                "/System/Library/Fonts/Supplemental/Arial Bold.ttf",
            };
            break;
        case FontWeight::Bold:
            candidates = {
                "/usr/share/fonts/truetype/lato/Lato-Bold.ttf",
                "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
                "C:/Windows/Fonts/segoeuib.ttf",
                "/System/Library/Fonts/Supplemental/Arial Bold.ttf",
            };
            break;
        }
    } else {
        const bool heavy = weight == FontWeight::SemiBold || weight == FontWeight::Bold;
        candidates = heavy ? std::vector<std::string>{
                                 "/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf",
                                 "/usr/share/fonts/truetype/liberation2/LiberationMono-Bold.ttf",
                                 "C:/Windows/Fonts/consolab.ttf",
                                 "/System/Library/Fonts/Supplemental/Courier New Bold.ttf",
                             }
                           : std::vector<std::string>{
                                 "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
                                 "/usr/share/fonts/truetype/liberation2/LiberationMono-Regular.ttf",
                                 "C:/Windows/Fonts/consola.ttf",
                                 "/System/Library/Fonts/Supplemental/Courier New.ttf",
                             };
    }

    std::error_code ec;
    for (const auto& path : candidates) {
        if (fs::exists(path, ec)) {
            return path;
        }
    }
    return {};
}

TTF_Font* SdlRenderBackend::fontFor(const FontKey& key) {
    auto it = fonts_.find(key);
    if (it != fonts_.end()) {
        return it->second;
    }
    const auto face = static_cast<FontFace>(key.face);
    const auto weight = static_cast<FontWeight>(key.weight);
    const std::string path = resolveFontPath(face, weight);
    if (path.empty()) {
        throw std::runtime_error("No usable system font found (set SMOOTHVIEW_FONT_SANS / "
                                 "SMOOTHVIEW_FONT_MONO to override)");
    }
    TTF_Font* font = TTF_OpenFont(path.c_str(), static_cast<float>(key.sizeTenths) / 10.0f);
    if (!font) {
        throw std::runtime_error("TTF_OpenFont failed for " + path + ": " + SDL_GetError());
    }
    TTF_SetFontHinting(font, TTF_HINTING_LIGHT);
    TTF_SetFontStyle(font, TTF_STYLE_NORMAL);
    fonts_.emplace(key, font);
    return font;
}

void SdlRenderBackend::clearTextCache() {
    for (auto& [key, cached] : textCache_) {
        if (cached.texture) {
            SDL_DestroyTexture(cached.texture);
        }
    }
    textCache_.clear();
}

void SdlRenderBackend::clearFonts() {
    clearTextCache();
    for (auto& [key, font] : fonts_) {
        if (font) {
            TTF_CloseFont(font);
        }
    }
    fonts_.clear();
}

const SdlRenderBackend::CachedText& SdlRenderBackend::cachedText(std::string_view text,
                                                                 const TextStyle& style) {
    static const CachedText empty;
    if (text.empty()) {
        return empty;
    }
    TextKey key;
    key.font = makeFontKey(style);
    key.r = style.color.r;
    key.g = style.color.g;
    key.b = style.color.b;
    key.a = style.color.a;
    key.text.assign(text);

    auto it = textCache_.find(key);
    if (it != textCache_.end()) {
        return it->second;
    }
    if (textCache_.size() > 2400) {
        clearTextCache();
    }

    TTF_Font* font = fontFor(key.font);
    const SDL_Color fg{key.r, key.g, key.b, 255};
    SDL_Surface* surface = TTF_RenderText_Blended(font, key.text.c_str(), key.text.size(), fg);
    if (!surface) {
        throw std::runtime_error(std::string("TTF_RenderText_Blended failed: ") + SDL_GetError());
    }
    SDL_Texture* texture = SDL_CreateTextureFromSurface(renderer_, surface);
    const int pixelWidth = surface->w;
    const int pixelHeight = surface->h;
    SDL_DestroySurface(surface);
    if (!texture) {
        throw std::runtime_error(std::string("SDL_CreateTextureFromSurface failed: ") +
                                 SDL_GetError());
    }
    SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
    SDL_SetTextureAlphaMod(texture, key.a);
    SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_LINEAR);

    CachedText cached;
    cached.texture = texture;
    cached.width = static_cast<float>(pixelWidth) / textureScale_;
    cached.height = static_cast<float>(pixelHeight) / textureScale_;
    auto [inserted, ok] = textCache_.emplace(std::move(key), cached);
    (void)ok;
    return inserted->second;
}

Vec2 SdlRenderBackend::measureText(std::string_view text, const TextStyle& style) {
    if (text.empty()) {
        return {0.0f, 0.0f};
    }
    const CachedText& cached = cachedText(text, style);
    return {cached.width, cached.height};
}

void SdlRenderBackend::drawText(std::string_view text, Vec2 anchor, const TextStyle& style) {
    if (text.empty() || style.color.a == 0) {
        return;
    }
    const CachedText& cached = cachedText(text, style);
    if (!cached.texture) {
        return;
    }
    float x = anchor.x;
    float y = anchor.y;
    if (style.hAlign == HAlign::Center) {
        x -= cached.width * 0.5f;
    } else if (style.hAlign == HAlign::Right) {
        x -= cached.width;
    }
    if (style.vAlign == VAlign::Middle) {
        y -= cached.height * 0.5f;
    } else if (style.vAlign == VAlign::Bottom) {
        y -= cached.height;
    }
    const SDL_FRect dst{x, y, cached.width, cached.height};
    SDL_RenderTexture(renderer_, cached.texture, nullptr, &dst);
}

bool SdlRenderBackend::saveScreenshot(const std::string& path, std::string* error) {
    SDL_Surface* surface = SDL_RenderReadPixels(renderer_, nullptr);
    if (!surface) {
        if (error) {
            *error = std::string("SDL_RenderReadPixels failed: ") + SDL_GetError();
        }
        return false;
    }
    const bool ok = SDL_SaveBMP(surface, path.c_str());
    if (!ok && error) {
        *error = std::string("SDL_SaveBMP failed: ") + SDL_GetError();
    }
    SDL_DestroySurface(surface);
    return ok;
}

} // namespace sv
