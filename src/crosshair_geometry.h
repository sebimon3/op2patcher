#pragma once

#include "crosshair_settings.h"

#include <cstdint>
#include <vector>

namespace crosshair {

enum class Background { Dark, Light, Busy };
enum class PrimitiveKind { Rectangle, Circle };

struct Primitive {
    PrimitiveKind kind = PrimitiveKind::Rectangle;
    float x0 = 0.0f;
    float y0 = 0.0f;
    float x1 = 0.0f;
    float y1 = 0.0f;
    Color color{};
};

struct Bounds {
    float left = 0.0f;
    float top = 0.0f;
    float right = 0.0f;
    float bottom = 0.0f;
    bool valid = false;
};

// Pixel-grid geometry shared with the renderer. Output is clipped to the canvas
// and consists of disjoint horizontal rectangle runs: outline pixels (with
// filled pixels removed) first, then the union of fill pixels exactly once.
// Circle samples are pixel-center rasterizations.
std::vector<Primitive> make_pixel_geometry(const Appearance& appearance,
                                           int canvasWidth, int canvasHeight,
                                           float centerX, float centerY, int zoom);
// Same silhouette model with fractional pixel dimensions. Additional gap is
// in screen pixels. Inward reach can fill some of that gap; neither changes
// the dot or changes the direction of an arm.
std::vector<Primitive> make_scaled_pixel_geometry(const Appearance& appearance,
                                                  int canvasWidth, int canvasHeight,
                                                  float centerX, float centerY,
                                                  float pixelScale, float additionalGap);
std::vector<Primitive> make_preview_geometry(const Appearance& appearance,
                                             int canvasWidth, int canvasHeight,
                                             int zoom);
Bounds geometry_bounds(const std::vector<Primitive>& geometry);
Color sample_background(Background background, int x, int y);
std::vector<std::uint8_t> rasterize_preview(const Appearance& appearance,
                                           int canvasWidth, int canvasHeight,
                                           int zoom, Background background);

} // namespace crosshair
