#include "ui/ContextMenu.hpp"
#include "ui/CairoHelpers.hpp"
#include "wayland/WlrLayerShellProtocol.hpp"

#include <algorithm>
#include <cmath>
#include <csignal>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <malloc.h>
#include <sys/wait.h>
#include <unistd.h>
#include <unordered_set>

namespace ldock::ui {

ContextMenu::ContextMenu(WaylandApp &wl, ConfigManager &cfg, IconTheme &icons,
                         DesktopEntries &desktop, TaskbarApps &taskbar,
                         HyprlandClient &hypr)
    : wl_(wl), cfg_(cfg), icons_(icons), desktop_(desktop), taskbar_(taskbar),
      hypr_(hypr), surface_(wl) {
  surface_.onRender = [this](cairo_t *cr, int w, int h) { render(cr, w, h); };
  surface_.onPointerLeave = [this]() {
    hoveredIdx_ = -1;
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
}

ContextMenu::~ContextMenu() {
  closeSurface();
  if (pickerPipeFd_ >= 0)
    close(pickerPipeFd_);
  if (pickerPid_ > 0) {
    int st = 0;
    waitpid(pickerPid_, &st, WNOHANG);
  }
}

void ContextMenu::open(wl_output *output, double anchorCenterX,
                       double dockActiveSurfaceHeight, ContextTargetKind kind,
                       const TaskbarAppEntry &entry, uint64_t nowMs) {
  output_ = output;
  anchorCenterX_ = anchorCenterX;
  dockSurfaceHeight_ = dockActiveSurfaceHeight;
  targetKind_ = kind;
  entry_ = entry;
  desktopEntry_ = (kind == ContextTargetKind::App)
                      ? desktop_.heuristicLookup(entry.appId)
                      : nullptr;
  hoveredIdx_ = -1;
  pressedIdx_ = -1;

  rebuildItems();
  show_ = true;
  openProgress_.animateTo(1.0, 160.0, EasingType::OutCubic, nowMs);
  openSurface(nowMs);
  if (onVisibilityChanged)
    onVisibilityChanged();
}

void ContextMenu::close(uint64_t nowMs) {
  if (!show_)
    return;
  show_ = false;
  wl_.stopFocusGrab();
  openProgress_.animateTo(0.0, 110.0, EasingType::InQuad, nowMs);
  if (onVisibilityChanged)
    onVisibilityChanged();
}

void ContextMenu::hideImmediate() {
  show_ = false;
  wl_.stopFocusGrab();
  openProgress_.setImmediate(0.0);
  closeSurface();
}

void ContextMenu::rebuildItems() {
  items_.clear();
  const double pad = 6.0;
  const auto &theme = cfg_.theme();

  auto addAction = [&](const std::string &label, const std::string &matIcon,
                       std::function<void()> cb, bool destructive = false,
                       bool activeHighlight = false,
                       const std::string &appIcon = "", double h = 34.0) {
    MenuItem item;
    item.kind = ItemKind::Action;
    item.label = label;
    item.materialIcon = matIcon;
    item.appIconName = appIcon;
    item.destructive = destructive;
    item.activeHighlight = activeHighlight;
    item.height = h;
    item.onClick = std::move(cb);
    items_.push_back(std::move(item));
  };

  auto addSeparator = [&]() {
    MenuItem item;
    item.kind = ItemKind::Separator;
    item.height = 5.0;
    items_.push_back(std::move(item));
  };

  auto addSectionLabel = [&](const std::string &label) {
    MenuItem item;
    item.kind = ItemKind::SectionLabel;
    item.label = label;
    item.height = 20.0;
    items_.push_back(std::move(item));
  };

  auto addSearchStyleSwitcher = [&]() {
    addSectionLabel("Search widget");
    struct ModeOpt {
      const char *label;
      const char *val;
    };
    static const ModeOpt opts[] = {
        {"Hidden", "off"},
        {"Search icon", "icon"},
        {"Search pill", "pill"},
        {"Search bar", "input"},
    };
    std::string cur = cfg_.config().searchStyle;
    for (const auto &o : opts) {
      bool sel = (cur == o.val);
      std::string val = o.val;
      addAction(
          o.label, sel ? "radio_button_checked" : "radio_button_unchecked",
          [this, val]() {
            cfg_.mutableConfig().searchStyle = val;
            cfg_.scheduleSave(WaylandApp::nowMs());
            if (onModelChanged)
              onModelChanged();
            close(WaylandApp::nowMs());
          },
          false, sel, "", 32.0);
    }
  };

  if (targetKind_ == ContextTargetKind::Apps) {
    addAction("Overview", "apps", [this]() {
      DesktopEntries::execDetached(
          {"qs", "-c", "ii", "ipc", "call", "search", "appsToggle"});
      close(WaylandApp::nowMs());
    });
    addAction("Pin folder...", "create_new_folder", [this]() {
      close(WaylandApp::nowMs());
      launchFolderPicker();
    });
    bool sq = cfg_.config().squircleTiles;
    addAction(
        "Squircle icons", sq ? "check_box" : "check_box_outline_blank",
        [this]() {
          cfg_.mutableConfig().squircleTiles = !cfg_.config().squircleTiles;
          cfg_.scheduleSave(WaylandApp::nowMs());
          if (onModelChanged)
            onModelChanged();
          close(WaylandApp::nowMs());
        },
        false, sq);
    addSeparator();
    addSearchStyleSwitcher();
    addSeparator();
    addAction("Dock Settings...", "settings", [this]() {
      DesktopEntries::execDetached(
          {"logical-settings", "--app", "logical-dock"});
      close(WaylandApp::nowMs());
    });
  } else if (targetKind_ == ContextTargetKind::Search) {
    addSearchStyleSwitcher();
    addSeparator();
    addAction("Open search", "search", [this]() {
      DesktopEntries::execDetached(
          {"qs", "-c", "ii", "ipc", "call", "search", "toggle"});
      close(WaylandApp::nowMs());
    });
  } else if (targetKind_ == ContextTargetKind::Folder) {
    std::string fPath = TaskbarApps::folderPathForId(entry_.appId);
    std::string fId = entry_.appId;
    addAction("Browse folder", "folder_open", [this, fId]() {
      close(WaylandApp::nowMs());
      if (onBrowseFolderRequested)
        onBrowseFolderRequested(fId);
    });
    addAction("Open in file manager", "open_in_new", [this, fPath]() {
      if (!fPath.empty())
        DesktopEntries::execDetached({"xdg-open", fPath});
      close(WaylandApp::nowMs());
    });
    addAction("Pin another folder...", "create_new_folder", [this]() {
      close(WaylandApp::nowMs());
      launchFolderPicker();
    });
    addSeparator();
    addAction("Unpin from dock", "keep_off", [this, fId]() {
      taskbar_.unpinApp(fId, WaylandApp::nowMs());
      if (onModelChanged)
        onModelChanged();
      close(WaylandApp::nowMs());
    });
  } else {
    // Regular app
    if (desktopEntry_ && !desktopEntry_->actions.empty()) {
      for (const auto &act : desktopEntry_->actions) {
        std::string execCmd = act.exec;
        std::string wdir = desktopEntry_->path;
        std::string icon = desktopEntry_->icon;
        std::string dname = desktopEntry_->name;
        std::string dpath = desktopEntry_->desktopPath;
        addAction(
            act.name, act.icon.empty() ? "play_arrow" : "",
            [this, execCmd, wdir, icon, dname, dpath]() {
              DesktopEntries::executeCommand(execCmd, wdir, icon, dname, dpath);
              close(WaylandApp::nowMs());
            },
            false, false, act.icon);
      }
      addSeparator();
    }

    addAction("New window", "add", [this]() {
      if (desktopEntry_) {
        DesktopEntries::executeCommand(desktopEntry_->exec, desktopEntry_->path,
                                       desktopEntry_->icon, desktopEntry_->name,
                                       desktopEntry_->desktopPath);
      } else if (!entry_.appId.empty()) {
        DesktopEntries::execDetached({entry_.appId});
      }
      close(WaylandApp::nowMs());
    });

    if (!entry_.toplevels.empty()) {
      std::string closeLabel =
          entry_.toplevels.size() > 1 ? "Close all windows" : "Close window";
      addAction(closeLabel, "close", [this]() {
        for (const auto &tl : entry_.toplevels) {
          if (tl)
            wl_.closeToplevel(tl->id);
        }
        close(WaylandApp::nowMs());
      });

      addAction(
          "Force kill", "cancel",
          [this]() {
            hypr_.refreshState();
            auto addrs = hypr_.addressesForApp(entry_.appId);
            for (const auto &addr : addrs) {
              hypr_.dispatch("closewindow address:" + addr);
            }
            auto pids = hypr_.pidsForApp(entry_.appId);
            for (int pid : pids) {
              if (pid > 0)
                kill(pid, SIGKILL);
            }
            close(WaylandApp::nowMs());
          },
          true);
    }

    addSeparator();
    bool pinned = taskbar_.isPinned(entry_.appId);
    addAction(pinned ? "Unpin from taskbar" : "Pin to taskbar",
              pinned ? "keep_off" : "keep", [this]() {
                taskbar_.togglePin(entry_.appId, WaylandApp::nowMs());
                if (onModelChanged)
                  onModelChanged();
                close(WaylandApp::nowMs());
              });
  }

  double maxTextW = 140.0;
  for (const auto &it : items_) {
    if (it.kind == ItemKind::Separator)
      continue;
    double sz = (it.kind == ItemKind::SectionLabel) ? theme.fontSmaller
                                                    : theme.fontSmall;
    Vec2 ext = measureTextNoCr(it.label, theme.fontMain, sz);
    double rowW = (it.kind == ItemKind::SectionLabel)
                      ? (ext.x + 20.0)
                      : (10.0 + 18.0 + 8.0 + ext.x + 10.0);
    maxTextW = std::max(maxTextW, rowW);
  }

  double innerW = std::max(200.0, std::ceil(maxTextW));
  menuW_ = innerW + pad * 2.0;

  double totalH = pad;
  const double spacing = 2.0;
  for (size_t i = 0; i < items_.size(); ++i) {
    if (i > 0)
      totalH += spacing;
    totalH += items_[i].height;
  }
  totalH += pad;
  menuH_ = totalH;

  // Lay out item rects relative to surface coordinates (bottom margin =
  // elevationMargin)
  double curY = theme.elevationMargin + pad;
  double leftX = theme.elevationMargin + pad;
  for (size_t i = 0; i < items_.size(); ++i) {
    if (i > 0)
      curY += spacing;
    items_[i].rect = {leftX, curY, innerW, items_[i].height};
    curY += items_[i].height;
  }
}

void ContextMenu::openSurface(uint64_t /*nowMs*/) {
  const auto &theme = cfg_.theme();
  int surfW = static_cast<int>(std::ceil(menuW_ + theme.elevationMargin * 2.0));
  int surfH = static_cast<int>(std::ceil(menuH_ + theme.elevationMargin * 2.0));

  OutputInfo *outInfo = wl_.findOutputByWl(output_);
  int scrW = outInfo ? outInfo->width : 1920;
  int leftMargin = static_cast<int>(std::round(anchorCenterX_ - surfW * 0.5));
  leftMargin = std::clamp(leftMargin, 4, std::max(4, scrW - surfW - 4));
  int bottomMargin = static_cast<int>(
      std::round(dockSurfaceHeight_ + 8.0 - theme.elevationMargin));

  if (!surface_.isCreated()) {
    uint32_t anchor =
        ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
    surface_.create(output_, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, anchor, surfW,
                    surfH, "logical-dock:menu", 0);
    surface_.setExclusiveZone(-1);
  } else if (surface_.width() != surfW || surface_.height() != surfH) {
    surface_.setSize(surfW, surfH);
  }
  surface_.setMargins(0, 0, bottomMargin, leftMargin);
  surface_.setInputRect(0, 0, surfW, surfH);
  surface_.commitState();

  wl_.startFocusGrab({surface_.surface()},
                     [this]() { close(WaylandApp::nowMs()); });

  visible_ = true;
  surface_.requestFrame();
}

void ContextMenu::closeSurface() {
  wl_.stopFocusGrab();
  bool wasCreated = surface_.isCreated();
  if (wasCreated) {
    surface_.destroy();
    malloc_trim(0);
  }
  visible_ = false;
  if (onVisibilityChanged)
    onVisibilityChanged();
}

void ContextMenu::tick(uint64_t nowMs) {
  pollFolderPicker(nowMs);
  if (!visible_ && !show_)
    return;

  bool anim = openProgress_.update(nowMs);
  if (!show_ && openProgress_.value() <= 0.002) {
    closeSurface();
    return;
  }
  if (anim && surface_.isCreated()) {
    surface_.requestFrame();
  }
}

uint64_t ContextMenu::nextWakeupMs(uint64_t /*nowMs*/) const {
  if ((visible_ || show_) && openProgress_.running()) {
    return 16;
  }
  return UINT64_MAX;
}

void ContextMenu::render(cairo_t *cr, int /*w*/, int h) {
  double prog = openProgress_.value();
  if (prog <= 0.001)
    return;

  const auto &theme = cfg_.theme();
  double pad = 6.0;
  double bgX = theme.elevationMargin;
  double targetBgH = menuH_;
  double curBgH = std::max(0.0, targetBgH * prog);
  double bgBottomY = h - theme.elevationMargin;
  double bgY = bgBottomY - curBgH;
  double alpha = std::min(1.0, prog * 2.5);

  bool useGroup = (alpha < 0.999);
  if (useGroup)
    cairo_push_group(cr);

  if (curBgH > 10.0) {
    ldock::ui::drawSoftShadow(cr, bgX, bgY, menuW_, curBgH, theme.windowRounding,
                   theme.colors.colShadow, 7.0, 2.0);
  }
  ldock::ui::drawRoundedRect(cr, bgX, bgY, menuW_, curBgH, theme.windowRounding,
                  theme.colors.colLayer0, theme.colors.colLayer0Border, 1.0);

  cairo_save(cr);
  roundedRectPath(cr, bgX + 1, bgY + 1, menuW_ - 2, std::max(0.0, curBgH - 2),
                  std::max(0.0, theme.windowRounding - 1));
  cairo_clip(cr);

  double slideY = (1.0 - prog) * 12.0;
  cairo_translate(cr, 0.0, slideY);

  for (size_t i = 0; i < items_.size(); ++i) {
    const auto &it = items_[i];
    if (it.kind == ItemKind::Separator) {
      double sy = it.rect.y + it.rect.h * 0.5;
      Color lineCol = Color::transparentize(theme.colors.colSubtext, 0.75);
      ldock::ui::setColor(cr, lineCol);
      cairo_set_line_width(cr, 1.0);
      cairo_move_to(cr, it.rect.x, sy);
      cairo_line_to(cr, it.rect.x + it.rect.w, sy);
      cairo_stroke(cr);
      continue;
    }
    if (it.kind == ItemKind::SectionLabel) {
      drawText(cr, it.label, theme.fontMain, theme.fontSmaller,
               theme.colors.colSubtext, it.rect.x + 10.0, it.rect.y,
               it.rect.w - 16.0, it.rect.h, TextAlign::Left);
      continue;
    }

    bool isHover = (static_cast<int>(i) == hoveredIdx_);
    bool isPress = (static_cast<int>(i) == pressedIdx_);
    if (isPress) {
      ldock::ui::drawRoundedRect(cr, it.rect.x, it.rect.y, it.rect.w, it.rect.h,
                      theme.windowRounding - pad,
                      Color::transparentize(theme.colors.colOnLayer0, 0.86));
    } else if (isHover) {
      ldock::ui::drawRoundedRect(cr, it.rect.x, it.rect.y, it.rect.w, it.rect.h,
                      theme.windowRounding - pad,
                      Color::transparentize(theme.colors.colOnLayer0, 0.92));
    }

    Color fg = it.destructive ? theme.m3.m3error
                              : (it.activeHighlight ? theme.colors.colPrimary
                                                    : theme.colors.colOnLayer0);

    double iconCenterX = it.rect.x + 10.0 + 9.0;
    double iconCenterY = it.rect.y + it.rect.h * 0.5;
    if (!it.appIconName.empty()) {
      if (auto *surf = icons_.getIconSurface(it.appIconName, 18)) {
        drawSurfaceScaled(cr, surf, iconCenterX - 9.0, iconCenterY - 9.0, 18.0,
                          18.0);
      } else {
        ldock::ui::drawMaterialSymbol(cr, "play_arrow", 18.0, fg, iconCenterX,
                           iconCenterY);
      }
    } else if (!it.materialIcon.empty()) {
      ldock::ui::drawMaterialSymbol(cr, it.materialIcon, 18.0, fg, iconCenterX,
                         iconCenterY);
    }

    double textX = it.rect.x + 10.0 + 18.0 + 8.0;
    double textW = std::max(10.0, it.rect.x + it.rect.w - 10.0 - textX);
    drawText(cr, it.label, theme.fontMain, theme.fontSmall, fg, textX,
             it.rect.y, textW, it.rect.h, TextAlign::Left);
  }

  cairo_restore(cr);

  if (useGroup) {
    cairo_pop_group_to_source(cr);
    cairo_paint_with_alpha(cr, alpha);
  }
}

void ContextMenu::handleMotion(double x, double y) {
  int nextHover = -1;
  for (size_t i = 0; i < items_.size(); ++i) {
    if (items_[i].kind == ItemKind::Action && items_[i].rect.contains(x, y)) {
      nextHover = static_cast<int>(i);
      break;
    }
  }
  if (nextHover != hoveredIdx_) {
    hoveredIdx_ = nextHover;
    wl_.setCursor(nextHover >= 0 ? CursorKind::Pointer : CursorKind::Default);
    surface_.requestFrame();
  }
}

void ContextMenu::handleButton(uint32_t button, bool pressed, double x,
                               double y) {
  handleMotion(x, y);
  if (button != BTN_LEFT)
    return;
  if (pressed) {
    pressedIdx_ = hoveredIdx_;
    surface_.requestFrame();
    return;
  }
  int idx = pressedIdx_;
  pressedIdx_ = -1;
  if (idx >= 0 && idx == hoveredIdx_ && idx < static_cast<int>(items_.size())) {
    auto cb = items_[idx].onClick;
    if (cb)
      cb();
  } else {
    surface_.requestFrame();
  }
}

void ContextMenu::launchFolderPicker() {
  if (pickerPipeFd_ >= 0)
    return;
  int pfd[2];
  if (pipe2(pfd, O_NONBLOCK | O_CLOEXEC) != 0)
    return;

  pid_t pid = fork();
  if (pid == 0) {
    dup2(pfd[1], STDOUT_FILENO);
    close(pfd[0]);
    close(pfd[1]);
    execl("/bin/sh", "sh", "-c",
          "if command -v zenity >/dev/null 2>&1; then exec zenity "
          "--file-selection --directory --title='Select folder to pin'; "
          "else exec kdialog --getexistingdirectory ~; fi",
          nullptr);
    _exit(127);
  }
  close(pfd[1]);
  if (pid < 0) {
    close(pfd[0]);
    return;
  }
  pickerPipeFd_ = pfd[0];
  pickerPid_ = pid;
  pickerBuf_.clear();
}

void ContextMenu::pollFolderPicker(uint64_t nowMs) {
  if (pickerPipeFd_ < 0)
    return;
  char buf[1024];
  while (true) {
    ssize_t n = read(pickerPipeFd_, buf, sizeof(buf));
    if (n > 0) {
      pickerBuf_.append(buf, n);
    } else if (n == 0) {
      close(pickerPipeFd_);
      pickerPipeFd_ = -1;
      if (pickerPid_ > 0) {
        int st = 0;
        waitpid(pickerPid_, &st, WNOHANG);
        pickerPid_ = -1;
      }
      while (!pickerBuf_.empty() &&
             (pickerBuf_.back() == '\n' || pickerBuf_.back() == '\r')) {
        pickerBuf_.pop_back();
      }
      if (!pickerBuf_.empty()) {
        taskbar_.pinFolder(pickerBuf_, -1, nowMs);
        if (onModelChanged)
          onModelChanged();
      }
      pickerBuf_.clear();
      break;
    } else {
      break;
    }
  }
}

} // namespace ldock::ui
