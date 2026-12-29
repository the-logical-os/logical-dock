#include <logical-core/Clipboard.hpp>
#include "ui/FolderPopup.hpp"
#include "ui/CairoHelpers.hpp"
#include "wayland/WlrLayerShellProtocol.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <filesystem>
#include <linux/input-event-codes.h>
#include <malloc.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace fs = std::filesystem;

namespace ldock::ui {

namespace {

bool lessCaseInsensitive(std::string_view a, std::string_view b) {
  size_t n = std::min(a.size(), b.size());
  for (size_t i = 0; i < n; ++i) {
    unsigned char ca = static_cast<unsigned char>(
        std::tolower(static_cast<unsigned char>(a[i])));
    unsigned char cb = static_cast<unsigned char>(
        std::tolower(static_cast<unsigned char>(b[i])));
    if (ca != cb)
      return ca < cb;
  }
  if (a.size() != b.size())
    return a.size() < b.size();
  return a < b;
}

int64_t statxTsToNs(const struct statx_timestamp &ts) {
  return static_cast<int64_t>(ts.tv_sec) * 1000000000LL +
         static_cast<int64_t>(ts.tv_nsec);
}

int64_t timespecToNs(const struct timespec &ts) {
  return static_cast<int64_t>(ts.tv_sec) * 1000000000LL +
         static_cast<int64_t>(ts.tv_nsec);
}

} // namespace

FolderPopup::FolderPopup(WaylandApp &wl, ConfigManager &cfg, IconTheme &icons,
                         TaskbarApps &taskbar)
    : wl_(wl), cfg_(cfg), icons_(icons), taskbar_(taskbar), surface_(wl) {
  inotifyFd_ = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);

  surface_.onRender = [this](cairo_t *cr, int w, int h) { render(cr, w, h); };
  surface_.onPointerLeave = [this]() {
    hoveredHeaderBtn_ = -1;
    hoveredItemIdx_ = -1;
    hoveredOverlayIdx_ = -1;
    wl_.setCursor(CursorKind::Default);
    surface_.requestFrame();
  };
  surface_.onPointerMotion = [this](double x, double y, uint32_t) {
    handleMotion(x, y);
  };
  surface_.onPointerButton = [this](uint32_t btn, bool pressed, double x,
                                    double y, uint32_t) {
    handleButton(btn, pressed, x, y);
  };
  surface_.onPointerAxis = [this](double dx, double dy) { handleAxis(dx, dy); };
  surface_.onKey = [this](uint32_t sym, uint32_t mods,
                          const std::string &utf8) {
    handleKey(sym, mods, utf8);
  };
  surface_.onDndEnter = [this](double, double,
                               const std::vector<std::string> &) {
    dndHoverOverPopup_ = true;
    surface_.requestFrame();
  };
  surface_.onDndLeave = [this]() {
    dndHoverOverPopup_ = false;
    surface_.requestFrame();
  };
  surface_.onDndDrop = [this](double x, double y,
                              const std::vector<std::string> &uris) {
    dndHoverOverPopup_ = false;
    handleDndDrop(x, y, uris);
  };
}

FolderPopup::~FolderPopup() {
  closeSurface();
  if (inotifyFd_ >= 0) {
    close(inotifyFd_);
    inotifyFd_ = -1;
  }
}

void FolderPopup::openForFolder(wl_output *output, double anchorCenterX,
                                double dockActiveSurfaceHeight,
                                const std::string &folderAppId,
                                uint64_t nowMs) {
  std::string path = TaskbarApps::folderPathForId(folderAppId);
  if (path.empty())
    return;

  if (lastClearedAppId_ == folderAppId && (nowMs - lastClearedTimeMs_) < 450) {
    lastClearedAppId_.clear();
    return;
  }
  lastClearedAppId_.clear();

  if (show_ && targetAppId_ == folderAppId) {
    close(nowMs);
    return;
  }

  output_ = output;
  anchorCenterX_ = anchorCenterX;
  dockSurfaceHeight_ = dockActiveSurfaceHeight;
  targetAppId_ = folderAppId;
  rootFolderPath_ = path;
  currentPath_ = path;
  navStack_.clear();
  hasActionTarget_ = false;
  closedByDrag_ = false;
  dragHideProgress_.setImmediate(1.0);
  scrollY_ = 0.0;
  statusToast_.clear();

  loadDirectory();
  updateDirWatch();

  show_ = true;
  openProgress_.animateTo(1.0, 220.0, EasingType::OutCubic, nowMs);
  animBodyHeight_.setImmediate(targetBodyHeight());
  openSurface(nowMs);
  if (onVisibilityChanged)
    onVisibilityChanged();
}

void FolderPopup::close(uint64_t nowMs) {
  if (!show_)
    return;
  show_ = false;
  hasActionTarget_ = false;
  wl_.stopFocusGrab();
  openProgress_.animateTo(0.0, 140.0, EasingType::InQuad, nowMs);
  if (onVisibilityChanged)
    onVisibilityChanged();
}

void FolderPopup::hideImmediate() {
  show_ = false;
  hasActionTarget_ = false;
  wl_.stopFocusGrab();
  openProgress_.setImmediate(0.0);
  closeSurface();
}

bool FolderPopup::isImageFile(const std::string &fileName) {
  auto dot = fileName.rfind('.');
  if (dot == std::string::npos || dot + 1 >= fileName.size())
    return false;
  std::string ext = DesktopEntries::toLower(fileName.substr(dot + 1));
  return ext == "png" || ext == "jpg" || ext == "jpeg" || ext == "webp" ||
         ext == "bmp" || ext == "gif" || ext == "tga";
}

std::string FolderPopup::guessMimeIconByName(const std::string &fileName) {
  auto dot = fileName.rfind('.');
  if (dot == std::string::npos)
    return "";
  std::string ext = DesktopEntries::toLower(fileName.substr(dot + 1));
  if (ext == "pdf")
    return "application-pdf";
  if (ext == "zip" || ext == "tar" || ext == "gz" || ext == "xz" ||
      ext == "bz2" || ext == "zst" || ext == "7z" || ext == "rar")
    return "package-x-generic";
  if (ext == "mp4" || ext == "mkv" || ext == "webm" || ext == "avi" ||
      ext == "mov" || ext == "flv")
    return "video-x-generic";
  if (ext == "mp3" || ext == "flac" || ext == "ogg" || ext == "wav" ||
      ext == "m4a" || ext == "opus" || ext == "aac")
    return "audio-x-generic";
  if (ext == "txt" || ext == "md" || ext == "log" || ext == "ini" ||
      ext == "conf" || ext == "cfg" || ext == "toml" || ext == "yaml" ||
      ext == "yml" || ext == "csv")
    return "text-plain";
  if (ext == "py")
    return "text-x-python";
  if (ext == "js" || ext == "ts" || ext == "qml" || ext == "json" ||
      ext == "html" || ext == "css" || ext == "sh" || ext == "bash" ||
      ext == "zsh" || ext == "c" || ext == "cpp" || ext == "h" || ext == "rs" ||
      ext == "go" || ext == "java" || ext == "kt")
    return "text-x-script";
  if (ext == "rpm")
    return "application-x-rpm";
  if (ext == "deb")
    return "application-x-deb";
  if (ext == "appimage" || ext == "exe" || ext == "msi")
    return "application-x-executable";
  if (ext == "doc" || ext == "docx" || ext == "odt" || ext == "rtf")
    return "x-office-document";
  if (ext == "xls" || ext == "xlsx" || ext == "ods")
    return "x-office-spreadsheet";
  if (ext == "ppt" || ext == "pptx" || ext == "odp")
    return "x-office-presentation";
  if (ext == "iso" || ext == "img")
    return "application-x-cd-image";
  if (ext == "desktop")
    return "application-x-desktop";
  if (ext == "svg")
    return "image-x-generic";
  return "";
}

std::string FolderPopup::formatSize(uint64_t bytes) {
  char buf[64];
  if (bytes < 1024)
    std::snprintf(buf, sizeof(buf), "%llu B",
                  static_cast<unsigned long long>(bytes));
  else if (bytes < 1024ULL * 1024ULL)
    std::snprintf(buf, sizeof(buf), "%.1f KB", bytes / 1024.0);
  else if (bytes < 1024ULL * 1024ULL * 1024ULL)
    std::snprintf(buf, sizeof(buf), "%.1f MB", bytes / (1024.0 * 1024.0));
  else
    std::snprintf(buf, sizeof(buf), "%.2f GB",
                  bytes / (1024.0 * 1024.0 * 1024.0));
  return std::string(buf);
}

std::string FolderPopup::encodeFileUri(const std::string &path) {
  std::string out = "file://";
  out.reserve(path.size() + 16);
  for (unsigned char c : path) {
    if (std::isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' ||
        c == '~') {
      out.push_back(static_cast<char>(c));
    } else {
      char buf[4];
      std::snprintf(buf, sizeof(buf), "%%%02X", c);
      out += buf;
    }
  }
  return out;
}

void FolderPopup::loadDirectory() {
  items_.clear();
  if (currentPath_.empty())
    return;

  DIR *dir = opendir(currentPath_.c_str());
  if (!dir)
    return;
  int dfd = dirfd(dir);

  const bool includeHidden = showHidden();
  const bool strictDateSort = sortByDate();
  const bool rootIsSlash = (currentPath_ == "/");

  while (struct dirent *ent = readdir(dir)) {
    const char *cname = ent->d_name;
    if (!cname || cname[0] == '\0')
      continue;
    if (cname[0] == '.' &&
        (cname[1] == '\0' || (cname[1] == '.' && cname[2] == '\0'))) {
      continue;
    }
    if (!includeHidden && cname[0] == '.') {
      continue;
    }

    FileItem item;
    item.name = cname;
    item.path =
        rootIsSlash ? ("/" + item.name) : (currentPath_ + "/" + item.name);

    struct statx stx{};
    constexpr unsigned int kMask =
        STATX_TYPE | STATX_SIZE | STATX_MTIME | STATX_CTIME | STATX_BTIME;
    bool isLink = false;
    if (statx(dfd, cname, AT_SYMLINK_NOFOLLOW, kMask, &stx) == 0) {
      uint16_t ftype = stx.stx_mode & S_IFMT;
      isLink = (ftype == S_IFLNK);
      item.isDir = (ftype == S_IFDIR);
      if (!item.isDir && !isLink && (stx.stx_mask & STATX_SIZE)) {
        item.sizeBytes = static_cast<uint64_t>(stx.stx_size);
      }

      int64_t bestNs = 0;
      if (stx.stx_mask & STATX_MTIME)
        bestNs = std::max(bestNs, statxTsToNs(stx.stx_mtime));
      if (stx.stx_mask & STATX_CTIME)
        bestNs = std::max(bestNs, statxTsToNs(stx.stx_ctime));
      if (stx.stx_mask & STATX_BTIME)
        bestNs = std::max(bestNs, statxTsToNs(stx.stx_btime));
      item.sortTimeNs = bestNs;
    } else {
      struct stat lst{};
      if (fstatat(dfd, cname, &lst, AT_SYMLINK_NOFOLLOW) == 0) {
        isLink = S_ISLNK(lst.st_mode);
        item.isDir = S_ISDIR(lst.st_mode);
        if (!item.isDir && !isLink) {
          item.sizeBytes = static_cast<uint64_t>(lst.st_size);
        }
        item.sortTimeNs =
            std::max(timespecToNs(lst.st_mtim), timespecToNs(lst.st_ctim));
      }
    }

    if (isLink) {
      struct stat tst{};
      if (fstatat(dfd, cname, &tst, 0) == 0) {
        item.isDir = S_ISDIR(tst.st_mode);
        item.sizeBytes = item.isDir ? 0 : static_cast<uint64_t>(tst.st_size);
        item.sortTimeNs = std::max(item.sortTimeNs, timespecToNs(tst.st_mtim));
      }
    }

    item.isImage = !item.isDir && isImageFile(item.name);
    if (item.isDir) {
      item.sizeBytes = 0;
      item.iconName = taskbar_.folderIconName(item.path);
    } else {
      item.sizeText = formatSize(item.sizeBytes);
      std::string guessed = guessMimeIconByName(item.name);
      item.iconName = guessed.empty() ? "text-x-generic" : guessed;
    }
    items_.push_back(std::move(item));
  }
  closedir(dir);

  std::sort(items_.begin(), items_.end(),
            [strictDateSort](const FileItem &a, const FileItem &b) {
              if (strictDateSort) {
                // Strictly chronological newest-first across ALL items (files &
                // folders alike, like Downloads)
                if (a.sortTimeNs != b.sortTimeNs)
                  return a.sortTimeNs > b.sortTimeNs;
                return lessCaseInsensitive(a.name, b.name);
              }
              if (a.isDir != b.isDir)
                return a.isDir > b.isDir;
              return lessCaseInsensitive(a.name, b.name);
            });

  scrollY_ = std::clamp(scrollY_, 0.0, maxScroll());
}

void FolderPopup::updateDirWatch() {
  if (inotifyFd_ < 0)
    return;
  if (inotifyWd_ >= 0) {
    inotify_rm_watch(inotifyFd_, inotifyWd_);
    inotifyWd_ = -1;
  }
  if (!currentPath_.empty()) {
    inotifyWd_ =
        inotify_add_watch(inotifyFd_, currentPath_.c_str(),
                          IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO |
                              IN_CLOSE_WRITE | IN_ATTRIB);
  }
}

void FolderPopup::processInotify() {
  if (inotifyFd_ < 0)
    return;
  char buf[2048] __attribute__((aligned(__alignof__(struct inotify_event))));
  bool changed = false;
  while (true) {
    ssize_t n = read(inotifyFd_, buf, sizeof(buf));
    if (n <= 0)
      break;
    changed = true;
  }
  if (changed && show_) {
    dirReloadAtMs_ = WaylandApp::nowMs() + 60;
  }
}

void FolderPopup::navigateInto(const std::string &path) {
  if (path.empty() || path == currentPath_)
    return;
  hasActionTarget_ = false;
  navStack_.push_back(currentPath_);
  currentPath_ = path;
  scrollY_ = 0.0;
  loadDirectory();
  updateDirWatch();
  animBodyHeight_.animateTo(targetBodyHeight(), 180.0, EasingType::OutCubic,
                            WaylandApp::nowMs());
  surface_.requestFrame();
}

void FolderPopup::navigateBack() {
  hasActionTarget_ = false;
  if (navStack_.empty())
    return;
  currentPath_ = navStack_.back();
  navStack_.pop_back();
  scrollY_ = 0.0;
  loadDirectory();
  updateDirWatch();
  animBodyHeight_.animateTo(targetBodyHeight(), 180.0, EasingType::OutCubic,
                            WaylandApp::nowMs());
  surface_.requestFrame();
}

void FolderPopup::showToast(const std::string &msg, uint64_t nowMs) {
  statusToast_ = msg;
  toastExpireMs_ = nowMs + 1600;
  surface_.requestFrame();
}

double FolderPopup::targetBodyHeight() const {
  if (items_.empty())
    return 140.0;
  if (gridMode()) {
    int rows = static_cast<int>((items_.size() + 2) / 3);
    double h = rows * 96.0 + 8.0;
    return std::clamp(h, kMinBodyHeight, kMaxBodyHeight);
  } else {
    double h = items_.size() * 44.0 + 8.0;
    return std::clamp(h, kMinBodyHeight, kMaxBodyHeight);
  }
}

double FolderPopup::targetTotalHeight() const {
  return kHeaderHeight + animBodyHeight_.value() + kPopupPadding * 2.0;
}

double FolderPopup::maxScroll() const {
  double contentH = 0.0;
  if (gridMode()) {
    int rows = static_cast<int>((items_.size() + 2) / 3);
    contentH = rows * 96.0 + 8.0;
  } else {
    contentH = items_.size() * 44.0 + 8.0;
  }
  return std::max(0.0, contentH - targetBodyHeight());
}

void FolderPopup::openSurface(uint64_t /*nowMs*/) {
  const auto &theme = cfg_.theme();
  double maxSurfH = kHeaderHeight + kMaxBodyHeight + kPopupPadding * 2.0 +
                    theme.elevationMargin * 2.0 + 12.0;
  int surfW =
      static_cast<int>(std::ceil(kPopupWidth + theme.elevationMargin * 2.0));
  int surfH = static_cast<int>(std::ceil(maxSurfH));

  OutputInfo *outInfo = wl_.findOutputByWl(output_);
  int scrW = outInfo ? outInfo->width : 1920;
  int leftMargin = static_cast<int>(std::round(anchorCenterX_ - surfW * 0.5));
  leftMargin = std::clamp(leftMargin, 4, std::max(4, scrW - surfW - 4));
  // dockSurfaceHeight_ carries panelTopFromBottom; place visible bottom edge
  // 8px above dock panel top
  int bottomMargin = static_cast<int>(
      std::round(dockSurfaceHeight_ + 8.0 - theme.elevationMargin));

  if (!surface_.isCreated()) {
    uint32_t anchor =
        ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
    surface_.create(output_, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, anchor, surfW,
                    surfH, "logical-dock:folder",
                    ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND);
    surface_.setExclusiveZone(-1);
  }
  surface_.setMargins(0, 0, bottomMargin, leftMargin);

  double curH = targetTotalHeight();
  int boxY = static_cast<int>(std::floor(surfH - theme.elevationMargin - curH));
  surface_.setInputRect(static_cast<int>(theme.elevationMargin), boxY,
                        static_cast<int>(std::ceil(kPopupWidth)),
                        static_cast<int>(std::ceil(curH)));
  surface_.commitState();

  wl_.startFocusGrab({surface_.surface()}, [this]() {
    lastClearedAppId_ = targetAppId_;
    lastClearedTimeMs_ = WaylandApp::nowMs();
    close(lastClearedTimeMs_);
  });

  visible_ = true;
  surface_.requestFrame();
}

void FolderPopup::invalidateChromeCache() {
  if (chromeCache_) {
    cairo_surface_destroy(chromeCache_);
    chromeCache_ = nullptr;
  }
  chromeW_ = 0;
  chromeH_ = 0;
  chromeBoxH_ = 0.0;
}

void FolderPopup::closeSurface() {
  invalidateChromeCache();
  wl_.stopFocusGrab();
  if (inotifyFd_ >= 0 && inotifyWd_ >= 0) {
    inotify_rm_watch(inotifyFd_, inotifyWd_);
    inotifyWd_ = -1;
  }
  bool wasCreated = surface_.isCreated();
  if (wasCreated) {
    surface_.destroy();
  }
  items_.clear();
  items_.shrink_to_fit();
  icons_.clearThumbnailCache();
  if (wasCreated)
    malloc_trim(0);
  visible_ = false;
  if (onVisibilityChanged)
    onVisibilityChanged();
}

void FolderPopup::tick(uint64_t nowMs) {
  if (dirReloadAtMs_ > 0 && nowMs >= dirReloadAtMs_) {
    dirReloadAtMs_ = 0;
    loadDirectory();
    animBodyHeight_.animateTo(targetBodyHeight(), 180.0, EasingType::OutCubic,
                              nowMs);
    surface_.requestFrame();
  }

  if (!statusToast_.empty() && nowMs >= toastExpireMs_) {
    statusToast_.clear();
    surface_.requestFrame();
  }

  if (!visible_ && !show_)
    return;

  bool anim = openProgress_.update(nowMs);
  anim |= dragHideProgress_.update(nowMs);
  bool hAnim = animBodyHeight_.update(nowMs);
  anim |= hAnim;

  if (!show_ && openProgress_.value() <= 0.002) {
    closeSurface();
    return;
  }

  if (hAnim && surface_.isCreated() && !closedByDrag_) {
    const auto &theme = cfg_.theme();
    double curH = targetTotalHeight();
    int boxY = static_cast<int>(
        std::floor(surface_.height() - theme.elevationMargin - curH));
    if (surface_.setInputRect(static_cast<int>(theme.elevationMargin), boxY,
                              static_cast<int>(std::ceil(kPopupWidth)),
                              static_cast<int>(std::ceil(curH)))) {
      surface_.commitState();
    }
  }

  if (anim && surface_.isCreated()) {
    surface_.requestFrame();
  }
}

uint64_t FolderPopup::nextWakeupMs(uint64_t nowMs) const {
  uint64_t waitMs = UINT64_MAX;
  if ((visible_ || show_) &&
      (openProgress_.running() || dragHideProgress_.running() ||
       animBodyHeight_.running())) {
    return 16;
  }
  if (dirReloadAtMs_ > 0) {
    waitMs = std::min(waitMs,
                      dirReloadAtMs_ <= nowMs ? 0 : (dirReloadAtMs_ - nowMs));
  }
  if (!statusToast_.empty()) {
    waitMs = std::min(waitMs,
                      toastExpireMs_ <= nowMs ? 0 : (toastExpireMs_ - nowMs));
  }
  return waitMs;
}

std::vector<FolderPopup::HeaderBtn> FolderPopup::buildHeaderButtons() const {
  const auto &theme = cfg_.theme();
  double boxH = targetTotalHeight();
  double boxX = theme.elevationMargin;
  double boxY = (surface_.isCreated() ? surface_.height() : 460) -
                theme.elevationMargin - boxH;
  double innerX = boxX + kPopupPadding;
  double innerY = boxY + kPopupPadding;
  double innerW = kPopupWidth - kPopupPadding * 2.0;

  std::vector<HeaderBtn> btns;
  double btnY = innerY + (kHeaderHeight - 28.0) * 0.5;

  // Back button
  if (!navStack_.empty()) {
    HeaderBtn back;
    back.rect = {innerX, btnY, 28.0, 28.0};
    back.icon = "arrow_back";
    back.onClick = [this]() {
      const_cast<FolderPopup *>(this)->navigateBack();
    };
    btns.push_back(back);
  }

  double rightX = innerX + innerW;
  auto pushRight = [&](const std::string &icon, bool active,
                       std::function<void()> cb) {
    rightX -= 28.0;
    HeaderBtn b;
    b.rect = {rightX, btnY, 28.0, 28.0};
    b.icon = icon;
    b.active = active;
    b.onClick = std::move(cb);
    btns.push_back(std::move(b));
    rightX -= 2.0;
  };

  const bool curShowHidden = showHidden();
  const bool curSortByDate = sortByDate();
  const bool curGridMode = gridMode();

  pushRight("open_in_new", false, [this]() {
    auto *self = const_cast<FolderPopup *>(this);
    if (!self->currentPath_.empty())
      DesktopEntries::execDetached({"xdg-open", self->currentPath_});
    self->close(WaylandApp::nowMs());
  });
  pushRight(curShowHidden ? "visibility" : "visibility_off", curShowHidden,
            [this]() {
              auto *self = const_cast<FolderPopup *>(this);
              uint64_t now = WaylandApp::nowMs();
              self->cfg_.mutableConfig().folderShowHidden =
                  !self->cfg_.config().folderShowHidden;
              self->cfg_.scheduleSave(now);
              self->loadDirectory();
              self->animBodyHeight_.animateTo(self->targetBodyHeight(), 180.0,
                                              EasingType::OutCubic, now);
              self->surface_.requestFrame();
            });
  pushRight(curSortByDate ? "schedule" : "sort_by_alpha", curSortByDate,
            [this]() {
              auto *self = const_cast<FolderPopup *>(this);
              uint64_t now = WaylandApp::nowMs();
              self->cfg_.mutableConfig().folderSortByDate =
                  !self->cfg_.config().folderSortByDate;
              self->cfg_.scheduleSave(now);
              self->scrollY_ = 0.0;
              self->loadDirectory();
              self->surface_.requestFrame();
            });
  pushRight(curGridMode ? "view_list" : "grid_view", false, [this]() {
    auto *self = const_cast<FolderPopup *>(this);
    uint64_t now = WaylandApp::nowMs();
    self->cfg_.mutableConfig().folderGridMode =
        !self->cfg_.config().folderGridMode;
    self->cfg_.scheduleSave(now);
    self->scrollY_ = 0.0;
    self->animBodyHeight_.animateTo(self->targetBodyHeight(), 180.0,
                                    EasingType::OutCubic, now);
    self->surface_.requestFrame();
  });

  return btns;
}

std::vector<FolderPopup::OverlayActionRow>
FolderPopup::buildOverlayActions() const {
  const auto &theme = cfg_.theme();
  double boxH = targetTotalHeight();
  double boxX = theme.elevationMargin;
  double boxY = (surface_.isCreated() ? surface_.height() : 460) -
                theme.elevationMargin - boxH;
  double bodyX = boxX + kPopupPadding;
  double bodyY = boxY + kPopupPadding + kHeaderHeight + 1.0;
  double bodyW = kPopupWidth - kPopupPadding * 2.0;
  double bodyH = animBodyHeight_.value();

  double cardW = std::min(bodyW - 24.0, 240.0);
  double cardH = 32.0 + 5 * 32.0 + 7.0 + 14.0;
  double cardX = bodyX + (bodyW - cardW) * 0.5;
  double cardY = bodyY + (bodyH - cardH) * 0.5;

  std::vector<OverlayActionRow> rows;
  double y = cardY + 7.0 + 28.0; // after title header
  double rowX = cardX + 7.0;
  double rowW = cardW - 14.0;

  auto add = [&](const std::string &icon, const std::string &label, bool dest,
                 std::function<void()> cb) {
    OverlayActionRow r;
    r.rect = {rowX, y, rowW, 32.0};
    r.icon = icon;
    r.label = label;
    r.destructive = dest;
    r.onClick = std::move(cb);
    rows.push_back(std::move(r));
    y += 34.0;
  };

  std::string p = actionTarget_.path;
  add(actionTarget_.isDir ? "folder_open" : "open_in_new",
      actionTarget_.isDir ? "Open folder" : "Open", false, [this, p]() {
        auto *self = const_cast<FolderPopup *>(this);
        DesktopEntries::execDetached({"xdg-open", p});
        self->close(WaylandApp::nowMs());
      });
  add("folder_open", "Show in folder", false, [this, p]() {
    auto *self = const_cast<FolderPopup *>(this);
    std::string uri = encodeFileUri(p);
    std::string parent = fs::path(p).parent_path().string();
    if (parent.empty())
      parent = "/";
    DesktopEntries::execDetached(
        {"sh", "-c",
         "dbus-send --session --dest=org.freedesktop.FileManager1 "
         "--type=method_call "
         "/org/freedesktop/FileManager1 org.freedesktop.FileManager1.ShowItems "
         "array:string:\"$1\" string:\"\" "
         ">/dev/null 2>&1 || xdg-open \"$2\"",
         "sh", uri, parent});
    self->close(WaylandApp::nowMs());
  });
  add("file_copy", "Copy file", false, [this, p]() {
    auto *self = const_cast<FolderPopup *>(this);
    std::string uri = encodeFileUri(p);
    lcore::setClipboardMime("text/uri-list", uri + "\n");
    self->hasActionTarget_ = false;
    self->showToast("File copied", WaylandApp::nowMs());
  });
  add("content_copy", "Copy path", false, [this, p]() {
    auto *self = const_cast<FolderPopup *>(this);
    lcore::setClipboardText(p);
    self->hasActionTarget_ = false;
    self->showToast("Path copied", WaylandApp::nowMs());
  });
  y += 5.0; // divider
  add("delete", "Move to trash", true, [this, p]() {
    auto *self = const_cast<FolderPopup *>(this);
    DesktopEntries::execDetached({"gio", "trash", p});
    self->hasActionTarget_ = false;
    self->showToast("Moved to trash", WaylandApp::nowMs());
  });

  return rows;
}

void FolderPopup::render(cairo_t *cr, int w, int h) {
  double eff = openProgress_.value() * dragHideProgress_.value();
  if (eff <= 0.002)
    return;

  const auto &theme = cfg_.theme();
  double boxW = kPopupWidth;
  double boxH = targetTotalHeight();
  double boxX = theme.elevationMargin;
  double boxY = h - theme.elevationMargin - boxH;

  double scaleX = 0.90 + 0.10 * eff;
  double scaleY = 0.88 + 0.12 * eff;
  double slideY = (1.0 - eff) * 18.0;

  double paintAlpha = std::min(1.0, eff * 2.2);
  bool useGroup = (paintAlpha < 0.999);
  if (useGroup)
    cairo_push_group(cr);
  cairo_save(cr);

  double origX = boxX + boxW * 0.5;
  double origY = boxY + boxH;
  cairo_translate(cr, origX, origY + slideY);
  cairo_scale(cr, scaleX, scaleY);
  cairo_translate(cr, -origX, -origY);

  if (eff > 0.05 && !animBodyHeight_.running() && w > 0 && h > 0) {
    if (!chromeCache_ || chromeW_ != w || chromeH_ != h ||
        std::abs(chromeBoxH_ - boxH) > 0.25) {
      invalidateChromeCache();
      chromeCache_ = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
      cairo_t *ccr = cairo_create(chromeCache_);
      cairo_set_operator(ccr, CAIRO_OPERATOR_CLEAR);
      cairo_paint(ccr);
      cairo_set_operator(ccr, CAIRO_OPERATOR_OVER);
      ldock::ui::drawSoftShadow(ccr, boxX, boxY, boxW, boxH, theme.windowRounding,
                     theme.colors.colShadow, 8.0, 2.0);
      ldock::ui::drawRoundedRect(ccr, boxX, boxY, boxW, boxH, theme.windowRounding,
                      theme.colors.colLayer0, theme.colors.colLayer0Border,
                      1.0);
      cairo_destroy(ccr);
      chromeW_ = w;
      chromeH_ = h;
      chromeBoxH_ = boxH;
    }
    cairo_set_source_surface(cr, chromeCache_, 0.0, 0.0);
    cairo_paint(cr);
  } else {
    if (eff > 0.05) {
      ldock::ui::drawSoftShadow(cr, boxX, boxY, boxW, boxH, theme.windowRounding,
                     theme.colors.colShadow, 8.0, 2.0);
    }
    ldock::ui::drawRoundedRect(cr, boxX, boxY, boxW, boxH, theme.windowRounding,
                    theme.colors.colLayer0, theme.colors.colLayer0Border, 1.0);
  }

  if (dndHoverOverPopup_) {
    ldock::ui::drawRoundedRect(cr, boxX, boxY, boxW, boxH, theme.windowRounding,
                    Color::transparentize(theme.colors.colPrimary, 0.92),
                    theme.colors.colPrimary, 2.0);
  }

  cairo_save(cr);
  roundedRectPath(cr, boxX + 1, boxY + 1, boxW - 2, boxH - 2,
                  theme.windowRounding - 1);
  cairo_clip(cr);

  // Header
  double innerX = boxX + kPopupPadding;
  double innerY = boxY + kPopupPadding;
  double innerW = boxW - kPopupPadding * 2.0;

  double titleStartX = innerX + (!navStack_.empty() ? 32.0 : 4.0);
  std::string hdrIcon = taskbar_.folderIconName(currentPath_);
  if (auto *surf = icons_.getIconSurface(hdrIcon, 20)) {
    drawSurfaceScaled(cr, surf, titleStartX,
                      innerY + (kHeaderHeight - 20.0) * 0.5, 20.0, 20.0);
  } else {
    ldock::ui::drawMaterialSymbol(cr, "folder", 20.0, theme.colors.colPrimary,
                       titleStartX + 10.0, innerY + kHeaderHeight * 0.5, true);
  }

  auto hdrBtns = buildHeaderButtons();
  double rightBtnsMinX = innerX + innerW - 4 * 30.0;
  double titleX = titleStartX + 26.0;
  double titleW = std::max(20.0, rightBtnsMinX - titleX - 4.0);
  drawText(cr, TaskbarApps::folderNameForPath(currentPath_), theme.fontMain,
           theme.fontSmall, theme.colors.colOnLayer0, titleX, innerY, titleW,
           kHeaderHeight, TextAlign::Left, true, 600);

  for (size_t i = 0; i < hdrBtns.size(); ++i) {
    const auto &b = hdrBtns[i];
    bool hov = (static_cast<int>(i) == hoveredHeaderBtn_);
    if (b.active) {
      ldock::ui::drawRoundedRect(cr, b.rect.x, b.rect.y, b.rect.w, b.rect.h, 14.0,
                      Color::transparentize(theme.colors.colPrimary, 0.85));
    } else if (hov) {
      ldock::ui::drawRoundedRect(cr, b.rect.x, b.rect.y, b.rect.w, b.rect.h, 14.0,
                      Color::transparentize(theme.colors.colOnLayer0, 0.90));
    }
    ldock::ui::drawMaterialSymbol(cr, b.icon, 17.0,
                       b.active ? theme.colors.colPrimary
                                : theme.colors.colOnLayer0,
                       b.rect.x + b.rect.w * 0.5, b.rect.y + b.rect.h * 0.5);
  }

  // Header divider
  double divY = innerY + kHeaderHeight;
  ldock::ui::setColor(cr, Color::transparentize(theme.colors.colSubtext, 0.82));
  cairo_set_line_width(cr, 1.0);
  cairo_move_to(cr, innerX, divY);
  cairo_line_to(cr, innerX + innerW, divY);
  cairo_stroke(cr);

  // Body clip
  double bodyX = innerX;
  double bodyY = divY + 1.0;
  double bodyW = innerW;
  double bodyH = animBodyHeight_.value();

  cairo_save(cr);
  cairo_rectangle(cr, bodyX, bodyY, bodyW, bodyH);
  cairo_clip(cr);

  if (items_.empty()) {
    ldock::ui::drawMaterialSymbol(cr, "folder_open", 34.0,
                       Color::transparentize(theme.colors.colSubtext, 0.35),
                       bodyX + bodyW * 0.5, bodyY + bodyH * 0.5 - 12.0);
    drawText(cr, "Folder is empty", theme.fontMain, theme.fontSmall,
             theme.colors.colSubtext, bodyX, bodyY + bodyH * 0.5 + 10.0, bodyW,
             20.0, TextAlign::Center);
  } else if (gridMode()) {
    double cellW = std::floor((bodyW - 12.0) / 3.0);
    double cellH = 96.0;
    int firstRow =
        std::max(0, static_cast<int>(std::floor((scrollY_ - 4.0) / cellH)));
    size_t startIdx = static_cast<size_t>(firstRow) * 3;
    for (size_t i = startIdx; i < items_.size(); ++i) {
      int col = static_cast<int>(i % 3);
      int row = static_cast<int>(i / 3);
      double cx = bodyX + 4.0 + col * cellW;
      double cy = bodyY + 4.0 + row * cellH - scrollY_;
      if (cy > bodyY + bodyH)
        break;
      if (cy + cellH < bodyY)
        continue;

      const auto &it = items_[i];
      bool hov = (!hasActionTarget_ && static_cast<int>(i) == hoveredItemIdx_);
      if (hov) {
        ldock::ui::drawRoundedRect(cr, cx + 3.0, cy + 3.0, cellW - 6.0, cellH - 6.0,
                        theme.roundingSmall,
                        Color::transparentize(theme.colors.colOnLayer0, 0.90));
      }

      double iconX = cx + (cellW - 46.0) * 0.5;
      double iconY = cy + 8.0;
      if (it.isImage) {
        if (auto *thumb = icons_.getImageThumbnail(it.path, 56, true)) {
          drawSurfaceScaled(cr, thumb, iconX, iconY, 46.0, 46.0, 8.0);
        } else if (auto *ic = icons_.getIconSurface("image-x-generic", 44)) {
          drawSurfaceScaled(cr, ic, iconX + 1.0, iconY + 1.0, 44.0, 44.0);
        } else {
          ldock::ui::drawRoundedRect(
              cr, iconX, iconY, 46.0, 46.0, 8.0,
              Color::transparentize(theme.colors.colOnLayer0, 0.94));
          ldock::ui::drawMaterialSymbol(cr, "image", 24.0, theme.colors.colSubtext,
                             iconX + 23.0, iconY + 23.0);
        }
      } else {
        if (auto *ic = icons_.getIconSurface(it.iconName, 44)) {
          drawSurfaceScaled(cr, ic, iconX + 1.0, iconY + 1.0, 44.0, 44.0);
        } else {
          ldock::ui::drawMaterialSymbol(cr, it.isDir ? "folder" : "draft", 38.0,
                             it.isDir ? theme.colors.colPrimary
                                      : theme.colors.colSubtext,
                             iconX + 23.0, iconY + 23.0, it.isDir);
        }
      }

      if (it.isDir && hov) {
        ldock::ui::drawRoundedRect(cr, iconX + 30.0, iconY + 30.0, 16.0, 16.0, 8.0,
                        theme.colors.colLayer2, theme.colors.colLayer0Border,
                        1.0);
        ldock::ui::drawMaterialSymbol(cr, "chevron_right", 12.0, theme.colors.colOnLayer0,
                           iconX + 38.0, iconY + 38.0);
      }

      drawText(cr, it.name, theme.fontMain, theme.fontSmaller,
               theme.colors.colOnLayer0, cx + 6.0, iconY + 50.0, cellW - 12.0,
               32.0, TextAlign::Center, false, 450, 2, true);
    }
  } else {
    double rowW = bodyW - 12.0;
    double rowH = 42.0;
    size_t startIdx = static_cast<size_t>(
        std::max(0, static_cast<int>(std::floor((scrollY_ - 4.0) / 44.0))));
    for (size_t i = startIdx; i < items_.size(); ++i) {
      double rx = bodyX + 4.0;
      double ry = bodyY + 4.0 + i * 44.0 - scrollY_;
      if (ry > bodyY + bodyH)
        break;
      if (ry + rowH < bodyY)
        continue;

      const auto &it = items_[i];
      bool hov = (!hasActionTarget_ && static_cast<int>(i) == hoveredItemIdx_);
      if (hov) {
        ldock::ui::drawRoundedRect(cr, rx, ry, rowW, rowH, theme.roundingSmall,
                        Color::transparentize(theme.colors.colOnLayer0, 0.90));
      }

      double ix = rx + 8.0;
      double iy = ry + (rowH - 28.0) * 0.5;
      if (it.isImage) {
        if (auto *thumb = icons_.getImageThumbnail(it.path, 32, true)) {
          drawSurfaceScaled(cr, thumb, ix, iy, 28.0, 28.0, 5.0);
        } else if (auto *ic = icons_.getIconSurface("image-x-generic", 26)) {
          drawSurfaceScaled(cr, ic, ix + 1.0, iy + 1.0, 26.0, 26.0);
        } else {
          ldock::ui::drawMaterialSymbol(cr, "image", 20.0, theme.colors.colSubtext,
                             ix + 14.0, iy + 14.0);
        }
      } else if (auto *ic = icons_.getIconSurface(it.iconName, 26)) {
        drawSurfaceScaled(cr, ic, ix + 1.0, iy + 1.0, 26.0, 26.0);
      } else {
        ldock::ui::drawMaterialSymbol(cr, it.isDir ? "folder" : "draft", 22.0,
                           it.isDir ? theme.colors.colPrimary
                                    : theme.colors.colSubtext,
                           ix + 14.0, iy + 14.0, it.isDir);
      }

      double rightPad = it.isDir ? 26.0 : 62.0;
      drawText(cr, it.name, theme.fontMain, theme.fontSmall,
               theme.colors.colOnLayer0, ix + 38.0, ry,
               std::max(20.0, rowW - 46.0 - rightPad), rowH, TextAlign::Left,
               true);

      if (it.isDir) {
        ldock::ui::drawMaterialSymbol(cr, "chevron_right", 18.0, theme.colors.colSubtext,
                           rx + rowW - 14.0, ry + rowH * 0.5);
      } else {
        drawText(cr, it.sizeText, theme.fontMain, theme.fontSmallest,
                 theme.colors.colSubtext, rx + rowW - 64.0, ry, 56.0, rowH,
                 TextAlign::Right);
      }
    }
  }

  // Scrollbar
  double mScroll = maxScroll();
  if (mScroll > 1.0) {
    double contentH = bodyH + mScroll;
    double barH = std::max(24.0, (bodyH / contentH) * (bodyH - 8.0));
    double barY = bodyY + 4.0 + (scrollY_ / mScroll) * (bodyH - 8.0 - barH);
    ldock::ui::drawRoundedRect(cr, bodyX + bodyW - 5.0, barY, 3.0, barH, 1.5,
                    Color::transparentize(theme.colors.colOnLayer0, 0.72));
  }

  // Inline right-click file action overlay
  if (hasActionTarget_) {
    ldock::ui::drawRoundedRect(cr, bodyX, bodyY, bodyW, bodyH, 0.0,
                    Color::transparentize(theme.colors.colLayer0, 0.15));
    auto rows = buildOverlayActions();
    double cardW = std::min(bodyW - 24.0, 240.0);
    double cardH = 32.0 + 5 * 32.0 + 7.0 + 14.0;
    double cardX = bodyX + (bodyW - cardW) * 0.5;
    double cardY = bodyY + (bodyH - cardH) * 0.5;
    ldock::ui::drawRoundedRect(cr, cardX, cardY, cardW, cardH, theme.roundingNormal,
                    theme.colors.colLayer1, theme.colors.colLayer0Border, 1.0);

    drawText(cr, actionTarget_.name, theme.fontMain, theme.fontSmall,
             theme.colors.colOnLayer0, cardX + 15.0, cardY + 7.0, cardW - 80.0,
             24.0, TextAlign::Left, true, 600);
    if (!actionTarget_.isDir) {
      drawText(cr, actionTarget_.sizeText, theme.fontMain, theme.fontSmallest,
               theme.colors.colSubtext, cardX + cardW - 65.0, cardY + 7.0, 50.0,
               24.0, TextAlign::Right);
    }

    for (size_t i = 0; i < rows.size(); ++i) {
      const auto &r = rows[i];
      if (static_cast<int>(i) == hoveredOverlayIdx_) {
        Color hc = r.destructive
                       ? Color::transparentize(theme.m3.m3error, 0.85)
                       : Color::transparentize(theme.colors.colOnLayer0, 0.90);
        ldock::ui::drawRoundedRect(cr, r.rect.x, r.rect.y, r.rect.w, r.rect.h,
                        theme.roundingVerySmall, hc);
      }
      Color fg = r.destructive ? theme.m3.m3error : theme.colors.colOnLayer0;
      ldock::ui::drawMaterialSymbol(cr, r.icon, 17.0, fg, r.rect.x + 16.5,
                         r.rect.y + r.rect.h * 0.5);
      drawText(cr, r.label, theme.fontMain, theme.fontSmall, fg,
               r.rect.x + 33.0, r.rect.y, r.rect.w - 41.0, r.rect.h,
               TextAlign::Left);
    }
  }

  // Toast feedback
  if (!statusToast_.empty()) {
    Vec2 tw = measureText(cr, statusToast_, theme.fontMain, theme.fontSmaller);
    double pillW = tw.x + 20.0;
    double pillH = 28.0;
    double pillX = bodyX + (bodyW - pillW) * 0.5;
    double pillY = bodyY + bodyH - pillH - 8.0;
    ldock::ui::drawRoundedRect(cr, pillX, pillY, pillW, pillH, 14.0,
                    theme.colors.colLayer2, theme.colors.colLayer0Border, 1.0);
    drawText(cr, statusToast_, theme.fontMain, theme.fontSmaller,
             theme.colors.colOnLayer0, pillX, pillY, pillW, pillH,
             TextAlign::Center);
  }

  cairo_restore(cr); // body clip
  cairo_restore(cr); // box clip
  cairo_restore(cr); // transform

  if (useGroup) {
    cairo_pop_group_to_source(cr);
    cairo_paint_with_alpha(cr, paintAlpha);
  }
}

void FolderPopup::handleMotion(double x, double y) {
  const auto &theme = cfg_.theme();
  double boxH = targetTotalHeight();
  double boxX = theme.elevationMargin;
  double boxY = (surface_.isCreated() ? surface_.height() : 460) -
                theme.elevationMargin - boxH;
  double bodyX = boxX + kPopupPadding;
  double bodyY = boxY + kPopupPadding + kHeaderHeight + 1.0;
  double bodyW = kPopupWidth - kPopupPadding * 2.0;
  double bodyH = animBodyHeight_.value();

  // Check outgoing drag start
  if (pointerPressed_ && pressedItemIdx_ >= 0 && !dragStarted_ &&
      !hasActionTarget_) {
    if (std::hypot(x - pressX_, y - pressY_) > 7.0 &&
        pressedItemIdx_ < static_cast<int>(items_.size())) {
      dragStarted_ = true;
      pointerPressed_ = false;
      const auto &it = items_[pressedItemIdx_];
      std::string uri = encodeFileUri(it.path);
      std::string uriList = uri + "\r\n";
      std::string gnomeFiles = "copy\n" + uri;
      cairo_surface_t *iconSurf = it.isImage
                                      ? icons_.getImageThumbnail(it.path, 48)
                                      : icons_.getIconSurface(it.iconName, 48);

      closedByDrag_ = true;
      dragHideProgress_.animateTo(0.0, 150.0, EasingType::InQuad,
                                  WaylandApp::nowMs());
      if (surface_.setEmptyInputRegion()) {
        surface_.commitState();
      }
      wl_.startOutgoingDrag(surface_.surface(), uriList, gnomeFiles, iconSurf);
      close(WaylandApp::nowMs());
      return;
    }
  }

  if (hasActionTarget_) {
    auto rows = buildOverlayActions();
    int nextOv = -1;
    for (size_t i = 0; i < rows.size(); ++i) {
      if (rows[i].rect.contains(x, y)) {
        nextOv = static_cast<int>(i);
        break;
      }
    }
    if (nextOv != hoveredOverlayIdx_) {
      hoveredOverlayIdx_ = nextOv;
      wl_.setCursor(nextOv >= 0 ? CursorKind::Pointer : CursorKind::Default);
      surface_.requestFrame();
    }
    return;
  }

  auto hdrBtns = buildHeaderButtons();
  int nextHdr = -1;
  for (size_t i = 0; i < hdrBtns.size(); ++i) {
    if (hdrBtns[i].rect.contains(x, y)) {
      nextHdr = static_cast<int>(i);
      break;
    }
  }

  int nextItem = -1;
  if (x >= bodyX && x <= bodyX + bodyW && y >= bodyY && y <= bodyY + bodyH) {
    if (gridMode()) {
      double cellW = std::floor((bodyW - 12.0) / 3.0);
      double cellH = 96.0;
      int col = static_cast<int>((x - (bodyX + 4.0)) / cellW);
      int row = static_cast<int>((y - (bodyY + 4.0) + scrollY_) / cellH);
      if (col >= 0 && col < 3 && row >= 0) {
        int idx = row * 3 + col;
        if (idx >= 0 && idx < static_cast<int>(items_.size()))
          nextItem = idx;
      }
    } else {
      double relY = y - (bodyY + 4.0) + scrollY_;
      int idx = static_cast<int>(relY / 44.0);
      if (relY >= 0 && (relY - idx * 44.0) <= 42.0 && idx >= 0 &&
          idx < static_cast<int>(items_.size())) {
        nextItem = idx;
      }
    }
  }

  if (nextHdr != hoveredHeaderBtn_ || nextItem != hoveredItemIdx_) {
    hoveredHeaderBtn_ = nextHdr;
    hoveredItemIdx_ = nextItem;
    wl_.setCursor((nextHdr >= 0 || nextItem >= 0) ? CursorKind::Pointer
                                                  : CursorKind::Default);
    surface_.requestFrame();
  }
}

void FolderPopup::handleButton(uint32_t button, bool pressed, double x,
                               double y) {
  handleMotion(x, y);
  if (pressed) {
    pointerPressed_ = true;
    pressX_ = x;
    pressY_ = y;
    dragStarted_ = false;
    pressedItemIdx_ = (button == BTN_LEFT) ? hoveredItemIdx_ : -1;
    return;
  }

  pointerPressed_ = false;
  if (dragStarted_) {
    dragStarted_ = false;
    return;
  }

  if (hasActionTarget_) {
    auto rows = buildOverlayActions();
    for (const auto &r : rows) {
      if (r.rect.contains(x, y)) {
        if (r.onClick)
          r.onClick();
        return;
      }
    }
    hasActionTarget_ = false;
    surface_.requestFrame();
    return;
  }

  if (button == BTN_LEFT && hoveredHeaderBtn_ >= 0) {
    auto hdrBtns = buildHeaderButtons();
    if (hoveredHeaderBtn_ < static_cast<int>(hdrBtns.size()) &&
        hdrBtns[hoveredHeaderBtn_].onClick) {
      hdrBtns[hoveredHeaderBtn_].onClick();
    }
    return;
  }

  if (hoveredItemIdx_ >= 0 &&
      hoveredItemIdx_ < static_cast<int>(items_.size())) {
    const auto &it = items_[hoveredItemIdx_];
    if (button == BTN_RIGHT) {
      openActionOverlay(it);
    } else if (button == BTN_MIDDLE) {
      DesktopEntries::execDetached({"xdg-open", it.path});
      close(WaylandApp::nowMs());
    } else if (button == BTN_LEFT) {
      if (it.isDir) {
        navigateInto(it.path);
      } else {
        DesktopEntries::execDetached({"xdg-open", it.path});
        close(WaylandApp::nowMs());
      }
    }
  }
}

void FolderPopup::openActionOverlay(const FileItem &item) {
  actionTarget_ = item;
  hasActionTarget_ = true;
  hoveredOverlayIdx_ = -1;
  surface_.requestFrame();
}

void FolderPopup::handleAxis(double /*dx*/, double dy) {
  if (hasActionTarget_)
    return;
  double ms = maxScroll();
  if (ms <= 0.0)
    return;
  double next = std::clamp(scrollY_ + dy * 2.5, 0.0, ms);
  if (std::abs(next - scrollY_) > 0.05) {
    scrollY_ = next;
    surface_.requestFrame();
  }
}

void FolderPopup::handleKey(uint32_t keysym, uint32_t /*mods*/,
                            const std::string & /*utf8*/) {
  if (keysym == XKB_KEY_Escape) {
    if (hasActionTarget_) {
      hasActionTarget_ = false;
      surface_.requestFrame();
    } else {
      close(WaylandApp::nowMs());
    }
  } else if (keysym == XKB_KEY_BackSpace) {
    if (hasActionTarget_) {
      hasActionTarget_ = false;
      surface_.requestFrame();
    } else {
      navigateBack();
    }
  }
}

void FolderPopup::handleDndDrop(double /*x*/, double /*y*/,
                                const std::vector<std::string> &uris) {
  if (currentPath_.empty() || uris.empty())
    return;
  int copied = 0;
  for (const auto &u : uris) {
    std::string p = u;
    if (p.rfind("file://", 0) == 0)
      p = p.substr(7);
    std::string decoded;
    decoded.reserve(p.size());
    for (size_t i = 0; i < p.size(); ++i) {
      if (p[i] == '%' && i + 2 < p.size()) {
        int v = 0;
        if (std::sscanf(p.substr(i + 1, 2).c_str(), "%x", &v) == 1) {
          decoded.push_back(static_cast<char>(v));
          i += 2;
          continue;
        }
      }
      decoded.push_back(p[i]);
    }
    if (!decoded.empty() && decoded != currentPath_) {
      DesktopEntries::execDetached({"gio", "copy", decoded, currentPath_});
      copied++;
    }
  }
  if (copied > 0) {
    showToast("Copied into folder", WaylandApp::nowMs());
    dirReloadAtMs_ = WaylandApp::nowMs() + 250;
  }
}

} // namespace ldock::ui
