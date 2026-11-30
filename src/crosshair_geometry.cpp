#include "crosshair_geometry.h"

#include <algorithm>
#include <cmath>

namespace crosshair {
namespace {

void add_rect(std::vector<Primitive>& out, float left, float top, float right,
              float bottom, const Color& color) {
    out.push_back({PrimitiveKind::Rectangle, left, top, right, bottom, color});
}

void mark_rect(std::vector<std::uint8_t>& mask, int width, int height,
               float left, float top, float right, float bottom) {
    if (right <= left || bottom <= top) return;
    const int xBegin = (std::max)(0, static_cast<int>(std::floor(left)));
    const int yBegin = (std::max)(0, static_cast<int>(std::floor(top)));
    const int xEnd = (std::min)(width, static_cast<int>(std::ceil(right)));
    const int yEnd = (std::min)(height, static_cast<int>(std::ceil(bottom)));
    for (int y = yBegin; y < yEnd; ++y) {
        const float py = static_cast<float>(y) + 0.5f;
        for (int x = xBegin; x < xEnd; ++x) {
            const float px = static_cast<float>(x) + 0.5f;
            if (px >= left && px < right && py >= top && py < bottom) {
                mask[static_cast<size_t>(y) * width + x] = 1;
            }
        }
    }
}

void mark_circle(std::vector<std::uint8_t>& mask, int width, int height,
                 float cx, float cy, float radius) {
    if (radius <= 0.0f) return;
    const int xBegin = (std::max)(0, static_cast<int>(std::floor(cx - radius)));
    const int yBegin = (std::max)(0, static_cast<int>(std::floor(cy - radius)));
    const int xEnd = (std::min)(width, static_cast<int>(std::ceil(cx + radius)));
    const int yEnd = (std::min)(height, static_cast<int>(std::ceil(cy + radius)));
    const float radiusSquared = radius * radius;
    for (int y = yBegin; y < yEnd; ++y) {
        const float dy = static_cast<float>(y) + 0.5f - cy;
        for (int x = xBegin; x < xEnd; ++x) {
            const float dx = static_cast<float>(x) + 0.5f - cx;
            if (dx * dx + dy * dy <= radiusSquared) {
                mask[static_cast<size_t>(y) * width + x] = 1;
            }
        }
    }
}

void append_mask_runs(std::vector<Primitive>& out,
                      const std::vector<std::uint8_t>& mask,
                      int width, int height, const Color& color) {
    for (int y = 0; y < height; ++y) {
        int x = 0;
        while (x < width) {
            while (x < width && !mask[static_cast<size_t>(y) * width + x]) ++x;
            const int begin = x;
            while (x < width && mask[static_cast<size_t>(y) * width + x]) ++x;
            if (begin < x) add_rect(out, static_cast<float>(begin), static_cast<float>(y),
                                    static_cast<float>(x), static_cast<float>(y + 1), color);
        }
    }
}

Color blend(Color foreground, Color background) {
    const float alpha = foreground.a;
    return {
        foreground.r * alpha + background.r * (1.0f - alpha),
        foreground.g * alpha + background.g * (1.0f - alpha),
        foreground.b * alpha + background.b * (1.0f - alpha),
        1.0f
    };
}

std::uint8_t to_byte(float value) {
    value = (std::max)(0.0f, (std::min)(1.0f, value));
    return static_cast<std::uint8_t>(std::lround(value * 255.0f));
}

bool contains(const Primitive& primitive, float px, float py) {
    if (primitive.kind == PrimitiveKind::Rectangle) {
        return px >= primitive.x0 && px < primitive.x1 &&
               py >= primitive.y0 && py < primitive.y1;
    }
    const float dx = px - primitive.x0;
    const float dy = py - primitive.y0;
    return dx * dx + dy * dy <= primitive.x1 * primitive.x1;
}

} // namespace

std::vector<Primitive> make_pixel_geometry(const Appearance& appearance,
                                            int canvasWidth, int canvasHeight,
                                            float cx, float cy, int zoom) {
    if (zoom != 1 && zoom != 2) return {};
    return make_scaled_pixel_geometry(appearance, canvasWidth, canvasHeight, cx, cy,
                                       static_cast<float>(zoom), 0.0f);
}

std::vector<Primitive> make_scaled_pixel_geometry(const Appearance& appearance,
                                                  int canvasWidth, int canvasHeight,
                                                  float cx, float cy,
                                                  float pixelScale, float additionalGap) {
    std::vector<Primitive> out;
    if (canvasWidth <= 0 || canvasHeight <= 0 || canvasWidth > 4096 || canvasHeight > 4096 ||
        !std::isfinite(cx) || !std::isfinite(cy) ||
        cx < 0 || cx > canvasWidth || cy < 0 || cy > canvasHeight ||
        !(pixelScale > 0 && pixelScale <= 16) ||
        !(additionalGap >= 0 && additionalGap <= 16384)) return out;
    std::string ignored;
    if (!valid_appearance(appearance, ignored)) return out;

    const size_t pixelCount = static_cast<size_t>(canvasWidth) * static_cast<size_t>(canvasHeight);
    std::vector<std::uint8_t> outlineMask(pixelCount, 0);
    std::vector<std::uint8_t> fillMask(pixelCount, 0);

    const float length = (std::max)(1.0f, appearance.length * pixelScale);
    const float baseGap = appearance.gap * pixelScale;
    const float outer = baseGap + additionalGap + length;
    const float inner = baseGap + (std::max)(0.0f, additionalGap - appearance.inwardReach * pixelScale);
    const float thickness = (std::max)(1.0f, appearance.thickness * pixelScale);
    const float halfThickness = thickness * 0.5f;
    const float outlineWidth = (std::max)(1.0f, appearance.outlineWidth * pixelScale);

    auto stroke_rect = [&](float left, float top, float right, float bottom) {
        mark_rect(fillMask, canvasWidth, canvasHeight, left, top, right, bottom);
        if (appearance.outline) {
            mark_rect(outlineMask, canvasWidth, canvasHeight,
                      left - outlineWidth, top - outlineWidth,
                      right + outlineWidth, bottom + outlineWidth);
        }
    };
    auto add_cross = [&]() {
        stroke_rect(cx - outer, cy - halfThickness, cx - inner, cy + halfThickness);
        stroke_rect(cx + inner, cy - halfThickness, cx + outer, cy + halfThickness);
        stroke_rect(cx - halfThickness, cy - outer, cx + halfThickness, cy - inner);
        stroke_rect(cx - halfThickness, cy + inner, cx + halfThickness, cy + outer);
    };
    auto add_dot = [&]() {
        const float diameter = appearance.dotSize * pixelScale;
        const float radius = (std::max)(1.0f, diameter) * 0.5f;
        const float dotX = diameter < 1.0f ? std::floor(cx) + 0.5f : cx;
        const float dotY = diameter < 1.0f ? std::floor(cy) + 0.5f : cy;
        mark_circle(fillMask, canvasWidth, canvasHeight, dotX, dotY, radius);
        if (appearance.outline) {
            mark_circle(outlineMask, canvasWidth, canvasHeight, dotX, dotY, radius + outlineWidth);
        }
    };

    if (appearance.shape == Shape::Cross || appearance.shape == Shape::CrossDot) add_cross();
    if (appearance.shape == Shape::Dot || appearance.shape == Shape::CrossDot) add_dot();

    // Treat all arms and the optional dot as one filled silhouette. Outline
    // coverage is unioned too, then removed wherever any fill exists so a
    // translucent fill blends against the sample scene, never over its outline.
    for (size_t i = 0; i < pixelCount; ++i) {
        if (fillMask[i]) outlineMask[i] = 0;
    }
    if (appearance.outline) {
        append_mask_runs(out, outlineMask, canvasWidth, canvasHeight, appearance.outlineColor);
    }
    append_mask_runs(out, fillMask, canvasWidth, canvasHeight, appearance.color);
    return out;
}

std::vector<Primitive> make_preview_geometry(const Appearance& appearance,
                                              int canvasWidth, int canvasHeight,
                                              int zoom) {
    return make_pixel_geometry(appearance, canvasWidth, canvasHeight,
                               canvasWidth / 2 + 0.5f, canvasHeight / 2 + 0.5f, zoom);
}

Bounds geometry_bounds(const std::vector<Primitive>& geometry) {
    Bounds bounds;
    for (const Primitive& primitive : geometry) {
        float left, top, right, bottom;
        if (primitive.kind == PrimitiveKind::Rectangle) {
            left = primitive.x0; top = primitive.y0;
            right = primitive.x1; bottom = primitive.y1;
        } else {
            left = primitive.x0 - primitive.x1; top = primitive.y0 - primitive.x1;
            right = primitive.x0 + primitive.x1; bottom = primitive.y0 + primitive.x1;
        }
        if (!bounds.valid) {
            bounds = {left, top, right, bottom, true};
        } else {
            bounds.left = (std::min)(bounds.left, left);
            bounds.top = (std::min)(bounds.top, top);
            bounds.right = (std::max)(bounds.right, right);
            bounds.bottom = (std::max)(bounds.bottom, bottom);
        }
    }
    return bounds;
}

Color sample_background(Background background, int x, int y) {
    if (background == Background::Dark) return {0.055f, 0.065f, 0.078f, 1.0f};
    if (background == Background::Light) return {0.84f, 0.86f, 0.88f, 1.0f};
    static const Color busy[] = {
        {0.10f, 0.19f, 0.17f, 1.0f}, {0.25f, 0.29f, 0.21f, 1.0f},
        {0.37f, 0.32f, 0.24f, 1.0f}, {0.16f, 0.25f, 0.27f, 1.0f}
    };
    const int tileX = ((x / 24) % 2 + 2) % 2;
    const int tileY = ((y / 24) % 2 + 2) % 2;
    return busy[(tileX + tileY * 2) % 4];
}

std::vector<std::uint8_t> rasterize_preview(const Appearance& appearance,
                                           int canvasWidth, int canvasHeight,
                                           int zoom, Background background) {
    if (canvasWidth <= 0 || canvasHeight <= 0 || canvasWidth > 4096 || canvasHeight > 4096) return {};
    const size_t pixelCount = static_cast<size_t>(canvasWidth) * static_cast<size_t>(canvasHeight);
    std::vector<std::uint8_t> rgba(pixelCount * 4);
    for (int y = 0; y < canvasHeight; ++y) {
        for (int x = 0; x < canvasWidth; ++x) {
            const Color base = sample_background(background, x, y);
            const size_t index = (static_cast<size_t>(y) * canvasWidth + x) * 4;
            rgba[index + 0] = to_byte(base.r);
            rgba[index + 1] = to_byte(base.g);
            rgba[index + 2] = to_byte(base.b);
            rgba[index + 3] = 255;
        }
    }
    const std::vector<Primitive> geometry = make_preview_geometry(appearance, canvasWidth, canvasHeight, zoom);
    for (const Primitive& primitive : geometry) {
        float left = primitive.x0;
        float top = primitive.y0;
        float right = primitive.x1;
        float bottom = primitive.y1;
        if (primitive.kind == PrimitiveKind::Circle) {
            left -= primitive.x1;
            top -= primitive.x1;
            right = primitive.x0 + primitive.x1;
            bottom = primitive.y0 + primitive.x1;
        }
        const int xBegin = (std::max)(0, static_cast<int>(std::floor(left)));
        const int yBegin = (std::max)(0, static_cast<int>(std::floor(top)));
        const int xEnd = (std::min)(canvasWidth, static_cast<int>(std::ceil(right)));
        const int yEnd = (std::min)(canvasHeight, static_cast<int>(std::ceil(bottom)));
        for (int y = yBegin; y < yEnd; ++y) {
            for (int x = xBegin; x < xEnd; ++x) {
                if (!contains(primitive, static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f)) continue;
                const size_t index = (static_cast<size_t>(y) * canvasWidth + x) * 4;
                const Color backgroundColor{
                    static_cast<float>(rgba[index + 0]) / 255.0f,
                    static_cast<float>(rgba[index + 1]) / 255.0f,
                    static_cast<float>(rgba[index + 2]) / 255.0f,
                    1.0f
                };
                const Color result = blend(primitive.color, backgroundColor);
                rgba[index + 0] = to_byte(result.r);
                rgba[index + 1] = to_byte(result.g);
                rgba[index + 2] = to_byte(result.b);
                rgba[index + 3] = 255;
            }
        }
    }
    return rgba;
}

} // namespace crosshair
