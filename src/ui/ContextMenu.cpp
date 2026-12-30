#include "ui/ContextMenu.hpp"

#include <logical-core/String.hpp>
#include <logical-core/Time.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <csignal>
#include <poll.h>

namespace ldock::ui {

namespace {
constexpr double kPopupScaleMin = 0.86;
constexpr ltk::SpringSpec kPopupScaleSpring{350.0, 0.94, 0.005, 0.02};
constexpr ltk::SpringSpec kPopupAlphaSpring{420.0, 1.0, 0.005, 0.02};
} // namespace

ContextMenu::ContextMenu(ltk::wayland::AppLoop &wl,
                         ltk::wayland::ForeignToplevelManager &toplevels,
                         ConfigManager &cfg, IconTheme &icons,
                         DesktopEntries &desktop, TaskbarApps &taskbar,
                         HyprlandClient &hypr)
    : wl_(wl), toplevels_(toplevels), cfg_(cfg), icons_(icons),
      desktop_(desktop), taskbar_(taskbar), hypr_(hypr), surface_(wl),
      host_(wl, surface_, cfg.theme()) {
  int wakeFd = pickerRunner_.wakeupFd();
  if (wakeFd >= 0) {
    pickerWatch_ = wl_.watchFd(wakeFd, POLLIN, [this](int, short) {
      pickerRunner_.processCompleted();
    });
  }

  surface_.onConfigured = [this](int, int) {
    if (show_ && !closing_ && surface_.wlSurface()) {
      wl_.addDismissableSurface(surface_.wlSurface(),
                                [this]() { close(lcore::steadyNowMs()); });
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
    transitionSnapshot_ = {};
    revealProgress_.setImmediate(0.0);
    revealAlpha_.setImmediate(0.0);
    if (onVisibilityChanged)
      onVisibilityChanged();
  };
  host_.onBeforePointerMotion = [this](double, double) { return closing_; };
  host_.onBeforePointerButton =
      [this](const ltk::wayland::PointerButtonEvent &) { return closing_; };
  host_.setBuild([this](ltk::UiContext &ui) { buildUi(ui); });
}

ContextMenu::~ContextMenu() {
  surface_.onConfigured = nullptr;
  surface_.onClosed = nullptr;
  closeSurface();
  if (pickerWatch_ != 0) {
    wl_.unwatchFd(pickerWatch_);
    pickerWatch_ = 0;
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
  transitionSnapshot_ = {};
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
  revealPendingStart_ = false;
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

void ContextMenu::hideImmediate() {
  show_ = false;
  closing_ = false;
  revealProgress_.setImmediate(0.0);
  revealAlpha_.setImmediate(0.0);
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
      DesktopEntries::execDetached({"logical-launcher", "--apps"});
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
      DesktopEntries::execDetached({"logical-launcher"});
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
      } else if (!entry_.appId.empty() && entry_.appId.front() != '-' &&
                 entry_.appId.front() != '.' &&
                 entry_.appId.find('/') == std::string::npos) {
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
            for (const auto &addr : addrs) {
              if (addr.size() > 2 && addr.rfind("0x", 0) == 0 &&
                  std::all_of(addr.begin() + 2, addr.end(), [](unsigned char c) {
                    return std::isxdigit(c) != 0;
                  })) {
                hypr_.dispatch("closewindow address:" + addr);
              }
            }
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

void ContextMenu::buildCard(ltk::UiContext &ui, bool interactive) {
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
                         interact.enabled = interactive && show_ && !closing_;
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

void ContextMenu::buildUi(ltk::UiContext &ui) {
  if (!visible_ && !show_ && !closing_)
    return;

  double rev = std::clamp(revealProgress_.value(), 0.0, 1.0);
  double alpha = std::clamp(revealAlpha_.value(), 0.0, 1.0);
  if (alpha <= 0.002)
    return;

  const bool inTransition = closing_ || revealProgress_.running() ||
                            revealAlpha_.running() || rev < 0.999 ||
                            alpha < 0.999;
  if (!inTransition) {
    transitionSnapshot_ = {};
    buildCard(ui, /*interactive=*/true);
    return;
  }

  int vpW = static_cast<int>(std::round(ui.viewportWidth()));
  int vpH = static_cast<int>(std::round(ui.viewportHeight()));
  if (vpW <= 0 || vpH <= 0)
    return;
  double surfScale = std::max(0.25, surface_.scaleFactor());
  if (!transitionSnapshot_.valid() || snapshotW_ != vpW || snapshotH_ != vpH ||
      std::abs(snapshotScale_ - surfScale) > 1e-4) {
    ltk::Painter off = ltk::Painter::createOffscreen(vpW, vpH, surfScale);
    ltk::UiContext snapUi;
    snapUi.beginFrame(static_cast<double>(vpW), static_cast<double>(vpH),
                      ui.nowMs(), ui.theme());
    buildCard(snapUi, /*interactive=*/false);
    snapUi.endFrame(off);
    transitionSnapshot_ = off.snapshotImage();
    snapshotW_ = vpW;
    snapshotH_ = vpH;
    snapshotScale_ = surfScale;
  }

  const double elev = DockMetrics::kElevationMargin;
  const double cardX = (ui.viewportWidth() - menuW_) * 0.5;
  const double cardY = ui.viewportHeight() - elev - menuH_;
  double px = cardX + menuW_ * 0.5;
  double py = cardY + menuH_;
  if (surface_.hasPopupPosition()) {
    px = std::clamp(static_cast<double>(anchorLocalX_ - surface_.popupX()),
                    cardX, cardX + menuW_);
    py = (surface_.popupY() >= anchorLocalY_) ? cardY : (cardY + menuH_);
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
      "ctx_transition");
}

void ContextMenu::openSurface(uint64_t nowMs) {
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
    wl_.addDismissableSurface(surface_.wlSurface(),
                              [this]() { close(lcore::steadyNowMs()); });
  }
  visible_ = true;
  host_.requestRedraw();
}

void ContextMenu::closeSurface() {
  if (surface_.wlSurface())
    wl_.removeDismissableSurface(surface_.wlSurface());
  if (surface_.isCreated())
    surface_.destroy();
  visible_ = false;
  closing_ = false;
  revealPendingStart_ = false;
  transitionSnapshot_ = {};
  revealProgress_.setImmediate(0.0);
  revealAlpha_.setImmediate(0.0);
  if (onVisibilityChanged)
    onVisibilityChanged();
}

void ContextMenu::tick(uint64_t nowMs) {
  if (!visible_ && !show_ && !closing_)
    return;
  double nowF = lcore::steadyNowMsF();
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
  if ((rAnim || aAnim || settled) && surface_.isCreated())
    host_.requestRedraw();
}

uint64_t ContextMenu::nextWakeupMs(uint64_t nowMs) const {
  if (!visible_ && !show_ && !closing_)
    return UINT64_MAX;
  if (closing_ && surface_.isFramePending() && surface_.frameSentMs() > 0) {
    uint64_t deadline = surface_.frameSentMs() + 120;
    return nowMs >= deadline ? 16 : (deadline - nowMs);
  }
  if ((revealProgress_.running() || revealAlpha_.running()) &&
      surface_.isConfigured() && !surface_.isFramePending()) {
    return 16;
  }
  return UINT64_MAX;
}

void ContextMenu::launchFolderPicker() {
  if (pickerRunning_)
    return;
  pickerRunning_ = true;
  pickerRunner_.runShellAsync(
      "if command -v zenity >/dev/null 2>&1; then exec zenity "
      "--file-selection --directory --title='Select folder to pin'; "
      "else exec kdialog --getexistingdirectory ~; fi",
      [this](int exitCode, std::string output) {
        pickerRunning_ = false;
        if (exitCode != 0)
          return;
        std::string picked = lcore::trimCopy(output);
        if (!picked.empty()) {
          taskbar_.pinFolder(picked, -1, lcore::steadyNowMs());
          if (onModelChanged)
            onModelChanged();
        }
      });
}

} // namespace ldock::ui
