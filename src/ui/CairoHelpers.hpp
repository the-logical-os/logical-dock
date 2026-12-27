#pragma once

#include "core/Types.hpp"
#include <cairo/cairo.h>
#include <pango/pangocairo.h>
#include <string>

namespace ldock::ui {

enum class TextAlign { Left, Center, Right };

void setColor(cairo_t *cr, const Color &c, double extraAlpha = 1.0);
void roundedRectPath(cairo_t *cr, double x, double y, double w, double h,
                     double radius);

void drawRoundedRect(cairo_t *cr, double x, double y, double w, double h,
                     double radius, const Color &fill,
                     const Color &border = Color{0, 0, 0, 0},
                     double borderWidth = 0.0);

void drawSoftShadow(cairo_t *cr, double x, double y, double w, double h,
                    double radius, const Color &baseShadowColor,
                    double spread = 8.0, double offsetY = 2.0);

Vec2 measureText(cairo_t *cr, const std::string &text,
                 const std::string &fontFamily, double fontSizePx,
                 int weight = 450);

Vec2 measureTextNoCr(const std::string &text, const std::string &fontFamily,
                     double fontSizePx, int weight = 450);

void drawText(cairo_t *cr, const std::string &text,
              const std::string &fontFamily, double fontSizePx,
              const Color &color, double x, double y, double w, double h,
              TextAlign align = TextAlign::Left, bool elideMiddle = false,
              int weight = 450, int maxLines = 1, bool wrap = false);

void drawMaterialSymbol(cairo_t *cr, const std::string &symbolName,
                        double iconSizePx, const Color &color, double centerX,
                        double centerY, bool filled = false);

void drawSurfaceScaled(cairo_t *cr, cairo_surface_t *surf, double x, double y,
                       double w, double h, double radius = 0.0,
                       double alpha = 1.0);

void clearCairoRenderCaches();

} // namespace ldock::ui
