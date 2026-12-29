#include "ui/CairoHelpers.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <unordered_map>

namespace ldock::ui {

namespace {

struct SymbolMask {
  cairo_surface_t *surf = nullptr;
  double offsetX = 0.0;
  double offsetY = 0.0;
};

std::unordered_map<std::string, PangoFontDescription *> gFontDescCache;
std::unordered_map<std::string, SymbolMask> gSymbolMaskCache;
PangoContext *gTextPangoCtx = nullptr;
PangoLayout *gTextPangoLayout = nullptr;
PangoContext *gIconPangoCtx = nullptr;
PangoLayout *gIconPangoLayout = nullptr;

cairo_font_options_t *getTextFontOptions() {
  static cairo_font_options_t *fo = []() {
    auto *o = cairo_font_options_create();
    cairo_font_options_set_antialias(o, CAIRO_ANTIALIAS_GRAY);
    cairo_font_options_set_hint_metrics(o, CAIRO_HINT_METRICS_OFF);
    cairo_font_options_set_hint_style(o, CAIRO_HINT_STYLE_SLIGHT);
    return o;
  }();
  return fo;
}

cairo_font_options_t *getIconFontOptions() {
  static cairo_font_options_t *fo = []() {
    auto *o = cairo_font_options_create();
    cairo_font_options_set_antialias(o, CAIRO_ANTIALIAS_GRAY);
    cairo_font_options_set_hint_metrics(o, CAIRO_HINT_METRICS_OFF);
    cairo_font_options_set_hint_style(o, CAIRO_HINT_STYLE_NONE);
    return o;
  }();
  return fo;
}

PangoLayout *sharedTextLayout() {
  if (!gTextPangoLayout) {
    PangoFontMap *fm = pango_cairo_font_map_get_default();
    gTextPangoCtx = pango_font_map_create_context(fm);
    pango_cairo_context_set_font_options(gTextPangoCtx, getTextFontOptions());
    gTextPangoLayout = pango_layout_new(gTextPangoCtx);
  }
  return gTextPangoLayout;
}

PangoLayout *sharedIconLayout() {
  if (!gIconPangoLayout) {
    PangoFontMap *fm = pango_cairo_font_map_get_default();
    gIconPangoCtx = pango_font_map_create_context(fm);
    pango_cairo_context_set_font_options(gIconPangoCtx, getIconFontOptions());
    gIconPangoLayout = pango_layout_new(gIconPangoCtx);
  }
  return gIconPangoLayout;
}

PangoFontDescription *getCachedTextFontDesc(const std::string &family,
                                            double sizePx, int weight) {
  // Quantize size to 0.5px and weight to 2 buckets to prevent variable-font
  // FT_Face cache bloat
  int halfPx = std::max(2, static_cast<int>(std::round(sizePx * 2.0)));
  int qWeight = (weight >= 550) ? 600 : 450;

  char keyBuf[192];
  std::snprintf(keyBuf, sizeof(keyBuf), "%s#%d#%d", family.c_str(), halfPx,
                qWeight);
  std::string key(keyBuf);

  if (auto it = gFontDescCache.find(key); it != gFontDescCache.end()) {
    return it->second;
  }
  if (gFontDescCache.size() >= 64) {
    for (auto &kv : gFontDescCache) {
      if (kv.second)
        pango_font_description_free(kv.second);
    }
    gFontDescCache.clear();
  }

  PangoFontDescription *desc = pango_font_description_new();
  pango_font_description_set_family(desc, family.c_str());
  pango_font_description_set_absolute_size(desc, (halfPx * 0.5) * PANGO_SCALE);
  pango_font_description_set_weight(desc, static_cast<PangoWeight>(qWeight));
  char vars[64];
  std::snprintf(vars, sizeof(vars), "wght=%d,wdth=100,opsz=18", qWeight);
  pango_font_description_set_variations(desc, vars);
  gFontDescCache[key] = desc;
  return desc;
}

PangoFontDescription *getCachedIconFontDesc(int sizePx, bool filled) {
  char keyBuf[64];
  std::snprintf(keyBuf, sizeof(keyBuf), "__mat#%d#%d", sizePx, filled ? 1 : 0);
  std::string key(keyBuf);

  if (auto it = gFontDescCache.find(key); it != gFontDescCache.end()) {
    return it->second;
  }

  PangoFontDescription *desc = pango_font_description_new();
  pango_font_description_set_family(desc, "Material Symbols Rounded");
  pango_font_description_set_absolute_size(desc,
                                           std::max(1, sizePx) * PANGO_SCALE);
  // Keep opsz constant (24) so FreeType/HarfBuzz only instantiates 2
  // variable-font faces total!
  pango_font_description_set_variations(
      desc, filled ? "FILL=1,wght=600,opsz=24" : "FILL=0,wght=400,opsz=24");
  gFontDescCache[key] = desc;
  return desc;
}

} // namespace

void clearCairoRenderCaches() {
  for (auto &kv : gSymbolMaskCache) {
    if (kv.second.surf)
      cairo_surface_destroy(kv.second.surf);
  }
  gSymbolMaskCache.clear();
  for (auto &kv : gFontDescCache) {
    if (kv.second)
      pango_font_description_free(kv.second);
  }
  gFontDescCache.clear();
}

void setColor(cairo_t *cr, const Color &c, double extraAlpha) {
  cairo_set_source_rgba(cr, c.r, c.g, c.b, Color::clamp01(c.a * extraAlpha));
}

void roundedRectPath(cairo_t *cr, double x, double y, double w, double h,
                     double radius) {
  if (w <= 0.0 || h <= 0.0)
    return;
  double r = std::min({radius, w * 0.5, h * 0.5});
  r = std::max(0.0, r);
  const double pi2 = 1.5707963267948966;

  cairo_new_sub_path(cr);
  if (r <= 0.01) {
    cairo_rectangle(cr, x, y, w, h);
    return;
  }
  cairo_arc(cr, x + w - r, y + r, r, -pi2, 0.0);
  cairo_arc(cr, x + w - r, y + h - r, r, 0.0, pi2);
  cairo_arc(cr, x + r, y + h - r, r, pi2, 2.0 * pi2);
  cairo_arc(cr, x + r, y + r, r, 2.0 * pi2, 3.0 * pi2);
  cairo_close_path(cr);
}

void drawRoundedRect(cairo_t *cr, double x, double y, double w, double h,
                     double radius, const Color &fill, const Color &border,
                     double borderWidth) {
  if (w <= 0.0 || h <= 0.0)
    return;
  if (fill.a > 0.001) {
    roundedRectPath(cr, x, y, w, h, radius);
    ldock::ui::setColor(cr, fill);
    cairo_fill(cr);
  }
  if (borderWidth > 0.0 && border.a > 0.001) {
    double half = borderWidth * 0.5;
    roundedRectPath(cr, x + half, y + half, w - borderWidth, h - borderWidth,
                    std::max(0.0, radius - half));
    ldock::ui::setColor(cr, border);
    cairo_set_line_width(cr, borderWidth);
    cairo_stroke(cr);
  }
}

void drawSoftShadow(cairo_t *cr, double x, double y, double w, double h,
                    double radius, const Color &baseShadowColor, double spread,
                    double offsetY) {
  if (w <= 0.0 || h <= 0.0 || baseShadowColor.a <= 0.001)
    return;
  const int steps = 5;
  for (int i = steps; i >= 1; --i) {
    double t = static_cast<double>(i) / steps;
    double pad = spread * t;
    double alpha = baseShadowColor.a * 0.24 * (1.0 - t * 0.72);
    roundedRectPath(cr, x - pad, y - pad * 0.4 + offsetY * t, w + pad * 2.0,
                    h + pad * 1.4, radius + pad * 0.6);
    cairo_set_source_rgba(cr, baseShadowColor.r, baseShadowColor.g,
                          baseShadowColor.b, alpha);
    cairo_fill(cr);
  }
}

Vec2 measureTextNoCr(const std::string &text, const std::string &fontFamily,
                     double fontSizePx, int weight) {
  if (text.empty())
    return {0.0, 0.0};
  PangoLayout *layout = sharedTextLayout();
  pango_layout_set_width(layout, -1);
  pango_layout_set_height(layout, -1);
  pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
  pango_layout_set_single_paragraph_mode(layout, TRUE);
  pango_layout_set_font_description(
      layout, getCachedTextFontDesc(fontFamily, fontSizePx, weight));
  pango_layout_set_text(layout, text.data(), static_cast<int>(text.size()));

  PangoRectangle log{};
  pango_layout_get_extents(layout, nullptr, &log);
  return {static_cast<double>(log.width) / static_cast<double>(PANGO_SCALE),
          static_cast<double>(log.height) / static_cast<double>(PANGO_SCALE)};
}

Vec2 measureText(cairo_t * /*cr*/, const std::string &text,
                 const std::string &fontFamily, double fontSizePx, int weight) {
  return measureTextNoCr(text, fontFamily, fontSizePx, weight);
}

void drawText(cairo_t *cr, const std::string &text,
              const std::string &fontFamily, double fontSizePx,
              const Color &color, double x, double y, double w, double h,
              TextAlign align, bool elideMiddle, int weight, int maxLines,
              bool wrap) {
  if (text.empty() || w <= 1.0 || color.a <= 0.001)
    return;

  PangoLayout *layout = sharedTextLayout();
  pango_layout_set_font_description(
      layout, getCachedTextFontDesc(fontFamily, fontSizePx, weight));
  pango_layout_set_width(layout, static_cast<int>(std::round(w * PANGO_SCALE)));

  if (wrap) {
    pango_layout_set_single_paragraph_mode(layout, FALSE);
    pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
    pango_layout_set_height(layout, maxLines > 0 ? -maxLines : -1);
  } else {
    pango_layout_set_single_paragraph_mode(layout, TRUE);
    pango_layout_set_height(layout, -1);
  }

  pango_layout_set_ellipsize(layout, elideMiddle ? PANGO_ELLIPSIZE_MIDDLE
                                                 : PANGO_ELLIPSIZE_END);
  if (align == TextAlign::Center) {
    pango_layout_set_alignment(layout, PANGO_ALIGN_CENTER);
  } else if (align == TextAlign::Right) {
    pango_layout_set_alignment(layout, PANGO_ALIGN_RIGHT);
  } else {
    pango_layout_set_alignment(layout, PANGO_ALIGN_LEFT);
  }

  pango_layout_set_text(layout, text.data(), static_cast<int>(text.size()));

  PangoRectangle log{};
  pango_layout_get_extents(layout, nullptr, &log);
  double logH =
      static_cast<double>(log.height) / static_cast<double>(PANGO_SCALE);
  double drawY = wrap ? y : (y + (h - logH) * 0.5);

  cairo_save(cr);
  cairo_rectangle(cr, x, std::min(y, drawY), w, std::max(h, logH));
  cairo_clip(cr);
  cairo_move_to(cr, x, drawY);
  ldock::ui::setColor(cr, color);
  pango_cairo_show_layout(cr, layout);
  cairo_restore(cr);
}

void drawMaterialSymbol(cairo_t *cr, const std::string &symbolName,
                        double iconSizePx, const Color &color, double centerX,
                        double centerY, bool filled) {
  if (symbolName.empty() || color.a <= 0.001)
    return;

  double clampedPx = std::max(1.0, iconSizePx);
  int rasterPx = std::max(1, static_cast<int>(std::round(clampedPx)));

  char keyBuf[96];
  std::snprintf(keyBuf, sizeof(keyBuf), "%s#%d#%d", symbolName.c_str(),
                rasterPx, filled ? 1 : 0);
  std::string key(keyBuf);

  SymbolMask mask;
  auto it = gSymbolMaskCache.find(key);
  if (it != gSymbolMaskCache.end()) {
    mask = it->second;
  } else {
    if (gSymbolMaskCache.size() >= 128) {
      for (auto &kv : gSymbolMaskCache) {
        if (kv.second.surf)
          cairo_surface_destroy(kv.second.surf);
      }
      gSymbolMaskCache.clear();
    }

    PangoLayout *layout = sharedIconLayout();
    pango_layout_set_width(layout, -1);
    pango_layout_set_height(layout, -1);
    pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
    pango_layout_set_single_paragraph_mode(layout, TRUE);
    pango_layout_set_font_description(layout,
                                      getCachedIconFontDesc(rasterPx, filled));
    pango_layout_set_text(layout, symbolName.data(),
                          static_cast<int>(symbolName.size()));

    PangoRectangle ink{}, log{};
    pango_layout_get_extents(layout, &ink, &log);
    double logW =
        static_cast<double>(log.width) / static_cast<double>(PANGO_SCALE);
    double logH =
        static_cast<double>(log.height) / static_cast<double>(PANGO_SCALE);
    double inkX = static_cast<double>(ink.x) / static_cast<double>(PANGO_SCALE);
    double inkY = static_cast<double>(ink.y) / static_cast<double>(PANGO_SCALE);
    double inkR = inkX + static_cast<double>(ink.width) /
                             static_cast<double>(PANGO_SCALE);
    double inkB = inkY + static_cast<double>(ink.height) /
                             static_cast<double>(PANGO_SCALE);

    int minX = static_cast<int>(std::floor(std::min(0.0, inkX))) - 1;
    int minY = static_cast<int>(std::floor(std::min(0.0, inkY))) - 1;
    int maxX = static_cast<int>(std::ceil(std::max(logW, inkR))) + 1;
    int maxY = static_cast<int>(std::ceil(std::max(logH, inkB))) + 1;
    int surfW = std::max(2, maxX - minX);
    int surfH = std::max(2, maxY - minY);

    cairo_surface_t *a8 =
        cairo_image_surface_create(CAIRO_FORMAT_A8, surfW, surfH);
    cairo_t *mcr = cairo_create(a8);
    cairo_set_operator(mcr, CAIRO_OPERATOR_CLEAR);
    cairo_paint(mcr);
    cairo_set_operator(mcr, CAIRO_OPERATOR_OVER);
    cairo_set_source_rgba(mcr, 1.0, 1.0, 1.0, 1.0);
    cairo_move_to(mcr, -minX, -minY);
    pango_cairo_show_layout(mcr, layout);
    cairo_destroy(mcr);
    cairo_surface_flush(a8);

    mask.surf = a8;
    mask.offsetX = -minX + logW * 0.5;
    mask.offsetY = -minY + logH * 0.5;
    gSymbolMaskCache[key] = mask;
  }

  if (!mask.surf)
    return;
  double scaleRatio = clampedPx / static_cast<double>(rasterPx);

  cairo_save(cr);
  ldock::ui::setColor(cr, color);
  cairo_translate(cr, centerX, centerY);
  if (std::abs(scaleRatio - 1.0) > 0.008) {
    cairo_scale(cr, scaleRatio, scaleRatio);
  }
  cairo_mask_surface(cr, mask.surf, -mask.offsetX, -mask.offsetY);
  cairo_restore(cr);
}

void drawSurfaceScaled(cairo_t *cr, cairo_surface_t *surf, double x, double y,
                       double w, double h, double radius, double alpha) {
  if (!surf || w <= 0.0 || h <= 0.0 || alpha <= 0.001)
    return;
  int sw = cairo_image_surface_get_width(surf);
  int sh = cairo_image_surface_get_height(surf);
  if (sw <= 0 || sh <= 0)
    return;

  cairo_save(cr);
  if (radius > 0.0) {
    roundedRectPath(cr, x, y, w, h, radius);
    cairo_clip(cr);
  }
  cairo_translate(cr, x, y);
  double sx = w / sw;
  double sy = h / sh;
  bool exactSize = (std::abs(sx - 1.0) < 0.005 && std::abs(sy - 1.0) < 0.005);
  if (!exactSize) {
    cairo_scale(cr, sx, sy);
  }
  cairo_set_source_surface(cr, surf, 0.0, 0.0);
  cairo_pattern_set_filter(cairo_get_source(cr), exactSize
                                                     ? CAIRO_FILTER_NEAREST
                                                     : CAIRO_FILTER_BILINEAR);
  if (alpha >= 0.999) {
    cairo_paint(cr);
  } else {
    cairo_paint_with_alpha(cr, alpha);
  }
  cairo_restore(cr);
}

} // namespace ldock::ui
