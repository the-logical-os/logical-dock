#include "core/ConfigManager.hpp"
#include "services/DesktopEntries.hpp"
#include "services/HyprlandClient.hpp"
#include "services/IconTheme.hpp"
#include "services/ProgressTracker.hpp"
#include "services/TaskbarApps.hpp"
#include "ui/DockWindow.hpp"

#include <logical-core/IpcServer.hpp>
#include <logical-core/Time.hpp>
#include <logical-toolkit/Toolkit.hpp>

#include <algorithm>
#include <cstring>
#include <glib.h>
#include <iostream>
#include <malloc.h>
#include <memory>
#include <unordered_map>
#include <vector>

namespace {

struct GlibPollBridge {
  GMainContext *ctx = nullptr;
  std::vector<GPollFD> fds;
  gint maxPriority = 0;
  gint timeoutMs = -1;
  gint nFds = 0;
  bool prepared = false;

  explicit GlibPollBridge(GMainContext *c) : ctx(c), fds(8) {}

  void ensurePrepared() {
    if (prepared || !ctx)
      return;
    gboolean ready = g_main_context_prepare(ctx, &maxPriority);
    for (;;) {
      nFds = g_main_context_query(ctx, maxPriority, &timeoutMs, fds.data(),
                                  static_cast<gint>(fds.size()));
      if (nFds <= static_cast<gint>(fds.size()))
        break;
      fds.resize(static_cast<size_t>(nFds));
    }
    if (ready)
      timeoutMs = 0;
    prepared = true;
  }

  void append(std::vector<pollfd> &out) {
    ensurePrepared();
    for (gint i = 0; i < nFds; ++i)
      out.push_back({fds[i].fd, static_cast<short>(fds[i].events), 0});
  }

  void ready(const std::vector<pollfd> &in, size_t start, size_t end) {
    if (!ctx || !prepared)
      return;
    const gint count = std::min<gint>(nFds, static_cast<gint>(end - start));
    for (gint i = 0; i < count; ++i)
      fds[i].revents = static_cast<gushort>(in[start + i].revents);
    if (g_main_context_check(ctx, maxPriority, fds.data(), count))
      g_main_context_dispatch(ctx);
    prepared = false;
  }

  uint64_t nextWakeupMs() {
    ensurePrepared();
    return timeoutMs >= 0 ? static_cast<uint64_t>(timeoutMs) : UINT64_MAX;
  }
};

} // namespace

int main(int argc, char **argv) {
  std::string ipcCmd;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--ipc") == 0 && i + 1 < argc) {
      ipcCmd = argv[++i];
    } else if (std::strcmp(argv[i], "--quit") == 0) {
      ipcCmd = "quit";
    } else if (std::strcmp(argv[i], "--help") == 0 ||
               std::strcmp(argv[i], "-h") == 0) {
      std::cout << "Usage: logical-dock [OPTIONS]\n"
                << "  (no args)        Start bottom dock daemon\n"
                << "  --ipc <cmd>      Send IPC command (reload, quit,\n"
                << "                   pin toggle|on|off)\n"
                << "  --quit           Stop running logical-dock instance\n";
      return 0;
    }
  }

  if (!ipcCmd.empty()) {
    return lcore::IpcServer::sendCommand("logical-dock", ipcCmd) ? 0 : 1;
  }

  mallopt(M_MMAP_THRESHOLD, 65536);
  mallopt(M_TRIM_THRESHOLD, 131072);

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

  ltk::wayland::AppLoop app;
  if (!app.init(/*requireLayerShell=*/true)) {
    std::cerr << "Failed to initialize Wayland client\n";
    progress.stop();
    g_main_context_release(gctx);
    return 1;
  }
  app.enableSignalShutdown();
  app.roundtrip();

  ltk::wayland::ForeignToplevelManager toplevelMgr(app);
  toplevelMgr.init();

  lcore::IpcServer ipc("logical-dock");
  ipc.start();

  std::vector<std::shared_ptr<ldock::ToplevelInfo>> cachedToplevels;
  std::unordered_map<uint64_t, std::shared_ptr<ldock::ToplevelInfo>>
      toplevelMap;

  auto syncToplevelCache = [&]() {
    std::unordered_map<uint64_t, std::shared_ptr<ldock::ToplevelInfo>> nextMap;
    cachedToplevels.clear();
    for (const auto &ft : toplevelMgr.toplevels()) {
      std::shared_ptr<ldock::ToplevelInfo> info;
      if (auto it = toplevelMap.find(ft.id); it != toplevelMap.end()) {
        info = it->second;
      } else {
        info = std::make_shared<ldock::ToplevelInfo>();
        info->id = ft.id;
      }
      if (info->title != ft.title) {
        info->title = ft.title;
        info->hasCachedTitleProgress = false;
      }
      info->appId = ft.appId;
      info->activated = ft.activated;
      info->minimized = ft.minimized;
      info->maximized = ft.maximized;
      info->fullscreen = ft.fullscreen;
      info->outputs = ft.outputs;
      nextMap[ft.id] = info;
      cachedToplevels.push_back(std::move(info));
    }
    toplevelMap.swap(nextMap);
  };

  std::vector<std::unique_ptr<ldock::ui::DockWindow>> docks;

  auto rebuildAll = [&]() {
    syncToplevelCache();
    uint64_t now = lcore::steadyNowMs();
    taskbar.rebuild(cachedToplevels, now);
    for (auto &d : docks)
      d->onModelUpdated(now);
  };

  auto addDockForOutput = [&](ltk::wayland::OutputInfo *out) {
    if (!out)
      return;
    for (const auto &d : docks) {
      if (d->wlOutput() == out->output)
        return;
    }
    auto dock = std::make_unique<ldock::ui::DockWindow>(
        app, toplevelMgr, cfg, icons, desktop, taskbar, hypr, progress, out);
    dock->onRequestModelRebuild = rebuildAll;
    docks.push_back(std::move(dock));
  };

  auto syncOutputs = [&]() {
    const auto &outs = app.outputs();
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
    for (const auto &o : outs)
      addDockForOutput(o.get());
  };

  app.onOutputAdded = [&](ltk::wayland::OutputInfo *out) {
    addDockForOutput(out);
    rebuildAll();
  };
  app.onOutputRemoved = [&](const std::string &name) {
    docks.erase(std::remove_if(docks.begin(), docks.end(),
                               [&](const auto &d) {
                                 return d->outputName() == name;
                               }),
                docks.end());
    rebuildAll();
  };
  toplevelMgr.onToplevelsChanged = [&]() { rebuildAll(); };
  toplevelMgr.onTitleChanged =
      [&](const ltk::wayland::ForeignToplevelInfo &ft) {
        auto it = toplevelMap.find(ft.id);
        if (it == toplevelMap.end())
          return;
        auto tl = it->second;
        if (tl->title != ft.title) {
          tl->title = ft.title;
          tl->hasCachedTitleProgress = false;
        }
        for (auto &d : docks)
          d->onToplevelTitleChanged(tl);
      };
  toplevelMgr.onCaptureReady = [&](uint64_t tid) {
    for (auto &d : docks)
      d->previewPopup().onCaptureReady(tid);
  };
  hypr.onStateChanged = [&]() {
    uint64_t now = lcore::steadyNowMs();
    for (auto &d : docks)
      d->tick(now);
  };
  progress.onProgressChanged = [&]() {
    uint64_t now = lcore::steadyNowMs();
    for (auto &d : docks)
      d->onProgressUpdated(now);
  };
  cfg.onConfigChanged = [&]() {
    uint64_t now = lcore::steadyNowMs();
    taskbar.rebuild(cachedToplevels, now);
    for (auto &d : docks) {
      d->onConfigOrThemeChanged(now);
      d->onModelUpdated(now);
    }
  };
  cfg.onThemeChanged = [&]() {
    icons.clearSurfaceCaches();
    desktop.clearIconCache();
    ltk::Painter::clearCaches();
    uint64_t now = lcore::steadyNowMs();
    for (auto &d : docks) {
      d->onConfigOrThemeChanged(now);
      d->requestRedraw();
    }
  };

  ipc.onCommand = [&](const std::string &cmd) {
    if (cmd == "quit") {
      app.quit(0);
    } else if (cmd == "reload") {
      cfg.reloadConfig();
      cfg.reloadTheme();
      icons.reloadTheme();
      desktop.reload();
      ltk::Painter::clearCaches();
      uint64_t now = lcore::steadyNowMs();
      taskbar.rebuild(cachedToplevels, now);
      for (auto &d : docks) {
        d->onConfigOrThemeChanged(now);
        d->onModelUpdated(now);
      }
    } else if (cmd == "pin toggle") {
      for (auto &d : docks)
        d->togglePinned();
    } else if (cmd == "pin on") {
      for (auto &d : docks)
        d->setPinned(true);
    } else if (cmd == "pin off") {
      for (auto &d : docks)
        d->setPinned(false);
    }
  };

  syncOutputs();
  rebuildAll();

  if (cfg.inotifyFd() >= 0)
    app.watchFd(cfg.inotifyFd(), POLLIN,
                [&](int, short) { cfg.processInotifyEvents(); });
  int hyprWatch = 0;
  if (hypr.eventFd() >= 0) {
    hyprWatch = app.watchFd(hypr.eventFd(), POLLIN | POLLHUP,
                            [&](int, short) {
                              hypr.processEvents();
                              if (hypr.eventFd() < 0 && hyprWatch != 0) {
                                app.unwatchFd(hyprWatch);
                                hyprWatch = 0;
                              }
                            });
  }
  if (progress.inotifyFd() >= 0)
    app.watchFd(progress.inotifyFd(), POLLIN,
                [&](int, short) { progress.processInotify(); });
  if (icons.thumbEventFd() >= 0) {
    app.watchFd(icons.thumbEventFd(), POLLIN, [&](int, short) {
      if (icons.processCompletedThumbnails()) {
        for (auto &d : docks) {
          if (d->folderPopup().isVisible())
            d->folderPopup().requestRedraw();
        }
      }
    });
  }

  app.addPollProvider(
      [&](std::vector<pollfd> &fds) { ipc.appendPollFds(fds); },
      [&](const std::vector<pollfd> &fds, size_t start, size_t end) {
        for (size_t i = start; i < end; ++i) {
          if (fds[i].revents != 0) {
            ipc.processEvents();
            break;
          }
        }
      });

  GlibPollBridge glibBridge(gctx);
  app.addPollProvider(
      [&](std::vector<pollfd> &fds) { glibBridge.append(fds); },
      [&](const std::vector<pollfd> &fds, size_t start, size_t end) {
        glibBridge.ready(fds, start, end);
      });

  app.addTickHook(
      [&](uint64_t now) {
        bool anyDockVisible = false;
        for (const auto &d : docks) {
          if (d->isRevealedOnScreen()) {
            anyDockVisible = true;
            break;
          }
        }
        cfg.tick(now);
        progress.tick(now, cachedToplevels, hypr, anyDockVisible);
        for (auto &d : docks)
          d->tick(now);
      },
      [&](uint64_t now) {
        bool anyDockVisible = false;
        for (const auto &d : docks) {
          if (d->isRevealedOnScreen()) {
            anyDockVisible = true;
            break;
          }
        }
        uint64_t waitMs = cfg.nextWakeupMs(now);
        waitMs = std::min(
            waitMs, progress.nextWakeupMs(now, cachedToplevels, anyDockVisible));
        for (const auto &d : docks)
          waitMs = std::min(waitMs, d->nextWakeupMs(now));
        waitMs = std::min(waitMs, glibBridge.nextWakeupMs());
        return waitMs;
      });

  int rc = app.run();

  docks.clear();
  ipc.stop();
  progress.stop();
  toplevelMgr.shutdown();
  ltk::Painter::clearCaches();
  app.shutdown();
  g_main_context_release(gctx);
  return rc;
}
