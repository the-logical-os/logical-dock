#include "ui/FolderPopup.hpp"
#include "core/UriUtils.hpp"

#include <logical-core/Clipboard.hpp>
#include <logical-core/Time.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <dirent.h>
#include <fcntl.h>
#include <filesystem>
#include <gio/gio.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace fs = std::filesystem;

namespace ldock::ui {

namespace {

constexpr double kPopupScaleMin = 0.86;
constexpr ltk::SpringSpec kPopupScaleSpring{350.0, 0.94, 0.005, 0.02};
constexpr ltk::SpringSpec kPopupAlphaSpring{420.0, 1.0, 0.005, 0.02};

struct ShowItemsCtx {
  std::string uri;
  std::string parent;
};

void onShowItemsReply(GObject *source, GAsyncResult *res, gpointer userData) {
  auto *ctx = static_cast<ShowItemsCtx *>(userData);
  GError *err = nullptr;
  GVariant *ret =
      g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), res, &err);
  if (ret) {
    g_variant_unref(ret);
  } else {
    if (err)
      g_error_free(err);
    DesktopEntries::execDetached({"xdg-open", ctx->parent});
  }
  delete ctx;
}

void onShowItemsBusReady(GObject *, GAsyncResult *res, gpointer userData) {
  auto *ctx = static_cast<ShowItemsCtx *>(userData);
  GError *err = nullptr;
  GDBusConnection *bus = g_bus_get_finish(res, &err);
  if (!bus) {
    if (err)
      g_error_free(err);
    DesktopEntries::execDetached({"xdg-open", ctx->parent});
    delete ctx;
    return;
  }
  GVariantBuilder builder;
  g_variant_builder_init(&builder, G_VARIANT_TYPE("as"));
  g_variant_builder_add(&builder, "s", ctx->uri.c_str());
  g_dbus_connection_call(
      bus, "org.freedesktop.FileManager1", "/org/freedesktop/FileManager1",
      "org.freedesktop.FileManager1", "ShowItems",
      g_variant_new("(ass)", &builder, ""), nullptr, G_DBUS_CALL_FLAGS_NONE,
      1500, nullptr, onShowItemsReply, ctx);
  g_object_unref(bus);
}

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

FolderPopup::FolderPopup(ltk::wayland::AppLoop &wl, ConfigManager &cfg,
                         IconTheme &icons, TaskbarApps &taskbar)
    : wl_(wl), cfg_(cfg), icons_(icons), taskbar_(taskbar), surface_(wl),
      host_(wl, surface_, cfg.theme()) {
  inotifyFd_ = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
  if (inotifyFd_ >= 0) {
    inotifyWatch_ =
        wl_.watchFd(inotifyFd_, POLLIN, [this](int, short) { processInotify(); });
  }

  surface_.onConfigured = [this](int, int) {
    if (show_ && !closing_ && !closedByDrag_ && surface_.wlSurface()) {
      wl_.addDismissableSurface(surface_.wlSurface(), [this]() {
        lastClearedAppId_ = targetAppId_;
        lastClearedTimeMs_ = lcore::steadyNowMs();
        close(lastClearedTimeMs_);
      });
    }
    if (revealPendingStart_ && show_ && !closing_) {
      revealPendingStart_ = false;
      double nowF = lcore::steadyNowMsF();
      revealProgress_.animateFromTo(0.0, 1.0, kPopupScaleSpring, nowF);
      revealAlpha_.animateFromTo(0.02, 1.0, kPopupAlphaSpring, nowF);
    }
    host_.requestRedraw();
  };
  surface_.onClosed = [this]() {
    show_ = false;
    visible_ = false;
    closing_ = false;
    revealPendingStart_ = false;
    hasActionTarget_ = false;
    transitionSnapshot_ = {};
    revealProgress_.setImmediate(0.0);
    revealAlpha_.setImmediate(0.0);
    resetDragState();
    if (onVisibilityChanged)
      onVisibilityChanged();
  };

  host_.setBuild([this](ltk::UiContext &ui) { buildUi(ui); });
  host_.onBeforeKey = [this](const ltk::wayland::KeyEvent &ev) {
    if (!ev.pressed)
      return false;
    if (ev.keysym == XKB_KEY_Escape) {
      if (hasActionTarget_) {
        hasActionTarget_ = false;
        host_.requestRedraw();
      } else {
        close(lcore::steadyNowMs());
      }
      return true;
    }
    if (ev.keysym == XKB_KEY_BackSpace) {
      if (hasActionTarget_) {
        hasActionTarget_ = false;
        host_.requestRedraw();
      } else {
        navigateBack();
      }
      return true;
    }
    return false;
  };
  host_.onBeforePointerMotion = [this](double, double) { return closing_; };
  host_.onBeforePointerButton = [this](const ltk::wayland::PointerButtonEvent &ev) {
    if (closing_)
      return true;
    if (ev.button == ltk::kMouseLeft) {
      leftButtonDown_ = ev.pressed;
      if (!ev.pressed)
        dragArmed_ = false;
    }
    if (!ev.pressed && ev.button == ltk::kMouseMiddle && !hasActionTarget_) {
      for (const auto &kv : itemNodeIds_) {
        ltk::Rect r{};
        if (kv.second != 0 && host_.ui().findNodeRect(kv.second, r) &&
            r.contains(ev.x, ev.y)) {
          DesktopEntries::execDetached({"xdg-open", kv.first});
          close(lcore::steadyNowMs());
          return true;
        }
      }
    }
    return false;
  };

  surface_.dnd.onEnter = [this](double, double,
                                const std::vector<std::string> &mimes) {
    for (const auto &m : mimes) {
      if (m == "text/uri-list") {
        dndHoverOverPopup_ = true;
        host_.requestRedraw();
        return std::string("text/uri-list");
      }
    }
    return std::string();
  };
  surface_.dnd.onLeave = [this]() {
    dndHoverOverPopup_ = false;
    host_.requestRedraw();
  };
  surface_.dnd.onDrop = [this](const std::string &, const std::string &data) {
    dndHoverOverPopup_ = false;
    handleDndDrop(parseUriList(data));
  };
}

FolderPopup::~FolderPopup() {
  surface_.onConfigured = nullptr;
  surface_.onClosed = nullptr;
  closeSurface();
  if (inotifyWatch_ != 0) {
    wl_.unwatchFd(inotifyWatch_);
    inotifyWatch_ = 0;
  }
  if (inotifyFd_ >= 0) {
    close(inotifyFd_);
    inotifyFd_ = -1;
  }
}

void FolderPopup::openForFolder(zwlr_layer_surface_v1 *parentDockLayer,
                                int anchorLocalX, int anchorLocalY,
                                const std::string &folderAppId,
                                uint64_t nowMs) {
  if (!parentDockLayer)
    return;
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

  parentDockLayer_ = parentDockLayer;
  anchorLocalX_ = anchorLocalX;
  anchorLocalY_ = anchorLocalY;
  targetAppId_ = folderAppId;
  rootFolderPath_ = path;
  currentPath_ = path;
  navStack_.clear();
  hasActionTarget_ = false;
  closedByDrag_ = false;
  resetDragState();
  statusToast_.clear();
  transitionSnapshot_ = {};
  host_.setTheme(cfg_.theme());

  loadDirectory();
  updateDirWatch();
  resetScroll();

  show_ = true;
  animBodyHeight_.setImmediate(targetBodyHeight());
  openSurface(nowMs);
  if (onVisibilityChanged)
    onVisibilityChanged();
}

void FolderPopup::close(uint64_t /*nowMs*/) {
  if (!show_)
    return;
  show_ = false;
  revealPendingStart_ = false;
  hasActionTarget_ = false;
  transitionSnapshot_ = {};
  if (surface_.wlSurface())
    wl_.removeDismissableSurface(surface_.wlSurface());
  surface_.clearInputRegion();
  if (!surface_.isConfigured() || ltk::snapAnimations()) {
    closeSurface();
    return;
  }
  closing_ = true;
  double nowF = lcore::steadyNowMsF();
  revealProgress_.animateTo(0.0, kPopupScaleSpring, nowF);
  revealAlpha_.animateTo(0.0, kPopupAlphaSpring, nowF);
  if (onVisibilityChanged)
    onVisibilityChanged();
  host_.requestRedraw();
}

void FolderPopup::hideImmediate() {
  show_ = false;
  closing_ = false;
  hasActionTarget_ = false;
  revealProgress_.setImmediate(0.0);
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
        (cname[1] == '\0' || (cname[1] == '.' && cname[2] == '\0')))
      continue;
    if (!includeHidden && cname[0] == '.')
      continue;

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
      if (!item.isDir && !isLink && (stx.stx_mask & STATX_SIZE))
        item.sizeBytes = static_cast<uint64_t>(stx.stx_size);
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
        if (!item.isDir && !isLink)
          item.sizeBytes = static_cast<uint64_t>(lst.st_size);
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
                if (a.sortTimeNs != b.sortTimeNs)
                  return a.sortTimeNs > b.sortTimeNs;
                return lessCaseInsensitive(a.name, b.name);
              }
              if (a.isDir != b.isDir)
                return a.isDir > b.isDir;
              return lessCaseInsensitive(a.name, b.name);
            });
}

void FolderPopup::updateDirWatch() {
  if (inotifyFd_ < 0)
    return;
  if (inotifyWd_ >= 0) {
    inotify_rm_watch(inotifyFd_, inotifyWd_);
    inotifyWd_ = -1;
  }
  if (!currentPath_.empty()) {
    inotifyWd_ = inotify_add_watch(
        inotifyFd_, currentPath_.c_str(),
        IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_CLOSE_WRITE |
            IN_ATTRIB);
  }
}

void FolderPopup::processInotify() {
  if (inotifyFd_ < 0)
    return;
  char buf[2048] __attribute__((aligned(__alignof__(struct inotify_event))));
  bool changed = false;
  while (read(inotifyFd_, buf, sizeof(buf)) > 0)
    changed = true;
  if (changed && show_)
    dirReloadAtMs_ = lcore::steadyNowMs() + 60;
}

void FolderPopup::resetScroll() {
  resetScrollPending_ = true;
  if (scrollWidgetId_ != 0)
    host_.ui().setScrollOffsetByWidgetId(scrollWidgetId_, 0.0, 0.0, false);
}

void FolderPopup::navigateInto(const std::string &path) {
  if (path.empty() || path == currentPath_)
    return;
  hasActionTarget_ = false;
  navStack_.push_back(currentPath_);
  currentPath_ = path;
  loadDirectory();
  updateDirWatch();
  resetScroll();
  animBodyHeight_.animateTo(targetBodyHeight(), SpringSpec::PixelFast(),
                            lcore::steadyNowMs());
  host_.requestRedraw();
}

void FolderPopup::navigateBack() {
  hasActionTarget_ = false;
  if (navStack_.empty())
    return;
  currentPath_ = navStack_.back();
  navStack_.pop_back();
  loadDirectory();
  updateDirWatch();
  resetScroll();
  animBodyHeight_.animateTo(targetBodyHeight(), SpringSpec::PixelFast(),
                            lcore::steadyNowMs());
  host_.requestRedraw();
}

void FolderPopup::showToast(const std::string &msg, uint64_t nowMs) {
  statusToast_ = msg;
  toastExpireMs_ = nowMs + 1600;
  host_.requestRedraw();
}

double FolderPopup::targetBodyHeight() const {
  if (items_.empty())
    return 140.0;
  if (gridMode()) {
    int rows = static_cast<int>((items_.size() + 2) / 3);
    return std::clamp(rows * 96.0 + 8.0, kMinBodyHeight, kMaxBodyHeight);
  }
  return std::clamp(items_.size() * 44.0 + 8.0, kMinBodyHeight, kMaxBodyHeight);
}

double FolderPopup::targetTotalHeight() const {
  return kHeaderHeight + 1.0 + animBodyHeight_.value() + kPopupPadding * 2.0;
}

void FolderPopup::openSurface(uint64_t nowMs) {
  const double elev = DockMetrics::kElevationMargin;
  double maxSurfH = kHeaderHeight + 1.0 + kMaxBodyHeight + kPopupPadding * 2.0 +
                    elev * 2.0 + 12.0;
  int surfW = static_cast<int>(std::ceil(kPopupWidth + elev * 2.0));
  int surfH = static_cast<int>(std::ceil(maxSurfH));

  double curH = targetTotalHeight();
  int boxY = static_cast<int>(std::floor(surfH - elev - curH));

  ltk::wayland::PopupConfig pcfg;
  pcfg.parentLayer = parentDockLayer_;
  pcfg.width = surfW;
  pcfg.height = surfH;
  pcfg.anchorRect = {anchorLocalX_, anchorLocalY_, 1, 1};
  pcfg.placement = ltk::wayland::PopupPlacement::Above;
  pcfg.offsetY = -8 + static_cast<int>(elev);
  pcfg.grab = false;
  pcfg.interactive = true;
  pcfg.hasCustomInputRect = true;
  pcfg.inputRect = {static_cast<int>(elev), boxY,
                    static_cast<int>(std::ceil(kPopupWidth)),
                    static_cast<int>(std::ceil(curH))};

  if (!surface_.isCreated()) {
    surface_.create(pcfg);
  } else if (!surface_.reposition(pcfg)) {
    closeSurface();
    surface_.create(pcfg);
  } else {
    surface_.setInputRect(pcfg.inputRect.x, pcfg.inputRect.y,
                          pcfg.inputRect.w, pcfg.inputRect.h);
  }

  closing_ = false;
  revealPendingStart_ = !ltk::snapAnimations() && !surface_.isConfigured();
  double nowF = lcore::steadyNowMsF();
  double startR =
      visible_ ? std::clamp(revealProgress_.value(), 0.0, 1.0) : 0.0;
  double startA =
      visible_ ? std::clamp(revealAlpha_.value(), 0.02, 1.0) : 0.02;
  revealProgress_.animateFromTo(startR, 1.0, kPopupScaleSpring, nowF);
  revealAlpha_.animateFromTo(startA, 1.0, kPopupAlphaSpring, nowF);
  if (surface_.isConfigured() && surface_.wlSurface()) {
    wl_.addDismissableSurface(surface_.wlSurface(), [this]() {
      lastClearedAppId_ = targetAppId_;
      lastClearedTimeMs_ = lcore::steadyNowMs();
      close(lastClearedTimeMs_);
    });
  }
  visible_ = true;
  host_.requestRedraw();
}

void FolderPopup::closeSurface() {
  if (surface_.wlSurface())
    wl_.removeDismissableSurface(surface_.wlSurface());
  if (inotifyFd_ >= 0 && inotifyWd_ >= 0) {
    inotify_rm_watch(inotifyFd_, inotifyWd_);
    inotifyWd_ = -1;
  }
  if (surface_.isCreated())
    surface_.destroy();
  items_.clear();
  items_.shrink_to_fit();
  itemNodeIds_.clear();
  visible_ = false;
  closing_ = false;
  revealPendingStart_ = false;
  transitionSnapshot_ = {};
  revealProgress_.setImmediate(0.0);
  revealAlpha_.setImmediate(0.0);
  resetDragState();
  if (onVisibilityChanged)
    onVisibilityChanged();
}

void FolderPopup::tick(uint64_t nowMs) {
  double nowF = lcore::steadyNowMsF();
  if (dirReloadAtMs_ > 0 && nowMs >= dirReloadAtMs_) {
    dirReloadAtMs_ = 0;
    loadDirectory();
    animBodyHeight_.animateTo(targetBodyHeight(), SpringSpec::PixelFast(),
                              nowF);
    host_.requestRedraw();
  }

  if (!statusToast_.empty() && nowMs >= toastExpireMs_) {
    statusToast_.clear();
    host_.requestRedraw();
  }

  if (!visible_ && !show_ && !closing_)
    return;

  bool hAnim = animBodyHeight_.update(nowF);
  bool wasAnim = revealProgress_.running() || revealAlpha_.running();
  bool rAnim = revealProgress_.update(nowF);
  bool aAnim = revealAlpha_.update(nowF);
  bool settled =
      wasAnim && !revealProgress_.running() && !revealAlpha_.running();

  if (closing_) {
    bool occludedTimeout = surface_.isFramePending() &&
                           surface_.frameSentMs() > 0 &&
                           nowMs > surface_.frameSentMs() + 120;
    if (ltk::snapAnimations() ||
        (revealProgress_.value() <= 0.005 && revealAlpha_.value() <= 0.01) ||
        (!revealProgress_.running() && !revealAlpha_.running()) ||
        (occludedTimeout && !revealProgress_.running())) {
      closeSurface();
      return;
    }
  }

  if (hAnim && surface_.isCreated() && !closedByDrag_ && !closing_) {
    const double elev = DockMetrics::kElevationMargin;
    double curH = targetTotalHeight();
    int boxY = static_cast<int>(std::floor(surface_.height() - elev - curH));
    if (surface_.setInputRect(static_cast<int>(elev), boxY,
                              static_cast<int>(std::ceil(kPopupWidth)),
                              static_cast<int>(std::ceil(curH))) &&
        surface_.isConfigured() && !(hAnim || rAnim || aAnim)) {
      surface_.commit();
    }
  }

  if ((hAnim || rAnim || aAnim || settled) && surface_.isCreated())
    host_.requestRedraw();
}

uint64_t FolderPopup::nextWakeupMs(uint64_t nowMs) const {
  uint64_t waitMs = UINT64_MAX;
  if (closing_ && surface_.isFramePending() && surface_.frameSentMs() > 0) {
    uint64_t deadline = surface_.frameSentMs() + 120;
    waitMs = nowMs >= deadline ? 16 : (deadline - nowMs);
  } else if ((visible_ || show_ || closing_) &&
             (animBodyHeight_.running() || revealProgress_.running() ||
              revealAlpha_.running()) &&
             surface_.isConfigured() && !surface_.isFramePending()) {
    waitMs = 16;
  }
  if (dirReloadAtMs_ > 0)
    waitMs = std::min(waitMs,
                      dirReloadAtMs_ <= nowMs ? 0 : (dirReloadAtMs_ - nowMs));
  if (!statusToast_.empty())
    waitMs = std::min(waitMs,
                      toastExpireMs_ <= nowMs ? 0 : (toastExpireMs_ - nowMs));
  return waitMs;
}

void FolderPopup::resetDragState() {
  dragArmed_ = false;
  dragStarted_ = false;
  leftButtonDown_ = false;
  dragAccumX_ = 0.0;
  dragAccumY_ = 0.0;
  host_.ui().pointerLeave();
}

void FolderPopup::startDragForItem(const FileItem &item) {
  std::string uri = encodeFileUri(item.path);
  std::vector<std::pair<std::string, std::string>> payloads = {
      {"text/uri-list", uri + "\r\n"},
      {"x-special/gnome-copied-files", "copy\n" + uri},
  };
  ltk::Image iconImg;
  if (item.isImage)
    iconImg = icons_.getImageThumbnail(item.path, 48, /*asyncOnly=*/true);
  if (!iconImg)
    iconImg = icons_.getIcon(item.iconName, 48);
  std::vector<uint8_t> bytes;
  int iw = 0, ih = 0, istride = 0;
  const uint8_t *px = nullptr;
  if (iconImg && iconImg.copyArgb32Premul(bytes, iw, ih, istride))
    px = bytes.data();

  closedByDrag_ = true;
  if (surface_.clearInputRegion())
    surface_.commit();
  wl_.startOutgoingDrag(surface_.wlSurface(), payloads, px, iw, ih, istride);
  resetDragState();
  close(lcore::steadyNowMs());
}

void FolderPopup::handleOverlayAction(int actionIdx) {
  uint64_t now = lcore::steadyNowMs();
  const std::string p = actionTarget_.path;
  if (p.empty() || p.front() != '/')
    return;
  if (actionIdx == 0) {
    DesktopEntries::execDetached({"xdg-open", p});
    close(now);
  } else if (actionIdx == 1) {
    auto *ctx = new ShowItemsCtx{};
    ctx->uri = encodeFileUri(p);
    ctx->parent = fs::path(p).parent_path().string();
    if (ctx->parent.empty())
      ctx->parent = "/";
    g_bus_get(G_BUS_TYPE_SESSION, nullptr, onShowItemsBusReady, ctx);
    close(now);
  } else if (actionIdx == 2) {
    lcore::setClipboardMime("text/uri-list", encodeFileUri(p) + "\n");
    hasActionTarget_ = false;
    showToast("File copied", now);
  } else if (actionIdx == 3) {
    lcore::setClipboardText(p);
    hasActionTarget_ = false;
    showToast("Path copied", now);
  } else if (actionIdx == 4) {
    DesktopEntries::execDetached({"gio", "trash", "--", p});
    hasActionTarget_ = false;
    showToast("Moved to trash", now);
  }
}

void FolderPopup::buildDeclarativePopup(
    ltk::UiContext &ui, const std::string &folderTitle,
    const std::vector<FileItem> &items, IconTheme &icons, bool gridMode,
    bool sortByDate, bool showHidden, bool canGoBack, double bodyHeight,
    double revealProgress, bool dndHover, const std::string &toast,
    bool hasActionOverlay, const FileItem &actionTarget,
    std::function<void()> onBack, std::function<void()> onToggleGrid,
    std::function<void()> onToggleSort, std::function<void()> onToggleHidden,
    std::function<void()> onOpenFolder,
    std::function<void(const FileItem &)> onItemClick,
    std::function<void(const FileItem &)> onItemRightClick,
    std::function<void(const FileItem &, ltk::Vec2 delta, int phase)> onItemDrag,
    std::function<void()> onDismissOverlay,
    std::function<void(int actionIdx)> onOverlayAction,
    std::function<void(const FileItem &, ltk::WidgetId)> onRecordItemId,
    std::function<void(ltk::WidgetId)> onRecordScrollId, double revealAlpha,
    ltk::Vec2 revealPivot) {
  double clampedReveal = std::clamp(revealProgress, 0.0, 1.0);
  const double paintAlpha =
      (revealAlpha >= 0.0) ? std::clamp(revealAlpha, 0.0, 1.0)
                           : std::clamp(clampedReveal, 0.0, 1.0);
  if (paintAlpha <= 0.002)
    return;

  if (clampedReveal < 0.999 || paintAlpha < 0.999) {
    int vpW = static_cast<int>(std::round(ui.viewportWidth()));
    int vpH = static_cast<int>(std::round(ui.viewportHeight()));
    if (vpW <= 0 || vpH <= 0)
      return;
    ltk::Painter off = ltk::Painter::createOffscreen(vpW, vpH, 1.0);
    ltk::UiContext snapUi;
    snapUi.beginFrame(static_cast<double>(vpW), static_cast<double>(vpH),
                      ui.nowMs(), ui.theme());
    buildDeclarativePopup(snapUi, folderTitle, items, icons, gridMode,
                          sortByDate, showHidden, canGoBack, bodyHeight, 1.0,
                          dndHover, toast, hasActionOverlay, actionTarget, {},
                          {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, 1.0,
                          revealPivot);
    snapUi.endFrame(off);
    ltk::Image snap = off.snapshotImage();
    double px = (revealPivot.x >= 0.0) ? revealPivot.x : (vpW * 0.5);
    double py = (revealPivot.x >= 0.0)
                    ? revealPivot.y
                    : (vpH - DockMetrics::kElevationMargin);
    double scale = kPopupScaleMin + (1.0 - kPopupScaleMin) * clampedReveal;
    ui.canvas(
        ltk::SizeSpec::Fill(), ltk::SizeSpec::Fill(),
        [snap, px, py, scale, paintAlpha](ltk::Painter &p, ltk::Rect r) {
          if (!snap.valid())
            return;
          ltk::Rect dst{px + (0.0 - px) * scale, py + (0.0 - py) * scale,
                        r.w * scale, r.h * scale};
          p.drawImage(snap, dst, ltk::ImageFit::Fill, {}, paintAlpha);
        },
        "folder_transition_static");
    return;
  }

  const auto &theme = ui.theme();
  const double elev = DockMetrics::kElevationMargin;

  ui.box({.width = ltk::SizeSpec::Fill(),
          .height = ltk::SizeSpec::Fill(),
          .padding = ltk::Insets::all(elev),
          .align = ltk::Align::Center,
          .justify = ltk::Justify::End},
         [&]() {
           ui.column(
               {.id = "folder_card",
                .width = ltk::SizeSpec::Fixed(kPopupWidth),
                .padding = ltk::Insets::all(kPopupPadding),
                .gap = 0.0,
                .radius = ltk::CornerRadii::all(DockMetrics::kWindowRounding),
                .bg = theme.layer0,
                .border = {dndHover ? 1.5 : 1.0,
                           dndHover ? theme.primary : theme.layer0Border},
                .shadow = {8.0, 2.0, theme.shadowSoft},
                .clip = true},
               [&]() {
                 // Header toolbar
                 ui.row({.id = "folder_hdr",
                         .width = ltk::SizeSpec::Fill(),
                         .height = ltk::SizeSpec::Fixed(kHeaderHeight),
                         .padding = ltk::Insets::xy(4.0, 0.0),
                         .gap = 2.0,
                         .align = ltk::Align::Center},
                        [&]() {
                          if (canGoBack) {
                            auto backResp = ui.iconButton(
                                {.id = "btn_back",
                                 .icon = "arrow_back",
                                 .variant = ltk::IconButtonVariant::Standard,
                                 .size = 28.0,
                                 .iconSize = 18.0});
                            if (backResp.clicked && onBack)
                              onBack();
                          }

                          ui.column({.width = ltk::SizeSpec::Weight(1.0),
                                     .padding = ltk::Insets::xy(4.0, 0.0),
                                     .gap = 1.0,
                                     .justify = ltk::Justify::Center},
                                    [&]() {
                                      ui.text(folderTitle,
                                              {.sizePx = theme.fontSmall,
                                               .weight = 600,
                                               .family = theme.fontMain,
                                               .color = theme.onLayer0,
                                               .ellipsize = true});
                                      std::string countText =
                                          std::to_string(items.size()) +
                                          (items.size() == 1 ? " item"
                                                             : " items");
                                      ui.text(countText,
                                              {.sizePx = theme.fontSmallest,
                                               .weight = 450,
                                               .family = theme.fontMain,
                                               .color = theme.subtext});
                                    });

                          auto gridResp = ui.iconButton(
                              {.id = "btn_grid",
                               .icon = gridMode ? "view_list" : "grid_view",
                               .variant = ltk::IconButtonVariant::Standard,
                               .size = 28.0,
                               .iconSize = 17.0});
                          if (gridResp.clicked && onToggleGrid)
                            onToggleGrid();

                          auto sortResp = ui.iconButton(
                              {.id = "btn_sort",
                               .icon = sortByDate ? "schedule" : "sort_by_alpha",
                               .variant = sortByDate
                                              ? ltk::IconButtonVariant::Tonal
                                              : ltk::IconButtonVariant::Standard,
                               .size = 28.0,
                               .iconSize = 17.0,
                               .selected = sortByDate});
                          if (sortResp.clicked && onToggleSort)
                            onToggleSort();

                          auto hidResp = ui.iconButton(
                              {.id = "btn_hidden",
                               .icon = showHidden ? "visibility"
                                                  : "visibility_off",
                               .variant = showHidden
                                              ? ltk::IconButtonVariant::Tonal
                                              : ltk::IconButtonVariant::Standard,
                               .size = 28.0,
                               .iconSize = 17.0,
                               .selected = showHidden});
                          if (hidResp.clicked && onToggleHidden)
                            onToggleHidden();

                          auto openResp = ui.iconButton(
                              {.id = "btn_open_ext",
                               .icon = "open_in_new",
                               .variant = ltk::IconButtonVariant::Standard,
                               .size = 28.0,
                               .iconSize = 17.0});
                          if (openResp.clicked && onOpenFolder)
                            onOpenFolder();
                        });

                 ui.divider({.thickness = 1.0,
                             .color = Color::transparentize(
                                 theme.outlineVariant, 0.35)});

                 // Body stack (scroll area + optional overlay + toast)
                 ui.stack(
                     {.id = "folder_body",
                      .width = ltk::SizeSpec::Fill(),
                      .height = ltk::SizeSpec::Fixed(bodyHeight),
                      .align = ltk::Align::Center,
                      .justify = ltk::Justify::Center,
                      .clip = true},
                     [&]() {
                       auto scrollResp = ui.scrollArea(
                           {.id = "folder_scroll",
                            .width = ltk::SizeSpec::Fill(),
                            .height = ltk::SizeSpec::Fill(),
                            .padding = ltk::Insets::all(4.0)},
                           [&]() {
                             if (items.empty()) {
                               ui.column({.width = ltk::SizeSpec::Fill(),
                                          .height = ltk::SizeSpec::Fixed(
                                              std::max(80.0, bodyHeight - 16.0)),
                                          .gap = 6.0,
                                          .align = ltk::Align::Center,
                                          .justify = ltk::Justify::Center},
                                         [&]() {
                                           ui.icon("folder_open",
                                                   {.sizePx = 34.0,
                                                    .color = theme.subtext,
                                                    .family = theme.fontIcon});
                                           ui.text("Empty folder",
                                                   {.sizePx = theme.fontSmall,
                                                    .family = theme.fontMain,
                                                    .color = theme.subtext});
                                         });
                               return;
                             }

                             auto drawItemVisual = [&](const FileItem &it,
                                                       double boxSz,
                                                       double iconSz,
                                                       double thumbR) {
                               if (it.isImage) {
                                 ltk::Image thumb = icons.getImageThumbnail(
                                     it.path, static_cast<int>(boxSz) + 8, true);
                                 if (thumb) {
                                   ui.image(thumb, boxSz, boxSz,
                                            ltk::ImageFit::Cover,
                                            ltk::CornerRadii::all(thumbR));
                                   return;
                                 }
                                 ltk::Image ph = icons.getIcon(
                                     "image-x-generic", static_cast<int>(iconSz));
                                 if (ph) {
                                   ui.image(ph, iconSz, iconSz,
                                            ltk::ImageFit::Contain);
                                 } else {
                                   ui.icon("image",
                                           {.sizePx = iconSz * 0.65,
                                            .color = theme.subtext,
                                            .family = theme.fontIcon});
                                 }
                                 return;
                               }
                               ltk::Image ic = icons.getIcon(
                                   it.iconName, static_cast<int>(iconSz));
                               if (ic) {
                                 ui.image(ic, iconSz, iconSz,
                                          ltk::ImageFit::Contain);
                               } else {
                                 ui.icon(it.isDir ? "folder" : "draft",
                                         {.sizePx = iconSz * 0.85,
                                          .color = it.isDir ? theme.primary
                                                            : theme.subtext,
                                          .fill = it.isDir ? 1.0 : 0.0,
                                          .family = theme.fontIcon});
                               }
                             };

                             if (gridMode) {
                               ui.grid({.id = "folder_grid",
                                        .width = ltk::SizeSpec::Fill(),
                                        .columns = 3,
                                        .gapX = 4.0,
                                        .gapY = 4.0},
                                       [&]() {
                                         for (const auto &it : items) {
                                           auto scope = ui.idScope(it.path);
                                           bool &hov =
                                               ui.state<bool>("hov", false);
                                           Color bg = ui.animateColor(
                                               "bg",
                                               (!hasActionOverlay && hov)
                                                   ? Color::transparentize(
                                                         theme.onLayer0, 0.90)
                                                   : Color::transparent());

                                           ltk::InteractOpts interact;
                                           interact.enabled = !hasActionOverlay;
                                           interact.captureDrag = true;
                                           interact.onHover = [&hov](bool h) {
                                             hov = h;
                                           };
                                           interact.onClick =
                                               [it, onItemClick]() {
                                                 if (onItemClick)
                                                   onItemClick(it);
                                               };
                                           interact.onRightClick =
                                               [it, onItemRightClick](ltk::Vec2) {
                                                 if (onItemRightClick)
                                                   onItemRightClick(it);
                                               };
                                           interact.onDrag =
                                               [it, onItemDrag](ltk::Vec2 d,
                                                                ltk::Vec2,
                                                                int phase) {
                                                 if (onItemDrag)
                                                   onItemDrag(it, d, phase);
                                               };

                                           auto cell = ui.column(
                                               {.id = "cell",
                                                .width = ltk::SizeSpec::Fill(),
                                                .height =
                                                    ltk::SizeSpec::Fixed(92.0),
                                                .padding =
                                                    ltk::Insets::xy(4.0, 6.0),
                                                .gap = 4.0,
                                                .align = ltk::Align::Center,
                                                .radius = ltk::CornerRadii::all(
                                                    theme.radiusSm),
                                                .bg = bg,
                                                .interact = std::move(interact)},
                                               [&]() {
                                                 ui.stack(
                                                     {.width = 46.0,
                                                      .height = 46.0,
                                                      .align =
                                                          ltk::Align::Center,
                                                      .justify =
                                                          ltk::Justify::Center},
                                                     [&]() {
                                                       drawItemVisual(it, 46.0,
                                                                      44.0,
                                                                      8.0);
                                                       if (it.isDir && hov &&
                                                           !hasActionOverlay) {
                                                         ui.box(
                                                             {.width = 16.0,
                                                              .height = 16.0,
                                                              .align =
                                                                  ltk::Align::
                                                                      Center,
                                                              .justify = ltk::
                                                                  Justify::
                                                                      Center,
                                                              .radius = ltk::
                                                                  CornerRadii::
                                                                      pill(),
                                                              .bg =
                                                                  theme.layer2,
                                                              .border =
                                                                  {1.0,
                                                                   theme
                                                                       .layer0Border},
                                                              .offset = {15.0,
                                                                         15.0}},
                                                             [&]() {
                                                               ui.icon(
                                                                   "chevron_"
                                                                   "right",
                                                                   {.sizePx =
                                                                        12.0,
                                                                    .color = theme
                                                                        .onLayer0,
                                                                    .family = theme
                                                                        .fontIcon});
                                                             });
                                                       }
                                                     });
                                                 ui.text(
                                                     it.name,
                                                     {.sizePx =
                                                          theme.fontSmaller,
                                                      .weight = 450,
                                                      .family = theme.fontMain,
                                                      .color = theme.onLayer0,
                                                      .align =
                                                          ltk::TextAlign::Center,
                                                      .wrap = true,
                                                      .ellipsize = true,
                                                      .maxLines = 2},
                                                     ltk::SizeSpec::Fill());
                                               });
                                           if (onRecordItemId)
                                             onRecordItemId(it, cell.id);
                                         }
                                       });
                             } else {
                               ui.column({.id = "folder_list",
                                          .width = ltk::SizeSpec::Fill(),
                                          .gap = 2.0},
                                         [&]() {
                                           for (const auto &it : items) {
                                             auto scope = ui.idScope(it.path);
                                             bool &hov =
                                                 ui.state<bool>("hov", false);
                                             Color bg = ui.animateColor(
                                                 "bg",
                                                 (!hasActionOverlay && hov)
                                                     ? Color::transparentize(
                                                           theme.onLayer0, 0.90)
                                                     : Color::transparent());

                                             ltk::InteractOpts interact;
                                             interact.enabled =
                                                 !hasActionOverlay;
                                             interact.captureDrag = true;
                                             interact.onHover = [&hov](bool h) {
                                               hov = h;
                                             };
                                             interact.onClick =
                                                 [it, onItemClick]() {
                                                   if (onItemClick)
                                                     onItemClick(it);
                                                 };
                                             interact.onRightClick =
                                                 [it,
                                                  onItemRightClick](ltk::Vec2) {
                                                   if (onItemRightClick)
                                                     onItemRightClick(it);
                                                 };
                                             interact.onDrag =
                                                 [it, onItemDrag](ltk::Vec2 d,
                                                                  ltk::Vec2,
                                                                  int phase) {
                                                   if (onItemDrag)
                                                     onItemDrag(it, d, phase);
                                                 };

                                             auto row = ui.row(
                                                 {.id = "lrow",
                                                  .width = ltk::SizeSpec::Fill(),
                                                  .height =
                                                      ltk::SizeSpec::Fixed(42.0),
                                                  .padding =
                                                      ltk::Insets::xy(8.0, 0.0),
                                                  .gap = 10.0,
                                                  .align = ltk::Align::Center,
                                                  .radius =
                                                      ltk::CornerRadii::all(
                                                          theme.radiusSm),
                                                  .bg = bg,
                                                  .interact =
                                                      std::move(interact)},
                                                 [&]() {
                                                   drawItemVisual(it, 28.0,
                                                                  26.0, 5.0);
                                                   ui.text(
                                                       it.name,
                                                       {.sizePx =
                                                            theme.fontSmall,
                                                        .weight = 450,
                                                        .family =
                                                            theme.fontMain,
                                                        .color = theme.onLayer0,
                                                        .ellipsize = true},
                                                       ltk::SizeSpec::Weight(
                                                           1.0));
                                                   if (it.isDir) {
                                                     ui.icon(
                                                         "chevron_right",
                                                         {.sizePx = 18.0,
                                                          .color =
                                                              theme.subtext,
                                                          .family =
                                                              theme.fontIcon});
                                                   } else {
                                                     ui.text(
                                                         it.sizeText,
                                                         {.sizePx =
                                                              theme.fontSmallest,
                                                          .family =
                                                              theme.fontMain,
                                                          .color =
                                                              theme.subtext});
                                                   }
                                                 });
                                             if (onRecordItemId)
                                               onRecordItemId(it, row.id);
                                           }
                                         });
                             }
                           });
                       if (onRecordScrollId)
                         onRecordScrollId(scrollResp.id);

                       // Inline right-click file action overlay
                       if (hasActionOverlay) {
                         ui.box({.width = ltk::SizeSpec::Fill(),
                                 .height = ltk::SizeSpec::Fill(),
                                 .align = ltk::Align::Center,
                                 .justify = ltk::Justify::Center,
                                 .bg = Color::transparentize(theme.layer0, 0.15),
                                 .interact = {.enabled = true,
                                              .onClick = onDismissOverlay}},
                                [&]() {
                                  ui.column(
                                      {.width = ltk::SizeSpec::Fixed(240.0),
                                       .padding = ltk::Insets::all(7.0),
                                       .gap = 2.0,
                                       .radius = ltk::CornerRadii::all(
                                           theme.radiusMd),
                                       .bg = theme.layer1,
                                       .border = {1.0, theme.layer0Border},
                                       .interact = {.enabled = true}},
                                      [&]() {
                                        ui.row(
                                            {.width = ltk::SizeSpec::Fill(),
                                             .height =
                                                 ltk::SizeSpec::Fixed(26.0),
                                             .padding =
                                                 ltk::Insets::xy(8.0, 0.0),
                                             .gap = 8.0,
                                             .align = ltk::Align::Center},
                                            [&]() {
                                              ui.text(
                                                  actionTarget.name,
                                                  {.sizePx = theme.fontSmall,
                                                   .weight = 600,
                                                   .family = theme.fontMain,
                                                   .color = theme.onLayer0,
                                                   .ellipsize = true},
                                                  ltk::SizeSpec::Weight(1.0));
                                              if (!actionTarget.isDir) {
                                                ui.text(
                                                    actionTarget.sizeText,
                                                    {.sizePx =
                                                         theme.fontSmallest,
                                                     .family = theme.fontMain,
                                                     .color = theme.subtext});
                                              }
                                            });

                                        struct OvItem {
                                          const char *icon;
                                          std::string label;
                                          bool destructive;
                                          int idx;
                                        };
                                        OvItem ovItems[] = {
                                            {actionTarget.isDir ? "folder_open"
                                                                : "open_in_new",
                                             actionTarget.isDir ? "Open folder"
                                                                : "Open",
                                             false, 0},
                                            {"folder_open", "Show in folder",
                                             false, 1},
                                            {"file_copy", "Copy file", false, 2},
                                            {"content_copy", "Copy path", false,
                                             3},
                                            {"delete", "Move to trash", true, 4},
                                        };
                                        for (size_t i = 0; i < 5; ++i) {
                                          if (i == 4) {
                                            ui.divider(
                                                {.thickness = 1.0,
                                                 .margin =
                                                     ltk::Insets::xy(4.0, 2.0),
                                                 .color = Color::transparentize(
                                                     theme.subtext, 0.75)});
                                          }
                                          const auto &ov = ovItems[i];
                                          auto sc = ui.idScope(ov.idx + 100);
                                          bool &hov =
                                              ui.state<bool>("hov", false);
                                          Color hc =
                                              ov.destructive
                                                  ? Color::transparentize(
                                                        theme.error, 0.85)
                                                  : Color::transparentize(
                                                        theme.onLayer0, 0.90);
                                          Color fg = ov.destructive
                                                         ? theme.error
                                                         : theme.onLayer0;
                                          ui.row(
                                              {.width = ltk::SizeSpec::Fill(),
                                               .height =
                                                   ltk::SizeSpec::Fixed(32.0),
                                               .padding =
                                                   ltk::Insets::xy(8.0, 0.0),
                                               .gap = 8.0,
                                               .align = ltk::Align::Center,
                                               .radius = ltk::CornerRadii::all(
                                                   theme.radiusXs),
                                               .bg = hov ? hc
                                                         : Color::transparent(),
                                               .interact =
                                                   {.enabled = true,
                                                    .onClick =
                                                        [onOverlayAction,
                                                         idx = ov.idx]() {
                                                          if (onOverlayAction)
                                                            onOverlayAction(
                                                                idx);
                                                        },
                                                    .onHover =
                                                        [&hov](bool h) {
                                                          hov = h;
                                                        }}},
                                              [&]() {
                                                ui.icon(
                                                    ov.icon,
                                                    {.sizePx = 17.0,
                                                     .color = fg,
                                                     .family = theme.fontIcon});
                                                ui.text(
                                                    ov.label,
                                                    {.sizePx = theme.fontSmall,
                                                     .family = theme.fontMain,
                                                     .color = fg});
                                              });
                                        }
                                      });
                                });
                       }

                       // Status toast
                       if (!toast.empty()) {
                         ui.box({.width = ltk::SizeSpec::Fill(),
                                 .height = ltk::SizeSpec::Fill(),
                                 .padding = ltk::Insets::trbl(0.0, 0.0, 8.0, 0.0),
                                 .align = ltk::Align::Center,
                                 .justify = ltk::Justify::End},
                                [&]() {
                                  ui.box({.padding = ltk::Insets::xy(12.0, 5.0),
                                          .radius = ltk::CornerRadii::pill(),
                                          .bg = theme.layer2,
                                          .border = {1.0, theme.layer0Border}},
                                         [&]() {
                                           ui.text(
                                               toast,
                                               {.sizePx = theme.fontSmaller,
                                                .family = theme.fontMain,
                                                .color = theme.onLayer0});
                                         });
                                });
                       }
                     });
               });
         });
}

void FolderPopup::buildUi(ltk::UiContext &ui) {
  if (!visible_ && !show_ && !closing_)
    return;
  double rev = std::clamp(revealProgress_.value(), 0.0, 1.0);
  double alpha = std::clamp(revealAlpha_.value(), 0.0, 1.0);
  if (alpha <= 0.002)
    return;

  std::string title = currentPath_ == "/"
                          ? "/"
                          : TaskbarApps::folderNameForPath(currentPath_);
  const double elev = DockMetrics::kElevationMargin;
  const double bodyH = animBodyHeight_.value();
  const double cardH = kHeaderHeight + 1.0 + bodyH + kPopupPadding * 2.0;
  const double cardX = (ui.viewportWidth() - kPopupWidth) * 0.5;
  const double cardY = ui.viewportHeight() - elev - cardH;
  double px = cardX + kPopupWidth * 0.5;
  double py = cardY + cardH;
  if (surface_.hasPopupPosition()) {
    px = std::clamp(static_cast<double>(anchorLocalX_ - surface_.popupX()),
                    cardX, cardX + kPopupWidth);
    py = (surface_.popupY() >= anchorLocalY_) ? cardY : (cardY + cardH);
  }

  const bool inTransition = closing_ || revealProgress_.running() ||
                            revealAlpha_.running() || rev < 0.999 ||
                            alpha < 0.999;
  if (inTransition) {
    int vpW = static_cast<int>(std::round(ui.viewportWidth()));
    int vpH = static_cast<int>(std::round(ui.viewportHeight()));
    if (vpW <= 0 || vpH <= 0)
      return;
    double surfScale = std::max(0.25, surface_.scaleFactor());
    if (!transitionSnapshot_.valid() || snapshotW_ != vpW ||
        snapshotH_ != vpH || std::abs(snapshotScale_ - surfScale) > 1e-4 ||
        std::abs(snapshotBodyH_ - bodyH) > 0.5) {
      ltk::Painter off = ltk::Painter::createOffscreen(vpW, vpH, surfScale);
      ltk::UiContext snapUi;
      if (scrollWidgetId_ != 0) {
        ltk::Vec2 savedScroll = ui.scrollOffsetByWidgetId(scrollWidgetId_);
        snapUi.setScrollOffsetByWidgetId(scrollWidgetId_, savedScroll.x,
                                         savedScroll.y, false);
      }
      snapUi.beginFrame(static_cast<double>(vpW), static_cast<double>(vpH),
                        ui.nowMs(), ui.theme());
      buildDeclarativePopup(
          snapUi, title, items_, icons_, gridMode(), sortByDate(), showHidden(),
          !navStack_.empty(), bodyH, 1.0, dndHoverOverPopup_, statusToast_,
          hasActionTarget_, actionTarget_, {}, {}, {}, {}, {}, {}, {}, {}, {},
          {}, {}, {}, 1.0, ltk::Vec2{px, py});
      snapUi.endFrame(off);
      transitionSnapshot_ = off.snapshotImage();
      snapshotW_ = vpW;
      snapshotH_ = vpH;
      snapshotScale_ = surfScale;
      snapshotBodyH_ = bodyH;
    }

    double scale = kPopupScaleMin + (1.0 - kPopupScaleMin) * rev;
    ltk::Image snap = transitionSnapshot_;
    ui.canvas(
        ltk::SizeSpec::Fill(), ltk::SizeSpec::Fill(),
        [snap, px, py, scale, alpha](ltk::Painter &p, ltk::Rect r) {
          if (!snap.valid())
            return;
          ltk::Rect dst{px + (0.0 - px) * scale, py + (0.0 - py) * scale,
                        r.w * scale, r.h * scale};
          p.drawImage(snap, dst, ltk::ImageFit::Fill, {}, alpha);
        },
        "folder_transition");
    return;
  }

  transitionSnapshot_ = {};
  itemNodeIds_.clear();
  buildDeclarativePopup(
      ui, title, items_, icons_, gridMode(), sortByDate(), showHidden(),
      !navStack_.empty(), bodyH, 1.0, dndHoverOverPopup_, statusToast_,
      hasActionTarget_, actionTarget_,
      [this]() { navigateBack(); },
      [this]() {
        uint64_t now = lcore::steadyNowMs();
        cfg_.mutableConfig().folderGridMode =
            !cfg_.config().folderGridMode;
        cfg_.scheduleSave(now);
        resetScroll();
        animBodyHeight_.animateTo(targetBodyHeight(), SpringSpec::PixelFast(),
                                  now);
        host_.requestRedraw();
      },
      [this]() {
        uint64_t now = lcore::steadyNowMs();
        cfg_.mutableConfig().folderSortByDate =
            !cfg_.config().folderSortByDate;
        cfg_.scheduleSave(now);
        resetScroll();
        loadDirectory();
        host_.requestRedraw();
      },
      [this]() {
        uint64_t now = lcore::steadyNowMs();
        cfg_.mutableConfig().folderShowHidden =
            !cfg_.config().folderShowHidden;
        cfg_.scheduleSave(now);
        loadDirectory();
        animBodyHeight_.animateTo(targetBodyHeight(), SpringSpec::PixelFast(),
                                  now);
        host_.requestRedraw();
      },
      [this]() {
        if (!currentPath_.empty())
          DesktopEntries::execDetached({"xdg-open", currentPath_});
        close(lcore::steadyNowMs());
      },
      [this](const FileItem &it) {
        if (dragStarted_)
          return;
        if (it.isDir) {
          navigateInto(it.path);
        } else {
          DesktopEntries::execDetached({"xdg-open", it.path});
          close(lcore::steadyNowMs());
        }
      },
      [this](const FileItem &it) {
        actionTarget_ = it;
        hasActionTarget_ = true;
        host_.requestRedraw();
      },
      [this](const FileItem &it, ltk::Vec2 delta, int phase) {
        if (phase == 0) {
          dragStarted_ = false;
          dragArmed_ = leftButtonDown_ && !hasActionTarget_ && !closing_;
          dragAccumX_ = dragArmed_ ? delta.x : 0.0;
          dragAccumY_ = dragArmed_ ? delta.y : 0.0;
        } else if (phase == 1 && dragArmed_ && !dragStarted_ &&
                   !hasActionTarget_ && !closing_) {
          dragAccumX_ += delta.x;
          dragAccumY_ += delta.y;
          if (std::hypot(dragAccumX_, dragAccumY_) > 7.0) {
            dragStarted_ = true;
            dragArmed_ = false;
            startDragForItem(it);
          }
        } else if (phase == 2) {
          dragArmed_ = false;
          dragStarted_ = false;
          dragAccumX_ = dragAccumY_ = 0.0;
        }
      },
      [this]() {
        hasActionTarget_ = false;
        host_.requestRedraw();
      },
      [this](int idx) { handleOverlayAction(idx); },
      [this](const FileItem &it, ltk::WidgetId id) {
        itemNodeIds_.push_back({it.path, id});
      },
      [this](ltk::WidgetId sid) {
        scrollWidgetId_ = sid;
        if (resetScrollPending_ && scrollWidgetId_ != 0) {
          host_.ui().setScrollOffsetByWidgetId(scrollWidgetId_, 0.0, 0.0,
                                               false);
          resetScrollPending_ = false;
        }
      },
      1.0, ltk::Vec2{px, py});
}

void FolderPopup::handleDndDrop(const std::vector<std::string> &uris) {
  if (currentPath_.empty() || uris.empty())
    return;
  int copied = 0;
  for (const auto &u : uris) {
    std::string decoded = decodeFileUri(u);
    if (!decoded.empty() && decoded.front() == '/' &&
        decoded != currentPath_) {
      DesktopEntries::execDetached({"gio", "copy", "--", decoded, currentPath_});
      ++copied;
    }
  }
  if (copied > 0) {
    uint64_t now = lcore::steadyNowMs();
    showToast("Copied into folder", now);
    dirReloadAtMs_ = now + 250;
  }
}

} // namespace ldock::ui
