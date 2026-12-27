#include "services/IconTheme.hpp"
#include "core/ConfigManager.hpp"

#include <glib.h>
#include <librsvg/rsvg.h>
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_FAILURE_STRINGS
#include <stb_image.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <malloc.h>
#include <sstream>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_set>

namespace fs = std::filesystem;

namespace ldock {

namespace {

constexpr size_t kMaxIconSurfaceCacheEntries = 128;
constexpr size_t kMaxThumbCacheEntries = 256;
constexpr size_t kMaxThumbQueueEntries = 48;

bool isRegularFileFast(const std::string &path) {
  struct stat st{};
  return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

bool isDirectoryFast(const std::string &path) {
  struct stat st{};
  return ::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

std::string trimStr(const std::string &s) {
  size_t a = 0;
  while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a])))
    ++a;
  size_t b = s.size();
  while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1])))
    --b;
  return s.substr(a, b - a);
}

std::string toLowerStr(const std::string &s) {
  std::string out = s;
  for (char &c : out)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

void pruneSurfaceMap(std::unordered_map<std::string, cairo_surface_t *> &cache,
                     size_t maxEntries) {
  if (cache.size() < maxEntries)
    return;
  for (auto &kv : cache) {
    if (kv.second)
      cairo_surface_destroy(kv.second);
  }
  cache.clear();
}

} // namespace

IconTheme::IconTheme() {
  thumbEventFd_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);

  std::string home = ConfigManager::homeDir();
  const char *xdgCache = std::getenv("XDG_CACHE_HOME");
  std::string cacheHome =
      (xdgCache && *xdgCache) ? std::string(xdgCache) : (home + "/.cache");
  xdgThumbNormalDir_ = cacheHome + "/thumbnails/normal";
  xdgThumbLargeDir_ = cacheHome + "/thumbnails/large";

  reloadTheme();
  startThumbWorker();
}

IconTheme::~IconTheme() {
  stopThumbWorker();
  if (thumbEventFd_ >= 0) {
    close(thumbEventFd_);
    thumbEventFd_ = -1;
  }
  clearSurfaceCaches();
}

void IconTheme::startThumbWorker() {
  if (thumbThread_.joinable())
    return;
  thumbStop_ = false;
  thumbThread_ = std::thread(&IconTheme::thumbWorkerLoop, this);
}

void IconTheme::stopThumbWorker() {
  {
    std::lock_guard<std::mutex> lk(thumbMtx_);
    thumbStop_ = true;
    thumbQueue_.clear();
    thumbCompleted_.clear();
  }
  thumbCv_.notify_all();
  if (thumbThread_.joinable())
    thumbThread_.join();
}

void IconTheme::clearSurfaceCaches() {
  for (auto &kv : iconCache_)
    if (kv.second)
      cairo_surface_destroy(kv.second);
  for (auto &kv : monoCache_)
    if (kv.second)
      cairo_surface_destroy(kv.second);
  for (auto &kv : backdropCache_)
    if (kv.second)
      cairo_surface_destroy(kv.second);
  iconCache_.clear();
  monoCache_.clear();
  backdropCache_.clear();

  clearThumbnailCache();
  malloc_trim(0);
}

void IconTheme::clearThumbnailCache() {
  {
    std::lock_guard<std::mutex> lk(thumbMtx_);
    ++thumbGeneration_;
    thumbQueue_.clear();
    thumbCompleted_.clear();
  }
  thumbFailedKeys_.clear();
  if (thumbLruMap_.empty())
    return;
  for (auto &kv : thumbLruMap_) {
    if (kv.second.surf)
      cairo_surface_destroy(kv.second.surf);
  }
  thumbLruMap_.clear();
  thumbLruOrder_.clear();
  malloc_trim(0);
}

void IconTheme::insertThumbLru(const std::string &key, cairo_surface_t *surf) {
  if (auto it = thumbLruMap_.find(key); it != thumbLruMap_.end()) {
    if (it->second.surf && it->second.surf != surf)
      cairo_surface_destroy(it->second.surf);
    it->second.surf = surf;
    thumbLruOrder_.splice(thumbLruOrder_.begin(), thumbLruOrder_,
                          it->second.lruIt);
    return;
  }
  while (thumbLruMap_.size() >= kMaxThumbCacheEntries &&
         !thumbLruOrder_.empty()) {
    const std::string &evictKey = thumbLruOrder_.back();
    if (auto it = thumbLruMap_.find(evictKey); it != thumbLruMap_.end()) {
      if (it->second.surf)
        cairo_surface_destroy(it->second.surf);
      thumbLruMap_.erase(it);
    }
    thumbLruOrder_.pop_back();
  }
  thumbLruOrder_.push_front(key);
  thumbLruMap_.emplace(key, ThumbCacheEntry{surf, thumbLruOrder_.begin()});
}

void IconTheme::enqueueThumbRequest(const std::string &key,
                                    const std::string &imagePath,
                                    int pixelSize) {
  {
    std::lock_guard<std::mutex> lk(thumbMtx_);
    if (thumbStop_)
      return;
    if (thumbInFlightKey_ == key)
      return;
    for (size_t i = 0; i < thumbQueue_.size(); ++i) {
      if (thumbQueue_[i].key == key) {
        if (i + 1 < thumbQueue_.size()) {
          ThumbRequest req = std::move(thumbQueue_[i]);
          thumbQueue_.erase(thumbQueue_.begin() + static_cast<ptrdiff_t>(i));
          thumbQueue_.push_back(std::move(req));
        }
        return;
      }
    }
    if (thumbQueue_.size() >= kMaxThumbQueueEntries) {
      thumbQueue_.erase(thumbQueue_.begin());
    }
    thumbQueue_.push_back(ThumbRequest{key, imagePath, pixelSize});
  }
  thumbCv_.notify_one();
}

std::vector<uint32_t>
IconTheme::decodeThumbnailPixels(const std::string &imagePath,
                                 int pixelSize) const {
  if (imagePath.empty() || pixelSize <= 0)
    return {};

  struct stat srcSt{};
  if (::stat(imagePath.c_str(), &srcSt) != 0 || !S_ISREG(srcSt.st_mode))
    return {};

  std::string decodePath = imagePath;

  // Prefer pre-generated XDG thumbnail PNGs
  // (~/.cache/thumbnails/{normal,large}) so multi-megapixel camera JPEGs decode
  // in <0.5ms instead of >100ms.
  if (gchar *uri = g_filename_to_uri(imagePath.c_str(), nullptr, nullptr)) {
    if (gchar *md5 = g_compute_checksum_for_string(G_CHECKSUM_MD5, uri, -1)) {
      const std::string *dirs[2] = {
          pixelSize <= 128 ? &xdgThumbNormalDir_ : &xdgThumbLargeDir_,
          pixelSize <= 128 ? &xdgThumbLargeDir_ : &xdgThumbNormalDir_};
      for (const std::string *dir : dirs) {
        if (dir->empty())
          continue;
        std::string cand = *dir + "/" + md5 + ".png";
        struct stat tSt{};
        if (::stat(cand.c_str(), &tSt) == 0 && S_ISREG(tSt.st_mode) &&
            tSt.st_mtime >= srcSt.st_mtime) {
          decodePath = std::move(cand);
          break;
        }
      }
      g_free(md5);
    }
    g_free(uri);
  }

  int iw = 0, ih = 0, ich = 0;
  if (!stbi_info(decodePath.c_str(), &iw, &ih, &ich) || iw <= 0 || ih <= 0 ||
      iw > 16384 || ih > 16384) {
    return {};
  }

  int w = 0, h = 0, ch = 0;
  unsigned char *pixels = stbi_load(decodePath.c_str(), &w, &h, &ch, 4);
  if (!pixels || w <= 0 || h <= 0) {
    if (pixels)
      stbi_image_free(pixels);
    return {};
  }

  // Center-crop square region and decimate directly to pixelSize x pixelSize
  // ARGB32
  int cropSide = std::min(w, h);
  int cropX0 = (w - cropSide) / 2;
  int cropY0 = (h - cropSide) / 2;

  std::vector<uint32_t> out(static_cast<size_t>(pixelSize) *
                            static_cast<size_t>(pixelSize));

  if (cropSide >= pixelSize) {
    for (int dy = 0; dy < pixelSize; ++dy) {
      int sy0 = cropY0 + static_cast<int>(
                             (static_cast<int64_t>(dy) * cropSide) / pixelSize);
      int sy1 =
          cropY0 +
          std::max(static_cast<int>((static_cast<int64_t>(dy) * cropSide) /
                                    pixelSize) +
                       1,
                   static_cast<int>((static_cast<int64_t>(dy + 1) * cropSide) /
                                    pixelSize));
      sy1 = std::min(sy1, h);
      int stepY = std::max(1, (sy1 - sy0 + 3) / 4);
      uint32_t *dstRow = out.data() + static_cast<size_t>(dy) * pixelSize;

      for (int dx = 0; dx < pixelSize; ++dx) {
        int sx0 =
            cropX0 +
            static_cast<int>((static_cast<int64_t>(dx) * cropSide) / pixelSize);
        int sx1 =
            cropX0 +
            std::max(
                static_cast<int>((static_cast<int64_t>(dx) * cropSide) /
                                 pixelSize) +
                    1,
                static_cast<int>((static_cast<int64_t>(dx + 1) * cropSide) /
                                 pixelSize));
        sx1 = std::min(sx1, w);
        int stepX = std::max(1, (sx1 - sx0 + 3) / 4);

        uint32_t sumPr = 0, sumPg = 0, sumPb = 0, sumA = 0, count = 0;
        for (int sy = sy0; sy < sy1; sy += stepY) {
          const unsigned char *srcRow =
              pixels + static_cast<size_t>(sy) * w * 4;
          for (int sx = sx0; sx < sx1; sx += stepX) {
            uint8_t r = srcRow[sx * 4 + 0];
            uint8_t g = srcRow[sx * 4 + 1];
            uint8_t b = srcRow[sx * 4 + 2];
            uint8_t a = srcRow[sx * 4 + 3];
            sumPr += (static_cast<uint32_t>(r) * a + 127) / 255;
            sumPg += (static_cast<uint32_t>(g) * a + 127) / 255;
            sumPb += (static_cast<uint32_t>(b) * a + 127) / 255;
            sumA += a;
            ++count;
          }
        }
        dstRow[dx] = count > 0
                         ? (((sumA / count) << 24) | ((sumPr / count) << 16) |
                            ((sumPg / count) << 8) | (sumPb / count))
                         : 0;
      }
    }
  } else {
    double invScale = static_cast<double>(cropSide) / pixelSize;
    for (int dy = 0; dy < pixelSize; ++dy) {
      double sy = cropY0 + (dy + 0.5) * invScale - 0.5;
      int y0 = std::clamp(static_cast<int>(std::floor(sy)), 0, h - 1);
      int y1 = std::clamp(y0 + 1, 0, h - 1);
      double fy = std::clamp(sy - y0, 0.0, 1.0);
      uint32_t *dstRow = out.data() + static_cast<size_t>(dy) * pixelSize;
      const unsigned char *row0 = pixels + static_cast<size_t>(y0) * w * 4;
      const unsigned char *row1 = pixels + static_cast<size_t>(y1) * w * 4;

      for (int dx = 0; dx < pixelSize; ++dx) {
        double sx = cropX0 + (dx + 0.5) * invScale - 0.5;
        int x0 = std::clamp(static_cast<int>(std::floor(sx)), 0, w - 1);
        int x1 = std::clamp(x0 + 1, 0, w - 1);
        double fx = std::clamp(sx - x0, 0.0, 1.0);

        double w00 = (1.0 - fx) * (1.0 - fy);
        double w10 = fx * (1.0 - fy);
        double w01 = (1.0 - fx) * fy;
        double w11 = fx * fy;

        auto sample = [&](int c) -> uint32_t {
          double v = row0[x0 * 4 + c] * w00 + row0[x1 * 4 + c] * w10 +
                     row1[x0 * 4 + c] * w01 + row1[x1 * 4 + c] * w11;
          return static_cast<uint32_t>(std::clamp(std::round(v), 0.0, 255.0));
        };
        uint32_t r = sample(0), g = sample(1), b = sample(2), a = sample(3);
        uint32_t pr = (r * a + 127) / 255;
        uint32_t pg = (g * a + 127) / 255;
        uint32_t pb = (b * a + 127) / 255;
        dstRow[dx] = (a << 24) | (pr << 16) | (pg << 8) | pb;
      }
    }
  }

  stbi_image_free(pixels);
  return out;
}

void IconTheme::thumbWorkerLoop() {
  for (;;) {
    ThumbRequest req;
    uint64_t gen = 0;
    {
      std::unique_lock<std::mutex> lk(thumbMtx_);
      thumbCv_.wait(lk, [&]() { return thumbStop_ || !thumbQueue_.empty(); });
      if (thumbStop_)
        return;
      req = std::move(thumbQueue_.back());
      thumbQueue_.pop_back();
      gen = thumbGeneration_;
      thumbInFlightKey_ = req.key;
    }

    std::vector<uint32_t> px =
        decodeThumbnailPixels(req.imagePath, req.pixelSize);

    bool notify = false;
    {
      std::lock_guard<std::mutex> lk(thumbMtx_);
      thumbInFlightKey_.clear();
      if (!thumbStop_ && gen == thumbGeneration_) {
        thumbCompleted_.push_back(
            ThumbResult{std::move(req.key), req.pixelSize, gen, std::move(px)});
        notify = true;
      }
    }
    if (notify && thumbEventFd_ >= 0) {
      uint64_t one = 1;
      ssize_t ignored = ::write(thumbEventFd_, &one, sizeof(one));
      (void)ignored;
    }
  }
}

bool IconTheme::processCompletedThumbnails() {
  if (thumbEventFd_ >= 0) {
    uint64_t val = 0;
    while (::read(thumbEventFd_, &val, sizeof(val)) > 0) {
    }
  }

  std::vector<ThumbResult> done;
  uint64_t curGen = 0;
  {
    std::lock_guard<std::mutex> lk(thumbMtx_);
    done.swap(thumbCompleted_);
    curGen = thumbGeneration_;
  }
  if (done.empty())
    return false;

  bool addedValid = false;
  for (const auto &res : done) {
    if (res.generation != curGen)
      continue;
    if (res.pixels.empty() || res.pixelSize <= 0) {
      thumbFailedKeys_.insert(res.key);
      continue;
    }
    cairo_surface_t *surf = cairo_image_surface_create(
        CAIRO_FORMAT_ARGB32, res.pixelSize, res.pixelSize);
    cairo_surface_flush(surf);
    unsigned char *dst = cairo_image_surface_get_data(surf);
    int stride = cairo_image_surface_get_stride(surf);
    size_t rowBytes = static_cast<size_t>(res.pixelSize) * sizeof(uint32_t);
    for (int y = 0; y < res.pixelSize; ++y) {
      std::memcpy(dst + y * stride,
                  res.pixels.data() + static_cast<size_t>(y) * res.pixelSize,
                  rowBytes);
    }
    cairo_surface_mark_dirty(surf);
    insertThumbLru(res.key, surf);
    addedValid = true;
  }
  return addedValid;
}

static std::string readIniValue(const std::string &path,
                                const std::string &section,
                                const std::string &key) {
  std::ifstream ifs(path);
  if (!ifs.is_open())
    return "";
  std::string line;
  std::string curSec;
  while (std::getline(ifs, line)) {
    line = trimStr(line);
    if (line.empty() || line[0] == '#')
      continue;
    if (line.front() == '[' && line.back() == ']') {
      curSec = line.substr(1, line.size() - 2);
      continue;
    }
    if (!section.empty() && curSec != section)
      continue;
    auto eq = line.find('=');
    if (eq == std::string::npos)
      continue;
    if (trimStr(line.substr(0, eq)) == key) {
      return trimStr(line.substr(eq + 1));
    }
  }
  return "";
}

void IconTheme::collectThemeChain(const std::string &themeName,
                                  std::vector<std::string> &outChain) {
  if (themeName.empty())
    return;
  if (std::find(outChain.begin(), outChain.end(), themeName) != outChain.end())
    return;
  outChain.push_back(themeName);

  for (const auto &base : iconBaseDirs_) {
    std::string idx = base + "/" + themeName + "/index.theme";
    if (!isRegularFileFast(idx))
      continue;
    std::string inherits = readIniValue(idx, "Icon Theme", "Inherits");
    if (!inherits.empty()) {
      std::stringstream ss(inherits);
      std::string parent;
      while (std::getline(ss, parent, ',')) {
        parent = trimStr(parent);
        if (!parent.empty())
          collectThemeChain(parent, outChain);
      }
    }
    break;
  }
}

void IconTheme::reloadTheme() {
  clearSurfaceCaches();
  pathCache_.clear();
  iconBaseDirs_.clear();
  themeChain_.clear();
  themeSearchDirs_.clear();

  std::string home = ConfigManager::homeDir();
  std::string cfg = ConfigManager::configDir();
  const char *xdgDataHome = std::getenv("XDG_DATA_HOME");
  std::string dataHome = (xdgDataHome && *xdgDataHome)
                             ? std::string(xdgDataHome)
                             : (home + "/.local/share");

  auto addBaseDir = [&](const std::string &d) {
    if (!d.empty() && isDirectoryFast(d)) {
      if (std::find(iconBaseDirs_.begin(), iconBaseDirs_.end(), d) ==
          iconBaseDirs_.end()) {
        iconBaseDirs_.push_back(d);
      }
    }
  };

  addBaseDir(home + "/.icons");
  addBaseDir(dataHome + "/icons");
  addBaseDir(dataHome + "/flatpak/exports/share/icons");

  const char *xdgDataDirs = std::getenv("XDG_DATA_DIRS");
  std::string dataDirs =
      (xdgDataDirs && *xdgDataDirs)
          ? std::string(xdgDataDirs)
          : "/var/lib/flatpak/exports/share:/usr/local/share:/usr/share";
  std::stringstream ss(dataDirs);
  std::string item;
  while (std::getline(ss, item, ':')) {
    if (!item.empty())
      addBaseDir(item + "/icons");
  }

  // Detect active icon theme
  std::vector<std::string> primaryThemes;
  std::string gtk4 = readIniValue(cfg + "/gtk-4.0/settings.ini", "Settings",
                                  "gtk-icon-theme-name");
  std::string gtk3 = readIniValue(cfg + "/gtk-3.0/settings.ini", "Settings",
                                  "gtk-icon-theme-name");
  std::string kde = readIniValue(cfg + "/kdeglobals", "Icons", "Theme");
  if (!gtk4.empty())
    primaryThemes.push_back(gtk4);
  if (!gtk3.empty())
    primaryThemes.push_back(gtk3);
  if (!kde.empty())
    primaryThemes.push_back(kde);
  primaryThemes.push_back("Papirus-Dark");
  primaryThemes.push_back("Papirus");
  primaryThemes.push_back("Adwaita");
  primaryThemes.push_back("breeze-dark");
  primaryThemes.push_back("breeze");
  primaryThemes.push_back("hicolor");

  for (const auto &t : primaryThemes) {
    collectThemeChain(t, themeChain_);
  }

  // Pre-resolve existing theme subdirectories once so icon lookup only checks
  // real folders
  static const char *const subdirs[] = {
      "scalable/apps",    "scalable/places",  "scalable/mimetypes",
      "scalable/devices", "scalable/actions", "scalable/categories",
      "128x128/apps",     "128x128/places",   "128x128/mimetypes",
      "128x128/devices",  "96x96/apps",       "96x96/places",
      "96x96/mimetypes",  "64x64/apps",       "64x64/places",
      "64x64/mimetypes",  "64x64/devices",    "48x48/apps",
      "48x48/places",     "48x48/mimetypes",  "48x48/devices",
      "256x256/apps",     "256x256/places",   "512x512/apps",
      "32x32/apps",       "32x32/places",     "32x32/mimetypes",
      "24x24/apps",       "22x22/apps",       "16x16/apps",
      "apps/scalable",    "places/scalable",  "mimetypes/scalable",
      "devices/scalable", "apps/64",          "places/64",
      "mimetypes/64",     "apps/48",          "places/48",
      "mimetypes/48",     "apps/128",         "places/128",
      "apps/32",          "places/32"};

  std::unordered_set<std::string> seenDirs;
  for (const auto &themeName : themeChain_) {
    for (const auto &base : iconBaseDirs_) {
      std::string themeDir = base + "/" + themeName;
      if (!isDirectoryFast(themeDir))
        continue;
      for (const char *sub : subdirs) {
        std::string dir = themeDir + "/" + sub;
        if (isDirectoryFast(dir) && seenDirs.insert(dir).second) {
          themeSearchDirs_.push_back(std::move(dir));
        }
      }
    }
  }
}

std::string IconTheme::findInSearchDirs(const std::string &iconName) const {
  static const char *const exts[] = {".svg", ".png"};
  std::string cand;
  cand.reserve(128);
  for (const auto &dir : themeSearchDirs_) {
    for (const char *ext : exts) {
      cand.assign(dir);
      cand.push_back('/');
      cand.append(iconName);
      cand.append(ext);
      if (isRegularFileFast(cand)) {
        return cand;
      }
    }
  }
  return "";
}

std::string IconTheme::resolveIconPath(const std::string &nameOrPath) {
  if (nameOrPath.empty())
    return "";
  std::string key = nameOrPath;
  if (key.rfind("file://", 0) == 0)
    key = key.substr(7);

  if (auto it = pathCache_.find(key); it != pathCache_.end()) {
    return it->second;
  }

  if (key[0] == '/') {
    if (isRegularFileFast(key)) {
      pathCache_[key] = key;
      return key;
    }
    pathCache_[key] = "";
    return "";
  }

  // Strip extension if user passed icon.png or icon.svg
  std::string stem = key;
  if (stem.size() > 4) {
    std::string ext = toLowerStr(stem.substr(stem.size() - 4));
    if (ext == ".png" || ext == ".svg" || ext == ".xpm") {
      stem = stem.substr(0, stem.size() - 4);
    }
  }

  std::string found = findInSearchDirs(stem);
  if (!found.empty()) {
    pathCache_[key] = found;
    return found;
  }

  // Check /usr/share/pixmaps
  for (const char *ext : {".svg", ".png", ""}) {
    std::string pix = std::string("/usr/share/pixmaps/") + stem + ext;
    if (isRegularFileFast(pix)) {
      pathCache_[key] = pix;
      return pix;
    }
  }

  pathCache_[key] = "";
  return "";
}

bool IconTheme::iconExists(const std::string &nameOrPath) {
  if (nameOrPath.empty() ||
      nameOrPath.find("image-missing") != std::string::npos)
    return false;
  return !resolveIconPath(nameOrPath).empty();
}

cairo_surface_t *IconTheme::loadRawSurface(const std::string &filePath,
                                           int targetSize, bool cropAspect) {
  if (filePath.empty() || targetSize <= 0)
    return nullptr;
  std::string low = toLowerStr(filePath);

  // 1. SVG via librsvg
  if (low.size() >= 4 && low.compare(low.size() - 4, 4, ".svg") == 0) {
    GError *err = nullptr;
    RsvgHandle *handle = rsvg_handle_new_from_file(filePath.c_str(), &err);
    if (err)
      g_error_free(err);
    if (!handle)
      return nullptr;

    cairo_surface_t *surf =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, targetSize, targetSize);
    cairo_t *cr = cairo_create(surf);
    cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    RsvgRectangle viewport{0.0, 0.0, static_cast<double>(targetSize),
                           static_cast<double>(targetSize)};
    GError *rerr = nullptr;
    gboolean ok = rsvg_handle_render_document(handle, cr, &viewport, &rerr);
    if (rerr)
      g_error_free(rerr);
    cairo_destroy(cr);
    g_object_unref(handle);
    if (!ok) {
      cairo_surface_destroy(surf);
      return nullptr;
    }
    return surf;
  }

  // 2. Raster images (PNG, JPG, GIF, BMP, TGA, etc.) via stb_image
  int w = 0, h = 0, ch = 0;
  unsigned char *pixels = stbi_load(filePath.c_str(), &w, &h, &ch, 4);
  if (!pixels || w <= 0 || h <= 0) {
    if (pixels)
      stbi_image_free(pixels);
    return nullptr;
  }

  int maxIntermediate = std::max(64, targetSize * 2);
  int rawW = w;
  int rawH = h;
  if (w > maxIntermediate || h > maxIntermediate) {
    double ds = cropAspect ? std::max(static_cast<double>(maxIntermediate) / w,
                                      static_cast<double>(maxIntermediate) / h)
                           : std::min(static_cast<double>(maxIntermediate) / w,
                                      static_cast<double>(maxIntermediate) / h);
    if (ds < 1.0) {
      rawW = std::max(1, static_cast<int>(std::round(w * ds)));
      rawH = std::max(1, static_cast<int>(std::round(h * ds)));
    }
  }

  cairo_surface_t *raw =
      cairo_image_surface_create(CAIRO_FORMAT_ARGB32, rawW, rawH);
  cairo_surface_flush(raw);
  unsigned char *dst = cairo_image_surface_get_data(raw);
  int stride = cairo_image_surface_get_stride(raw);

  if (rawW == w && rawH == h) {
    for (int y = 0; y < h; ++y) {
      uint32_t *row = reinterpret_cast<uint32_t *>(dst + y * stride);
      const unsigned char *srcRow = pixels + static_cast<size_t>(y) * w * 4;
      for (int x = 0; x < w; ++x) {
        uint8_t r = srcRow[x * 4 + 0];
        uint8_t g = srcRow[x * 4 + 1];
        uint8_t b = srcRow[x * 4 + 2];
        uint8_t a = srcRow[x * 4 + 3];
        uint32_t pr = (static_cast<uint32_t>(r) * a + 127) / 255;
        uint32_t pg = (static_cast<uint32_t>(g) * a + 127) / 255;
        uint32_t pb = (static_cast<uint32_t>(b) * a + 127) / 255;
        row[x] = (static_cast<uint32_t>(a) << 24) | (pr << 16) | (pg << 8) | pb;
      }
    }
  } else {
    for (int dy = 0; dy < rawH; ++dy) {
      int sy0 = static_cast<int>((static_cast<int64_t>(dy) * h) / rawH);
      int sy1 = std::max(
          sy0 + 1, static_cast<int>((static_cast<int64_t>(dy + 1) * h) / rawH));
      int stepY = std::max(1, (sy1 - sy0 + 3) / 4);
      uint32_t *row = reinterpret_cast<uint32_t *>(dst + dy * stride);

      for (int dx = 0; dx < rawW; ++dx) {
        int sx0 = static_cast<int>((static_cast<int64_t>(dx) * w) / rawW);
        int sx1 = std::max(
            sx0 + 1,
            static_cast<int>((static_cast<int64_t>(dx + 1) * w) / rawW));
        int stepX = std::max(1, (sx1 - sx0 + 3) / 4);

        uint32_t sumPr = 0, sumPg = 0, sumPb = 0, sumA = 0, count = 0;
        for (int sy = sy0; sy < sy1; sy += stepY) {
          const unsigned char *srcRow =
              pixels + static_cast<size_t>(sy) * w * 4;
          for (int sx = sx0; sx < sx1; sx += stepX) {
            uint8_t r = srcRow[sx * 4 + 0];
            uint8_t g = srcRow[sx * 4 + 1];
            uint8_t b = srcRow[sx * 4 + 2];
            uint8_t a = srcRow[sx * 4 + 3];
            sumPr += (static_cast<uint32_t>(r) * a + 127) / 255;
            sumPg += (static_cast<uint32_t>(g) * a + 127) / 255;
            sumPb += (static_cast<uint32_t>(b) * a + 127) / 255;
            sumA += a;
            ++count;
          }
        }
        if (count > 0) {
          row[dx] = ((sumA / count) << 24) | ((sumPr / count) << 16) |
                    ((sumPg / count) << 8) | (sumPb / count);
        } else {
          row[dx] = 0;
        }
      }
    }
  }
  cairo_surface_mark_dirty(raw);
  stbi_image_free(pixels);

  cairo_surface_t *scaled =
      cairo_image_surface_create(CAIRO_FORMAT_ARGB32, targetSize, targetSize);
  cairo_t *cr = cairo_create(scaled);
  cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
  cairo_paint(cr);
  cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

  double scaleX = static_cast<double>(targetSize) / rawW;
  double scaleY = static_cast<double>(targetSize) / rawH;
  double scale =
      cropAspect ? std::max(scaleX, scaleY) : std::min(scaleX, scaleY);
  double drawW = rawW * scale;
  double drawH = rawH * scale;
  double offX = (targetSize - drawW) * 0.5;
  double offY = (targetSize - drawH) * 0.5;

  cairo_translate(cr, offX, offY);
  cairo_scale(cr, scale, scale);
  cairo_set_source_surface(cr, raw, 0, 0);
  cairo_pattern_set_filter(cairo_get_source(cr), (rawW == w && rawH == h)
                                                     ? CAIRO_FILTER_BEST
                                                     : CAIRO_FILTER_BILINEAR);
  cairo_paint(cr);
  cairo_destroy(cr);
  cairo_surface_destroy(raw);
  return scaled;
}

cairo_surface_t *IconTheme::getIconSurface(const std::string &nameOrPath,
                                           int pixelSize) {
  if (pixelSize <= 0)
    return nullptr;
  std::string key = nameOrPath + "#" + std::to_string(pixelSize);
  if (auto it = iconCache_.find(key); it != iconCache_.end()) {
    return it->second;
  }

  pruneSurfaceMap(iconCache_, kMaxIconSurfaceCacheEntries);

  std::string path = resolveIconPath(nameOrPath);
  if (path.empty() && nameOrPath != "application-x-executable") {
    path = resolveIconPath("application-x-executable");
  }
  if (path.empty()) {
    path = resolveIconPath("folder");
  }
  cairo_surface_t *surf = loadRawSurface(path, pixelSize, false);
  iconCache_[key] = surf;
  return surf;
}

cairo_surface_t *IconTheme::getMonochromeSurface(const std::string &nameOrPath,
                                                 int pixelSize,
                                                 const Color &primary) {
  if (pixelSize <= 0)
    return nullptr;
  char keyBuf[256];
  std::snprintf(keyBuf, sizeof(keyBuf), "%s#%d#%.3f_%.3f_%.3f",
                nameOrPath.c_str(), pixelSize, primary.r, primary.g, primary.b);
  std::string key(keyBuf);
  if (auto it = monoCache_.find(key); it != monoCache_.end()) {
    return it->second;
  }

  cairo_surface_t *base = getIconSurface(nameOrPath, pixelSize);
  if (!base)
    return nullptr;

  pruneSurfaceMap(monoCache_, kMaxIconSurfaceCacheEntries);

  int w = cairo_image_surface_get_width(base);
  int h = cairo_image_surface_get_height(base);
  cairo_surface_t *mono = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);

  cairo_surface_flush(base);
  cairo_surface_flush(mono);
  const unsigned char *src = cairo_image_surface_get_data(base);
  unsigned char *dst = cairo_image_surface_get_data(mono);
  int sStride = cairo_image_surface_get_stride(base);
  int dStride = cairo_image_surface_get_stride(mono);

  for (int y = 0; y < h; ++y) {
    const uint32_t *sRow =
        reinterpret_cast<const uint32_t *>(src + y * sStride);
    uint32_t *dRow = reinterpret_cast<uint32_t *>(dst + y * dStride);
    for (int x = 0; x < w; ++x) {
      uint32_t px = sRow[x];
      uint8_t a = (px >> 24) & 0xff;
      if (a == 0) {
        dRow[x] = 0;
        continue;
      }
      double af = a / 255.0;
      double r = ((px >> 16) & 0xff) / (255.0 * af);
      double g = ((px >> 8) & 0xff) / (255.0 * af);
      double b = (px & 0xff) / (255.0 * af);

      double lum = 0.299 * r + 0.587 * g + 0.114 * b;
      r = r * 0.2 + lum * 0.8;
      g = g * 0.2 + lum * 0.8;
      b = b * 0.2 + lum * 0.8;

      r = r * 0.9 + primary.r * 0.1;
      g = g * 0.9 + primary.g * 0.1;
      b = b * 0.9 + primary.b * 0.1;

      uint8_t or_ =
          static_cast<uint8_t>(std::clamp(r * af * 255.0, 0.0, 255.0));
      uint8_t og_ =
          static_cast<uint8_t>(std::clamp(g * af * 255.0, 0.0, 255.0));
      uint8_t ob_ =
          static_cast<uint8_t>(std::clamp(b * af * 255.0, 0.0, 255.0));
      dRow[x] =
          (static_cast<uint32_t>(a) << 24) | (or_ << 16) | (og_ << 8) | ob_;
    }
  }
  cairo_surface_mark_dirty(mono);
  monoCache_[key] = mono;
  return mono;
}

static void boxBlurHorizontal(const uint32_t *src, uint32_t *dst, int w, int h,
                              int radius) {
  int div = radius * 2 + 1;
  for (int y = 0; y < h; ++y) {
    uint32_t sa = 0, sr = 0, sg = 0, sb = 0;
    const uint32_t *sRow = src + y * w;
    uint32_t *dRow = dst + y * w;
    for (int i = -radius; i <= radius; ++i) {
      uint32_t p = sRow[std::clamp(i, 0, w - 1)];
      sa += (p >> 24) & 0xff;
      sr += (p >> 16) & 0xff;
      sg += (p >> 8) & 0xff;
      sb += p & 0xff;
    }
    for (int x = 0; x < w; ++x) {
      dRow[x] = ((sa / div) << 24) | ((sr / div) << 16) | ((sg / div) << 8) |
                (sb / div);
      int pIn = std::min(x + radius + 1, w - 1);
      int pOut = std::max(x - radius, 0);
      uint32_t cIn = sRow[pIn];
      uint32_t cOut = sRow[pOut];
      sa += ((cIn >> 24) & 0xff) - ((cOut >> 24) & 0xff);
      sr += ((cIn >> 16) & 0xff) - ((cOut >> 16) & 0xff);
      sg += ((cIn >> 8) & 0xff) - ((cOut >> 8) & 0xff);
      sb += (cIn & 0xff) - (cOut & 0xff);
    }
  }
}

static void boxBlurVertical(const uint32_t *src, uint32_t *dst, int w, int h,
                            int radius) {
  int div = radius * 2 + 1;
  for (int x = 0; x < w; ++x) {
    uint32_t sa = 0, sr = 0, sg = 0, sb = 0;
    for (int i = -radius; i <= radius; ++i) {
      uint32_t p = src[std::clamp(i, 0, h - 1) * w + x];
      sa += (p >> 24) & 0xff;
      sr += (p >> 16) & 0xff;
      sg += (p >> 8) & 0xff;
      sb += p & 0xff;
    }
    for (int y = 0; y < h; ++y) {
      dst[y * w + x] = ((sa / div) << 24) | ((sr / div) << 16) |
                       ((sg / div) << 8) | (sb / div);
      int pIn = std::min(y + radius + 1, h - 1);
      int pOut = std::max(y - radius, 0);
      uint32_t cIn = src[pIn * w + x];
      uint32_t cOut = src[pOut * w + x];
      sa += ((cIn >> 24) & 0xff) - ((cOut >> 24) & 0xff);
      sr += ((cIn >> 16) & 0xff) - ((cOut >> 16) & 0xff);
      sg += ((cIn >> 8) & 0xff) - ((cOut >> 8) & 0xff);
      sb += (cIn & 0xff) - (cOut & 0xff);
    }
  }
}

cairo_surface_t *
IconTheme::getSquircleBackdropSurface(const std::string &nameOrPath,
                                      int tileSize) {
  if (tileSize <= 0)
    return nullptr;
  std::string key = nameOrPath + "#" + std::to_string(tileSize);
  if (auto it = backdropCache_.find(key); it != backdropCache_.end()) {
    return it->second;
  }

  cairo_surface_t *icon = nullptr;
  std::string prefix = nameOrPath + "#";
  for (const auto &kv : iconCache_) {
    if (kv.second && kv.first.rfind(prefix, 0) == 0) {
      int w = cairo_image_surface_get_width(kv.second);
      if (w >= 16) {
        icon = kv.second;
        break;
      }
    }
  }
  if (!icon) {
    int fgSize = std::max(22, static_cast<int>(std::round(tileSize * 0.62)));
    icon = getIconSurface(nameOrPath, fgSize);
  }
  if (!icon)
    return nullptr;

  pruneSurfaceMap(backdropCache_, kMaxIconSurfaceCacheEntries);

  int blurDim = std::clamp((tileSize + 1) / 2, 16, 64);
  cairo_surface_t *smallSurf =
      cairo_image_surface_create(CAIRO_FORMAT_ARGB32, blurDim, blurDim);
  {
    cairo_t *cr = cairo_create(smallSurf);
    cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    int iconW = std::max(1, cairo_image_surface_get_width(icon));
    int iconH = std::max(1, cairo_image_surface_get_height(icon));
    double drawDim = blurDim * 1.45;
    double offX = (blurDim - drawDim) * 0.5;
    double offY = (blurDim - drawDim) * 0.5;
    cairo_translate(cr, offX, offY);
    cairo_scale(cr, drawDim / iconW, drawDim / iconH);
    cairo_set_source_surface(cr, icon, 0, 0);
    cairo_paint(cr);
    cairo_destroy(cr);
  }

  cairo_surface_flush(smallSurf);
  unsigned char *raw = cairo_image_surface_get_data(smallSurf);
  int stride = cairo_image_surface_get_stride(smallSurf);
  uint32_t bufA[64 * 64];
  uint32_t bufB[64 * 64];
  for (int y = 0; y < blurDim; ++y) {
    const uint32_t *row = reinterpret_cast<const uint32_t *>(raw + y * stride);
    std::copy(row, row + blurDim, bufA + y * blurDim);
  }

  int radius = std::max(3, blurDim / 4);
  for (int pass = 0; pass < 3; ++pass) {
    boxBlurHorizontal(bufA, bufB, blurDim, blurDim, radius);
    boxBlurVertical(bufB, bufA, blurDim, blurDim, radius);
  }

  for (int y = 0; y < blurDim; ++y) {
    uint32_t *row = reinterpret_cast<uint32_t *>(raw + y * stride);
    for (int x = 0; x < blurDim; ++x) {
      uint32_t px = bufA[y * blurDim + x];
      uint32_t a = (((px >> 24) & 0xff) * 36 + 50) / 100;
      uint32_t r = (((px >> 16) & 0xff) * 36 + 50) / 100;
      uint32_t g = (((px >> 8) & 0xff) * 36 + 50) / 100;
      uint32_t b = ((px & 0xff) * 36 + 50) / 100;
      row[x] = (a << 24) | (r << 16) | (g << 8) | b;
    }
  }
  cairo_surface_mark_dirty(smallSurf);

  if (blurDim == tileSize) {
    backdropCache_[key] = smallSurf;
    return smallSurf;
  }

  cairo_surface_t *surf =
      cairo_image_surface_create(CAIRO_FORMAT_ARGB32, tileSize, tileSize);
  cairo_t *cr = cairo_create(surf);
  cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
  double upScale = static_cast<double>(tileSize) / blurDim;
  cairo_scale(cr, upScale, upScale);
  cairo_set_source_surface(cr, smallSurf, 0, 0);
  cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
  cairo_paint(cr);
  cairo_destroy(cr);
  cairo_surface_destroy(smallSurf);

  backdropCache_[key] = surf;
  return surf;
}

cairo_surface_t *IconTheme::getImageThumbnail(const std::string &imagePath,
                                              int pixelSize, bool asyncOnly) {
  if (imagePath.empty() || pixelSize <= 0)
    return nullptr;
  std::string key = imagePath + "#" + std::to_string(pixelSize);
  if (auto it = thumbLruMap_.find(key); it != thumbLruMap_.end()) {
    thumbLruOrder_.splice(thumbLruOrder_.begin(), thumbLruOrder_,
                          it->second.lruIt);
    return it->second.surf;
  }
  if (thumbFailedKeys_.count(key))
    return nullptr;

  if (asyncOnly) {
    enqueueThumbRequest(key, imagePath, pixelSize);
    return nullptr;
  }

  cairo_surface_t *surf = loadRawSurface(imagePath, pixelSize, true);
  if (!surf) {
    thumbFailedKeys_.insert(key);
    return nullptr;
  }
  insertThumbLru(key, surf);
  return surf;
}

} // namespace ldock
