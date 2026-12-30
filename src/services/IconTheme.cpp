#include "services/IconTheme.hpp"
#include "core/ConfigManager.hpp"

#include <glib.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <malloc.h>
#include <sstream>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_set>

namespace ldock {

namespace {

constexpr size_t kMaxIconCacheEntries = 128;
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

void pruneImageMap(std::unordered_map<std::string, ltk::Image> &cache,
                   size_t maxEntries) {
  if (cache.size() >= maxEntries)
    cache.clear();
}

std::string readIniValue(const std::string &path, const std::string &section,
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
    if (trimStr(line.substr(0, eq)) == key)
      return trimStr(line.substr(eq + 1));
  }
  return "";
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
  thumbLruMap_.clear();
  thumbLruOrder_.clear();
  malloc_trim(0);
}

void IconTheme::insertThumbLru(const std::string &key, ltk::Image image) {
  if (auto it = thumbLruMap_.find(key); it != thumbLruMap_.end()) {
    it->second.image = std::move(image);
    thumbLruOrder_.splice(thumbLruOrder_.begin(), thumbLruOrder_,
                          it->second.lruIt);
    return;
  }
  while (thumbLruMap_.size() >= kMaxThumbCacheEntries &&
         !thumbLruOrder_.empty()) {
    thumbLruMap_.erase(thumbLruOrder_.back());
    thumbLruOrder_.pop_back();
  }
  thumbLruOrder_.push_front(key);
  thumbLruMap_.emplace(key,
                       ThumbCacheEntry{std::move(image), thumbLruOrder_.begin()});
}

void IconTheme::enqueueThumbRequest(const std::string &key,
                                    const std::string &imagePath,
                                    int pixelSize) {
  {
    std::lock_guard<std::mutex> lk(thumbMtx_);
    if (thumbStop_ || thumbInFlightKey_ == key)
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
    if (thumbQueue_.size() >= kMaxThumbQueueEntries)
      thumbQueue_.erase(thumbQueue_.begin());
    thumbQueue_.push_back(ThumbRequest{key, imagePath, pixelSize});
  }
  thumbCv_.notify_one();
}

bool IconTheme::decodeThumbnailPixels(const std::string &imagePath,
                                      int pixelSize, int &outW, int &outH,
                                      std::vector<uint32_t> &outPixels) const {
  outW = outH = 0;
  outPixels.clear();
  if (imagePath.empty() || pixelSize <= 0)
    return false;

  struct stat srcSt{};
  if (::stat(imagePath.c_str(), &srcSt) != 0 || !S_ISREG(srcSt.st_mode))
    return false;

  std::string decodePath = imagePath;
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

  int origW = 0, origH = 0;
  return ltk::Image::decodeToArgb32(decodePath, std::max(32, pixelSize * 2),
                                    outW, outH, origW, origH, outPixels);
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

    int w = 0, h = 0;
    std::vector<uint32_t> px;
    decodeThumbnailPixels(req.imagePath, req.pixelSize, w, h, px);

    bool notify = false;
    {
      std::lock_guard<std::mutex> lk(thumbMtx_);
      thumbInFlightKey_.clear();
      if (!thumbStop_ && gen == thumbGeneration_) {
        thumbCompleted_.push_back(
            ThumbResult{std::move(req.key), w, h, gen, std::move(px)});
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
    if (res.pixels.empty() || res.width <= 0 || res.height <= 0) {
      thumbFailedKeys_.insert(res.key);
      continue;
    }
    ltk::Image img = ltk::Image::fromArgb32Premul(
        reinterpret_cast<const uint8_t *>(res.pixels.data()), res.width,
        res.height, res.width * 4);
    if (!img) {
      thumbFailedKeys_.insert(res.key);
      continue;
    }
    insertThumbLru(res.key, std::move(img));
    addedValid = true;
  }
  return addedValid;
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

  for (const auto &t : primaryThemes)
    collectThemeChain(t, themeChain_);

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
        if (isDirectoryFast(dir) && seenDirs.insert(dir).second)
          themeSearchDirs_.push_back(std::move(dir));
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
      if (isRegularFileFast(cand))
        return cand;
    }
  }
  return "";
}

bool IconTheme::iconExists(const std::string &nameOrPath) {
  return !resolveIconPath(nameOrPath).empty();
}

std::string IconTheme::resolveIconPath(const std::string &nameOrPath) {
  if (nameOrPath.empty())
    return "";
  std::string key = nameOrPath;
  if (key.rfind("file://", 0) == 0)
    key = key.substr(7);

  if (auto it = pathCache_.find(key); it != pathCache_.end())
    return it->second;

  if (key[0] == '/') {
    if (pathCache_.size() >= 1024)
      pathCache_.clear();
    if (isRegularFileFast(key)) {
      pathCache_[key] = key;
      return key;
    }
    pathCache_[key] = "";
    return "";
  }

  std::string stem = key;
  if (stem.size() > 4) {
    std::string ext = toLowerStr(stem.substr(stem.size() - 4));
    if (ext == ".png" || ext == ".svg" || ext == ".xpm")
      stem = stem.substr(0, stem.size() - 4);
  }

  std::string found = findInSearchDirs(stem);
  if (!found.empty()) {
    if (pathCache_.size() >= 1024)
      pathCache_.clear();
    pathCache_[key] = found;
    return found;
  }

  for (const char *ext : {".svg", ".png", ""}) {
    std::string pix = std::string("/usr/share/pixmaps/") + stem + ext;
    if (isRegularFileFast(pix)) {
      if (pathCache_.size() >= 1024)
        pathCache_.clear();
      pathCache_[key] = pix;
      return pix;
    }
  }

  if (pathCache_.size() >= 1024)
    pathCache_.clear();
  pathCache_[key] = "";
  return "";
}

ltk::Image IconTheme::getIcon(const std::string &nameOrPath, int pixelSize) {
  if (pixelSize <= 0)
    return {};
  std::string key = nameOrPath + "#" + std::to_string(pixelSize);
  if (auto it = iconCache_.find(key); it != iconCache_.end())
    return it->second;

  pruneImageMap(iconCache_, kMaxIconCacheEntries);

  std::string path = resolveIconPath(nameOrPath);
  if (path.empty() && nameOrPath != "application-x-executable")
    path = resolveIconPath("application-x-executable");
  if (path.empty())
    path = resolveIconPath("folder");
  ltk::Image img = path.empty() ? ltk::Image{}
                                : ltk::Image::fromFile(path, pixelSize, pixelSize);
  iconCache_[key] = img;
  return img;
}

ltk::Image IconTheme::getMonochromeIcon(const std::string &nameOrPath,
                                        int pixelSize, const Color &primary) {
  if (pixelSize <= 0)
    return {};
  char rgbBuf[64];
  std::snprintf(rgbBuf, sizeof(rgbBuf), "#%d#%.3f_%.3f_%.3f", pixelSize,
                primary.r, primary.g, primary.b);
  std::string key = nameOrPath + rgbBuf;
  if (auto it = monoCache_.find(key); it != monoCache_.end())
    return it->second;

  ltk::Image base = getIcon(nameOrPath, pixelSize);
  if (!base)
    return {};

  pruneImageMap(monoCache_, kMaxIconCacheEntries);
  ltk::Image mono = base.monochromeTinted(primary, 0.8, 0.1);
  monoCache_[key] = mono;
  return mono;
}

ltk::Image IconTheme::getSquircleBackdrop(const std::string &nameOrPath,
                                          int tileSize) {
  if (tileSize <= 0)
    return {};
  std::string key = nameOrPath + "#" + std::to_string(tileSize);
  if (auto it = backdropCache_.find(key); it != backdropCache_.end())
    return it->second;

  ltk::Image icon;
  std::string prefix = nameOrPath + "#";
  for (const auto &kv : iconCache_) {
    if (kv.second && kv.first.rfind(prefix, 0) == 0 && kv.second.width() >= 16) {
      icon = kv.second;
      break;
    }
  }
  if (!icon) {
    int fgSize = std::max(22, static_cast<int>(std::round(tileSize * 0.62)));
    icon = getIcon(nameOrPath, fgSize);
  }
  if (!icon)
    return {};

  pruneImageMap(backdropCache_, kMaxIconCacheEntries);
  ltk::Image bd = icon.ambientBackdrop(tileSize, 1.45, 0.36);
  backdropCache_[key] = bd;
  return bd;
}

ltk::Image IconTheme::getImageThumbnail(const std::string &imagePath,
                                        int pixelSize, bool asyncOnly) {
  if (imagePath.empty() || pixelSize <= 0)
    return {};
  std::string key = imagePath + "#" + std::to_string(pixelSize);
  if (auto it = thumbLruMap_.find(key); it != thumbLruMap_.end()) {
    thumbLruOrder_.splice(thumbLruOrder_.begin(), thumbLruOrder_,
                          it->second.lruIt);
    return it->second.image;
  }
  if (thumbFailedKeys_.count(key))
    return {};

  if (asyncOnly) {
    enqueueThumbRequest(key, imagePath, pixelSize);
    return {};
  }

  ltk::Image img = ltk::Image::fromFile(imagePath, pixelSize * 2, pixelSize * 2);
  if (!img) {
    if (thumbFailedKeys_.size() >= 1024)
      thumbFailedKeys_.clear();
    thumbFailedKeys_.insert(key);
    return {};
  }
  insertThumbLru(key, img);
  return img;
}

} // namespace ldock
