#include "ui/ContextMenu.hpp"

#include <logical-core/Time.hpp>

#include <algorithm>
#include <cmath>
#include <csignal>
#include <fcntl.h>
#include <malloc.h>
#include <sys/wait.h>
#include <unistd.h>

namespace ldock::ui {

ContextMenu::ContextMenu(ltk::wayland::AppLoop &wl,
                         ltk::wayland::ForeignToplevelManager &toplevels,
                         ConfigManager &cfg, IconTheme &icons,
                         DesktopEntries &desktop, TaskbarApps &taskbar,
                         HyprlandClient &hypr)
    : wl_(wl), toplevels_(toplevels), cfg_(cfg), icons_(icons),
      desktop_(desktop), taskbar_(taskbar), hypr_(hypr), surface_(wl),
      host_(wl, surface_, cfg.theme()) {
  surface_.onConfigured = [this](int, int) {
    if (show_ && !host_.isPopupClosing() && surface_.wlSurface()) {
      wl_.addDismissableSurface(surface_.wlSurface(),
                                [this]() { close(lcore::steadyNowMs()); });
    }
    host_.requestRedraw();
  };
  surface_.onClosed = [this]() {
    show_ = false;
    visible_ = false;
    host_.resetPopupAnimation();
    if (onVisibilityChanged)
      onVisibilityChanged();
  };
  host_.setBuild([this](ltk::UiContext &ui) { buildUi(ui); });
}

ContextMenu::~ContextMenu() {
  surface_.onConfigured = nullptr;
  surface_.onClosed = nullptr;
  closeSurface();
  closePickerPipe();
  if (pickerPid_ > 0) {
    int st = 0;
    waitpid(pickerPid_, &st, WNOHANG);
    pickerPid_ = -1;
  }
}

void ContextMenu::open(zwlr_layer_surface_v1 *parentDockLayer, int anchorLocalX,
                       int anchorLocalY, ContextTargetKind kind,
                       const TaskbarAppEntry &entry, uint64_t nowMs) {
  if (!parentDockLayer)
    return;
  parentDockLayer_ = parentDockLayer;
  anchorLocalX_ = anchorLocalX;
  anchorLocalY_ = anchorLocalY;
  targetKind_ = kind;
  entry_ = entry;
  desktopEntry_ = (kind == ContextTargetKind::App)
                      ? desktop_.heuristicLookup(entry.appId)
                      : nullptr;

  host_.setTheme(cfg_.theme());
  rebuildItems();
  show_ = true;
  openSurface(nowMs);
  if (onVisibilityChanged)
    onVisibilityChanged();
}

void ContextMenu::close(uint64_t /*nowMs*/) {
  if (!show_)
    return;
  show_ = false;
  if (surface_.wlSurface())
    wl_.removeDismissableSurface(surface_.wlSurface());
  if (surface_.clearInputRegion())
    surface_.commit();
  if (!surface_.isConfigured() || ltk::snapAnimations()) {
    closeSurface();
    return;
  }
  if (onVisibilityChanged)
    onVisibilityChanged();
  host_.closeToPivot([this]() { closeSurface(); });
}

void ContextMenu::hideImmediate() {
  show_ = false;
  host_.resetPopupAnimation();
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
            uint64_t now = lcore::steadyNowMs();
            cfg_.mutableConfig().searchStyle = val;
            cfg_.scheduleSave(now);
            if (onModelChanged)
              onModelChanged();
            close(now);
          },
          false, sel, "", 32.0);
    }
  };

  if (targetKind_ == ContextTargetKind::Apps) {
    addAction("Overview", "apps", [this]() {
      DesktopEntries::execDetached(
          {"qs", "-c", "ii", "ipc", "call", "search", "appsToggle"});
      close(lcore::steadyNowMs());
    });
    addAction("Pin folder...", "create_new_folder", [this]() {
      close(lcore::steadyNowMs());
      launchFolderPicker();
    });
    bool sq = cfg_.config().squircleTiles;
    addAction(
        "Squircle icons", sq ? "check_box" : "check_box_outline_blank",
        [this]() {
          uint64_t now = lcore::steadyNowMs();
          cfg_.mutableConfig().squircleTiles = !cfg_.config().squircleTiles;
          cfg_.scheduleSave(now);
          if (onModelChanged)
            onModelChanged();
          close(now);
        },
        false, sq);
    addSeparator();
    addSearchStyleSwitcher();
    addSeparator();
    addAction("Dock Settings...", "settings", [this]() {
      DesktopEntries::execDetached(
          {"logical-settings", "--app", "logical-dock"});
      close(lcore::steadyNowMs());
    });
  } else if (targetKind_ == ContextTargetKind::Search) {
    addSearchStyleSwitcher();
    addSeparator();
    addAction("Open search", "search", [this]() {
      DesktopEntries::execDetached(
          {"qs", "-c", "ii", "ipc", "call", "search", "toggle"});
      close(lcore::steadyNowMs());
    });
  } else if (targetKind_ == ContextTargetKind::Folder) {
    std::string fPath = TaskbarApps::folderPathForId(entry_.appId);
    std::string fId = entry_.appId;
    addAction("Browse folder", "folder_open", [this, fId]() {
      close(lcore::steadyNowMs());
      if (onBrowseFolderRequested)
        onBrowseFolderRequested(fId);
    });
    addAction("Open in file manager", "open_in_new", [this, fPath]() {
      if (!fPath.empty())
        DesktopEntries::execDetached({"xdg-open", fPath});
      close(lcore::steadyNowMs());
    });
    addAction("Pin another folder...", "create_new_folder", [this]() {
      close(lcore::steadyNowMs());
      launchFolderPicker();
    });
    addSeparator();
    addAction("Unpin from dock", "keep_off", [this, fId]() {
      uint64_t now = lcore::steadyNowMs();
      taskbar_.unpinApp(fId, now);
      if (onModelChanged)
        onModelChanged();
      close(now);
    });
  } else {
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
              close(lcore::steadyNowMs());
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
      close(lcore::steadyNowMs());
    });

    if (!entry_.toplevels.empty()) {
      std::string closeLabel =
          entry_.toplevels.size() > 1 ? "Close all windows" : "Close window";
      addAction(closeLabel, "close", [this]() {
        for (const auto &tl : entry_.toplevels) {
          if (tl)
            toplevels_.close(tl->id);
        }
        close(lcore::steadyNowMs());
      });

      addAction(
          "Force kill", "cancel",
          [this]() {
            hypr_.refreshState();
            auto addrs = hypr_.addressesForApp(entry_.appId);
            for (const auto &addr : addrs)
              hypr_.dispatch("closewindow address:" + addr);
            auto pids = hypr_.pidsForApp(entry_.appId);
            for (int pid : pids) {
              if (pid > 0)
                kill(pid, SIGKILL);
            }
            close(lcore::steadyNowMs());
          },
          true);
    }

    addSeparator();
    bool pinned = taskbar_.isPinned(entry_.appId);
    addAction(pinned ? "Unpin from taskbar" : "Pin to taskbar",
              pinned ? "keep_off" : "keep", [this]() {
                uint64_t now = lcore::steadyNowMs();
                taskbar_.togglePin(entry_.appId, now);
                if (onModelChanged)
                  onModelChanged();
                close(now);
              });
  }

  ltk::Painter meas = ltk::Painter::createOffscreen(1, 1);
  double maxTextW = 140.0;
  for (const auto &it : items_) {
    if (it.kind == ItemKind::Separator)
      continue;
    ltk::TextStyle ts;
    ts.family = theme.fontMain;
    ts.sizePx = (it.kind == ItemKind::SectionLabel) ? theme.fontSmaller
                                                    : theme.fontSmall;
    ts.weight = (it.kind == ItemKind::SectionLabel) ? 500 : 450;
    Vec2 ext = meas.measureText(it.label, ts);
    double rowW = (it.kind == ItemKind::SectionLabel)
                      ? (ext.x + 20.0)
                      : (10.0 + 18.0 + 8.0 + ext.x + 12.0);
    maxTextW = std::max(maxTextW, rowW);
  }

  double innerW = std::max(200.0, std::ceil(maxTextW));
  menuW_ = innerW + pad * 2.0;

  double totalH = pad;
  constexpr double kSpacing = 2.0;
  for (size_t i = 0; i < items_.size(); ++i) {
    if (i > 0)
      totalH += kSpacing;
    totalH += items_[i].height;
  }
  totalH += pad;
  menuH_ = totalH;
}

void ContextMenu::buildUi(ltk::UiContext &ui) {
  if (!visible_ && !show_ && !host_.isPopupClosing())
    return;

  const auto &theme = ui.theme();
  const double pad = 6.0;
  const double elev = DockMetrics::kElevationMargin;

  ui.box({.width = ltk::SizeSpec::Fill(),
          .height = ltk::SizeSpec::Fill(),
          .padding = ltk::Insets::all(elev),
          .align = ltk::Align::Center,
          .justify = ltk::Justify::End},
         [&]() {
           ui.column({.id = "ctx_card",
                      .width = ltk::SizeSpec::Fixed(menuW_),
                      .padding = ltk::Insets::all(pad),
                      .gap = 2.0,
                      .radius = ltk::CornerRadii::all(DockMetrics::kWindowRounding),
                      .bg = theme.layer0,
                      .border = {1.0, theme.layer0Border},
                      .shadow = {7.0, 2.0, theme.shadowSoft},
                      .opacity = 1.0,
                      .clip = true},
                     [&]() {
                       for (size_t i = 0; i < items_.size(); ++i) {
                         const auto &it = items_[i];
                         auto idGuard = ui.idScope(static_cast<int>(i));
                         if (it.kind == ItemKind::Separator) {
                           ui.divider({.thickness = 1.0,
                                       .margin = ltk::Insets::xy(4.0, 2.0),
                                       .color = Color::transparentize(
                                           theme.subtext, 0.75)});
                           continue;
                         }
                         if (it.kind == ItemKind::SectionLabel) {
                           ui.box({.width = ltk::SizeSpec::Fill(),
                                   .height = ltk::SizeSpec::Fixed(it.height),
                                   .padding = ltk::Insets::xy(10.0, 0.0),
                                   .justify = ltk::Justify::Center},
                                  [&]() {
                                    ui.text(it.label,
                                            {.sizePx = theme.fontSmaller,
                                             .weight = 500,
                                             .family = theme.fontMain,
                                             .color = theme.subtext,
                                             .ellipsize = true});
                                  });
                           continue;
                         }

                         bool &hov = ui.state<bool>("hov", false);
                         bool &prs = ui.state<bool>("prs", false);
                         Color targetBg =
                             prs ? Color::transparentize(theme.onLayer0, 0.86)
                                 : (hov ? Color::transparentize(theme.onLayer0,
                                                                0.92)
                                        : Color::transparent());
                         Color rowBg = ui.animateColor("bg", targetBg);
                         Color fg = it.destructive
                                        ? theme.error
                                        : (it.activeHighlight ? theme.primary
                                                              : theme.onLayer0);

                         ltk::InteractOpts interact;
                         interact.enabled = true;
                         interact.cursor = ltk::Cursor::Pointer;
                         interact.onHover = [&hov](bool h) { hov = h; };
                         interact.onPress = [&prs](bool p) { prs = p; };
                         interact.onClick = [this, i]() {
                           if (i < items_.size() && items_[i].onClick)
                             items_[i].onClick();
                         };

                         ui.row({.id = "row",
                                 .width = ltk::SizeSpec::Fill(),
                                 .height = ltk::SizeSpec::Fixed(it.height),
                                 .padding = ltk::Insets::xy(10.0, 0.0),
                                 .gap = 8.0,
                                 .align = ltk::Align::Center,
                                 .radius = ltk::CornerRadii::all(
                                     DockMetrics::kWindowRounding - pad),
                                 .bg = rowBg,
                                 .interact = std::move(interact)},
                                [&]() {
                                  if (!it.appIconName.empty()) {
                                    ltk::Image img =
                                        icons_.getIcon(it.appIconName, 18);
                                    if (img) {
                                      ui.image(img, 18.0, 18.0,
                                               ltk::ImageFit::Contain);
                                    } else {
                                      ui.icon("play_arrow",
                                              {.sizePx = 18.0,
                                               .color = fg,
                                               .family = theme.fontIcon});
                                    }
                                  } else if (!it.materialIcon.empty()) {
                                    ui.icon(it.materialIcon,
                                            {.sizePx = 18.0,
                                             .color = fg,
                                             .family = theme.fontIcon});
                                  }
                                  ui.text(it.label,
                                          {.sizePx = theme.fontSmall,
                                           .weight = 450,
                                           .family = theme.fontMain,
                                           .color = fg,
                                           .ellipsize = true},
                                          ltk::SizeSpec::Weight(1.0));
                                });
                       }
                     });
         });
}

void ContextMenu::openSurface(uint64_t /*nowMs*/) {
  const double elev = DockMetrics::kElevationMargin;
  int surfW = static_cast<int>(std::ceil(menuW_ + elev * 2.0));
  int surfH = static_cast<int>(std::ceil(menuH_ + elev * 2.0));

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
  pcfg.inputRect = {static_cast<int>(elev), static_cast<int>(elev),
                    static_cast<int>(std::ceil(menuW_)),
                    static_cast<int>(std::ceil(menuH_))};

  if (!surface_.isCreated()) {
    surface_.create(pcfg);
  } else if (!surface_.reposition(pcfg)) {
    closeSurface();
    surface_.create(pcfg);
  }

  host_.openFromPivot({surfW * 0.5, surfH - elev});
  if (surface_.isConfigured() && surface_.wlSurface()) {
    wl_.addDismissableSurface(surface_.wlSurface(),
                              [this]() { close(lcore::steadyNowMs()); });
  }
  visible_ = true;
  host_.requestRedraw();
}

void ContextMenu::closeSurface() {
  if (surface_.wlSurface())
    wl_.removeDismissableSurface(surface_.wlSurface());
  bool wasCreated = surface_.isCreated();
  if (wasCreated) {
    surface_.destroy();
    malloc_trim(0);
  }
  visible_ = false;
  if (onVisibilityChanged)
    onVisibilityChanged();
}

void ContextMenu::tick(uint64_t nowMs) { pollFolderPicker(nowMs); }

uint64_t ContextMenu::nextWakeupMs(uint64_t /*nowMs*/) const {
  return UINT64_MAX;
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
  pickerWatch_ = wl_.watchFd(pickerPipeFd_, POLLIN | POLLHUP,
                             [this](int, short) {
                               pollFolderPicker(lcore::steadyNowMs());
                             });
}

void ContextMenu::closePickerPipe() {
  if (pickerWatch_ != 0) {
    wl_.unwatchFd(pickerWatch_);
    pickerWatch_ = 0;
  }
  if (pickerPipeFd_ >= 0) {
    close(pickerPipeFd_);
    pickerPipeFd_ = -1;
  }
}

void ContextMenu::pollFolderPicker(uint64_t nowMs) {
  if (pickerPipeFd_ < 0)
    return;
  char buf[1024];
  while (true) {
    ssize_t n = read(pickerPipeFd_, buf, sizeof(buf));
    if (n > 0) {
      pickerBuf_.append(buf, static_cast<size_t>(n));
    } else if (n == 0) {
      closePickerPipe();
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
