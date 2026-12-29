#include "core/ConfigManager.hpp"
#include "services/DesktopEntries.hpp"
#include "services/HyprlandClient.hpp"
#include "services/IconTheme.hpp"
#include "services/ProgressTracker.hpp"
#include "services/TaskbarApps.hpp"
#include "ui/CairoHelpers.hpp"
#include "ui/DockWindow.hpp"
#include "wayland/WaylandApp.hpp"

#include <algorithm>
#include <climits>
#include <csignal>
#include <glib.h>
#include <iostream>
#include <malloc.h>
#include <memory>
#include <poll.h>
#include <utility>
#include <vector>

namespace {
volatile sig_atomic_t gRunning = 1;

void onSignal(int) { gRunning = 0; }
} // namespace

int main() {
  mallopt(M_MMAP_THRESHOLD, 65536);
  mallopt(M_TRIM_THRESHOLD, 131072);

  struct sigaction sa {};
  sa.sa_handler = onSignal;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = 0; // Interrupt poll() cleanly without SA_RESTART
  sigaction(SIGINT, &sa, nullptr);
  sigaction(SIGTERM, &sa, nullptr);
  std::signal(SIGPIPE, SIG_IGN);

  GMainContext *gctx = g_main_context_default();
  g_main_context_acquire(gctx);

  ldock::ConfigManager cfg;
  cfg.init();

  ldock::DesktopEntries desktop;
  ldock::IconTheme icons;
  ldock::TaskbarApps taskbar(cfg, icons);

  ldock::HyprlandClient hypr;
  hypr.init();

  ldock::ProgressTracker progress;
  progress.start();

  ldock::WaylandApp wl;
  if (!wl.init()) {
    std::cerr << "Failed to initialize Wayland client\n";
    g_main_context_release(gctx);
    return 1;
  }
  wl.roundtrip();

  std::vector<std::unique_ptr<ldock::ui::DockWindow>> docks;

  auto syncOutputs = [&]() {
    const auto &outs = wl.outputs();
    // Remove docks whose output vanished
    for (auto it = docks.begin(); it != docks.end();) {
      bool found = false;
      for (const auto &o : outs) {
        if (o->output == (*it)->wlOutput()) {
          found = true;
          break;
        }
      }
      if (!found)
        it = docks.erase(it);
      else
        ++it;
    }
    // Add docks for new outputs
    for (const auto &o : outs) {
      bool exists = false;
      for (const auto &d : docks) {
        if (d->wlOutput() == o->output) {
          exists = true;
          break;
        }
      }
      if (!exists) {
        docks.push_back(std::make_unique<ldock::ui::DockWindow>(
            wl, cfg, icons, desktop, taskbar, hypr, progress, o.get()));
      }
    }
  };

  auto rebuildAll = [&]() {
    uint64_t now = ldock::WaylandApp::nowMs();
    taskbar.rebuild(wl.toplevels(), now);
    for (auto &d : docks) {
      d->onModelUpdated(now);
    }
  };

  wl.onOutputsChanged = [&]() {
    syncOutputs();
    rebuildAll();
  };
  wl.onToplevelsChanged = [&]() { rebuildAll(); };
  wl.onToplevelTitleChanged =
      [&](const std::shared_ptr<ldock::ToplevelInfo> &tl) {
        for (auto &d : docks) {
          d->onToplevelTitleChanged(tl);
        }
      };
  wl.onCaptureReady = [&](uint64_t) {
    for (auto &d : docks) {
      if (d->previewPopup().isVisible()) {
        d->previewPopup().requestRedraw();
      }
    }
  };
  hypr.onStateChanged = [&]() {
    uint64_t now = ldock::WaylandApp::nowMs();
    for (auto &d : docks)
      d->tick(now);
  };
  progress.onProgressChanged = [&]() {
    uint64_t now = ldock::WaylandApp::nowMs();
    for (auto &d : docks)
      d->onProgressUpdated(now);
  };
  cfg.onConfigChanged = [&]() {
    uint64_t now = ldock::WaylandApp::nowMs();
    taskbar.rebuild(wl.toplevels(), now);
    for (auto &d : docks) {
      d->onConfigOrThemeChanged(now);
      d->onModelUpdated(now);
    }
  };
  cfg.onThemeChanged = [&]() {
    icons.clearSurfaceCaches();
    desktop.clearIconCache();
    ldock::ui::clearCairoRenderCaches();
    uint64_t now = ldock::WaylandApp::nowMs();
    for (auto &d : docks) {
      d->folderPopup().invalidateChromeCache();
      d->onConfigOrThemeChanged(now);
      d->requestRedraw();
    }
  };

  syncOutputs();
  rebuildAll();

  std::vector<pollfd> fds;
  fds.reserve(24);
  std::vector<GPollFD> glibFds(8);
  std::vector<std::pair<int, ldock::ui::DockWindow *>> folderWatchFds;
  std::vector<std::pair<int, ldock::ui::DockWindow *>> pickerWatchFds;

  while (gRunning) {
    wl.prepareDispatch();

    fds.clear();
    folderWatchFds.clear();
    pickerWatchFds.clear();

    int wlIdx = -1, cfgIdx = -1, hyprIdx = -1, progIdx = -1, dndIdx = -1,
        thumbIdx = -1;

    if (wl.displayFd() >= 0) {
      wlIdx = static_cast<int>(fds.size());
      fds.push_back({wl.displayFd(), POLLIN, 0});
    }
    if (cfg.inotifyFd() >= 0) {
      cfgIdx = static_cast<int>(fds.size());
      fds.push_back({cfg.inotifyFd(), POLLIN, 0});
    }
    if (hypr.eventFd() >= 0) {
      hyprIdx = static_cast<int>(fds.size());
      fds.push_back({hypr.eventFd(), POLLIN, 0});
    }
    if (progress.inotifyFd() >= 0) {
      progIdx = static_cast<int>(fds.size());
      fds.push_back({progress.inotifyFd(), POLLIN, 0});
    }
    if (wl.dndReadFd() >= 0) {
      dndIdx = static_cast<int>(fds.size());
      fds.push_back({wl.dndReadFd(), POLLIN, 0});
    }
    if (icons.thumbEventFd() >= 0) {
      thumbIdx = static_cast<int>(fds.size());
      fds.push_back({icons.thumbEventFd(), POLLIN, 0});
    }

    bool anyDockVisible = false;
    for (auto &d : docks) {
      if (d->isRevealedOnScreen())
        anyDockVisible = true;
      int ffd = d->folderPopup().inotifyFd();
      if (ffd >= 0) {
        folderWatchFds.push_back({static_cast<int>(fds.size()), d.get()});
        fds.push_back({ffd, POLLIN, 0});
      }
      int pfd = d->contextMenu().pickerFd();
      if (pfd >= 0) {
        pickerWatchFds.push_back({static_cast<int>(fds.size()), d.get()});
        fds.push_back({pfd, POLLIN, 0});
      }
    }

    // Query GLib MainContext (for in-process GDBus progress service)
    gint glibMaxPriority = 0;
    gboolean glibReady = g_main_context_prepare(gctx, &glibMaxPriority);
    gint glibTimeoutMs = -1;
    gint nGlibFds = 0;
    for (;;) {
      nGlibFds = g_main_context_query(gctx, glibMaxPriority, &glibTimeoutMs,
                                      glibFds.data(),
                                      static_cast<gint>(glibFds.size()));
      if (nGlibFds <= static_cast<gint>(glibFds.size()))
        break;
      glibFds.resize(static_cast<size_t>(nGlibFds));
    }
    if (glibReady)
      glibTimeoutMs = 0;

    int glibStartIdx = static_cast<int>(fds.size());
    for (gint i = 0; i < nGlibFds; ++i) {
      fds.push_back({glibFds[i].fd, static_cast<short>(glibFds[i].events), 0});
    }

    // Compute dynamic wakeup timeout (-1 = complete sleep with 0% CPU when
    // idle)
    uint64_t now = ldock::WaylandApp::nowMs();
    uint64_t waitMs = cfg.nextWakeupMs(now);
    waitMs = std::min(
        waitMs, progress.nextWakeupMs(now, wl.toplevels(), anyDockVisible));
    for (const auto &d : docks) {
      waitMs = std::min(waitMs, d->nextWakeupMs(now));
    }
    if (glibTimeoutMs >= 0) {
      waitMs = std::min(waitMs, static_cast<uint64_t>(glibTimeoutMs));
    }

    int pollTimeout = (waitMs == UINT64_MAX)
                          ? -1
                          : static_cast<int>(std::min<uint64_t>(
                                waitMs, static_cast<uint64_t>(INT_MAX)));

    int ret = poll(fds.data(), fds.size(), pollTimeout);
    if (ret < 0) {
      wl_display_cancel_read(wl.display());
      continue;
    }
    if (wlIdx >= 0 && (fds[wlIdx].revents & POLLIN)) {
      wl.dispatchEvents();
    } else {
      wl_display_cancel_read(wl.display());
    }

    for (gint i = 0; i < nGlibFds; ++i) {
      glibFds[i].revents = static_cast<gushort>(fds[glibStartIdx + i].revents);
    }
    if (g_main_context_check(gctx, glibMaxPriority, glibFds.data(), nGlibFds)) {
      g_main_context_dispatch(gctx);
    }

    now = ldock::WaylandApp::nowMs();
    if (ret > 0) {
      if (cfgIdx >= 0 && (fds[cfgIdx].revents & POLLIN))
        cfg.processInotifyEvents();
      if (hyprIdx >= 0 && (fds[hyprIdx].revents & POLLIN))
        hypr.processEvents();
      if (progIdx >= 0 && (fds[progIdx].revents & POLLIN))
        progress.processInotify();
      if (dndIdx >= 0 && (fds[dndIdx].revents & (POLLIN | POLLHUP)))
        wl.processDndPipe();
      if (thumbIdx >= 0 && (fds[thumbIdx].revents & POLLIN)) {
        if (icons.processCompletedThumbnails()) {
          for (auto &d : docks) {
            if (d->folderPopup().isVisible()) {
              d->folderPopup().requestRedraw();
            }
          }
        }
      }
      for (const auto &fw : folderWatchFds) {
        if (fds[fw.first].revents & POLLIN)
          fw.second->folderPopup().processInotify();
      }
      for (const auto &pw : pickerWatchFds) {
        if (fds[pw.first].revents & (POLLIN | POLLHUP)) {
          pw.second->contextMenu().processPickerPipe(now);
        }
      }
    }

    anyDockVisible = false;
    for (const auto &d : docks) {
      if (d->isRevealedOnScreen()) {
        anyDockVisible = true;
        break;
      }
    }

    cfg.tick(now);
    progress.tick(now, wl.toplevels(), hypr, anyDockVisible);
    for (auto &d : docks) {
      d->tick(now);
    }
    wl.flush();
  }

  docks.clear();
  progress.stop();
  wl.shutdown();
  ldock::ui::clearCairoRenderCaches();
  g_main_context_release(gctx);
  return 0;
}
