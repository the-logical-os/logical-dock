#include "core/ConfigManager.hpp"
#include "core/UriUtils.hpp"
#include "services/HyprlandClient.hpp"
#include "services/IconTheme.hpp"
#include "services/ProgressTracker.hpp"
#include "services/TaskbarApps.hpp"
#include "ui/DockWindow.hpp"
#include "ui/FolderPopup.hpp"

#include <logical-core/IpcServer.hpp>
#include <logical-toolkit/Ui.hpp>

#include <cmath>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace {

int gFailures = 0;

void check(bool cond, const char *expr, int line) {
  if (!cond) {
    std::cerr << "[FAIL] line " << line << ": " << expr << "\n";
    ++gFailures;
  }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

void testTaskbarAndUriHelpers() {
  CHECK(ldock::TaskbarApps::isFolder("folder:/home/user/Downloads"));
  CHECK(!ldock::TaskbarApps::isFolder("kitty"));
  CHECK(ldock::TaskbarApps::folderPathForId("folder:/home/user/Downloads/") ==
        "/home/user/Downloads");
  CHECK(ldock::TaskbarApps::folderNameForPath("/home/user/Downloads") ==
        "Downloads");
  CHECK(ldock::TaskbarApps::normalizeId("org.kde.Dolphin") ==
        "org.kde.dolphin");
  CHECK(ldock::DesktopEntries::toLower("Org.KDE.Dolphin") ==
        "org.kde.dolphin");

  auto uris = ldock::parseUriList(
      "# comment\r\nfile:///tmp/My%20Folder/\r\n\r\nfile:///tmp/test.txt\n");
  CHECK(uris.size() == 2);
  CHECK(ldock::decodeFileUri(uris[0]) == "/tmp/My Folder");
  CHECK(ldock::decodeFileUri(uris[1]) == "/tmp/test.txt");
  CHECK(ldock::encodeFileUri("/tmp/My Folder") == "file:///tmp/My%20Folder");
  CHECK(ldock::extractSingleLocalPath({uris[0]}) == "/tmp/My Folder");
  CHECK(ldock::extractSingleLocalPath(uris).empty());
}

void testExplicitProgressAndUriSecurity() {
  ldock::ProgressTracker tracker;
  auto makeEntry = [](const std::string &appId, const std::string &title) {
    ldock::TaskbarAppEntry e;
    e.appId = appId;
    auto tl = std::make_shared<ldock::ToplevelInfo>();
    tl->appId = appId;
    tl->title = title;
    e.toplevels.push_back(std::move(tl));
    return e;
  };
  CHECK(!tracker.getProgress(makeEntry("firefox", "Downloading 64%"), "firefox")
             .active);
  CHECK(!tracker
             .getProgress(makeEntry("firefox", "100% - Mozilla Firefox"),
                          "firefox")
             .active);
  CHECK(!tracker.getProgress(makeEntry("kitty", "kitty - make -j16"), "kitty")
             .active);

  CHECK(ldock::decodeFileUri("file:///tmp/My%20Folder/") == "/tmp/My Folder");
  CHECK(ldock::decodeFileUri("file://localhost/tmp/test.txt") ==
        "/tmp/test.txt");
  CHECK(ldock::decodeFileUri("https://evil.example/payload").empty());
  CHECK(ldock::decodeFileUri("--preserve=all").empty());
  CHECK(ldock::decodeFileUri("-rf").empty());
  CHECK(ldock::decodeFileUri("file:///tmp/evil%00.png").empty());
  CHECK(ldock::decodeFileUri("file:///tmp/%-1bad") == "/tmp/%-1bad");
}

void testSnapAnimationsAndIpcPath() {
  ltk::SpringValue sv{0.0};
  ltk::setSnapAnimations(true);
  sv.animateTo(42.0, ltk::SpringSpec::PixelFast(), 100.0);
  CHECK(!sv.running());
  CHECK(std::abs(sv.value() - 42.0) < 1e-6);
  ltk::setSnapAnimations(false);

  std::string sockPath = lcore::IpcServer::socketPathFor("logical-dock");
  CHECK(!sockPath.empty());
  CHECK(sockPath.find("logical-dock") != std::string::npos);
}

void testThemeAndSnapshots() {
  ltk::Theme theme = ltk::Theme::dark();
  theme.recomputeDerived();
  ldock::DockConfig cfg;
  cfg.squircleTiles = true;
  cfg.searchStyle = "pill";
  cfg.height = 56.0;

  ldock::IconTheme icons;
  std::filesystem::create_directories(LDOCK_SNAPSHOT_DIR);

  // 1. Declarative Dock strip snapshot (progress bar, active window dots,
  // separator, folder pin, and tooltip)
  {
    std::vector<ldock::ui::DockWindow::SnapshotItem> items = {
        {"org.kde.dolphin", "system-file-manager", 1, true, false, false, {}},
        {"kitty", "utilities-terminal", 2, false, false, false, {}},
        {"folder:/tmp", "folder", 0, false, true, false, {}},
        {"SEPARATOR", "", 0, false, false, true, {}},
        {"firefox", "firefox", 1, false, false, false, {0.65, false, true}},
    };

    ltk::UiContext ui;
    ltk::Painter painter = ltk::Painter::createOffscreen(720, 140, 1.0);
    painter.fillRect({0, 0, 720, 140}, ltk::Color::fromHex("#1a1b24"));

    ui.beginFrame(720, 140, 0.0, theme);
    ldock::ui::DockWindow::buildSnapshotDock(ui, cfg, icons, items, true, 1,
                                             "Kitty Terminal", 42.0);
    ui.endFrame(painter);

    std::string outPath = std::string(LDOCK_SNAPSHOT_DIR) + "/dock_bar.png";
    CHECK(painter.savePng(outPath));
    CHECK(painter.samplePixel(360, 104).a > 0.5);
    // Tooltip pill should float cleanly above the dock pill (around x=402, y=56)
    ltk::Color tipPx = painter.samplePixel(402, 56);
    CHECK(tipPx.a > 0.5 && tipPx.r > 0.4);
  }

  // 2. Declarative FolderPopup snapshot (3-column grid + header toolbar + toast)
  {
    std::vector<ldock::ui::FolderPopup::FileItem> files = {
        {"Projects", "/tmp/Projects", "", true, false, 0, 0, "folder"},
        {"Notes.md", "/tmp/Notes.md", "4.2 KB", false, false, 4300, 0,
         "text-plain"},
        {"report.pdf", "/tmp/report.pdf", "1.4 MB", false, false, 1468006, 0,
         "application-pdf"},
        {"photo.png", "/tmp/photo.png", "820 KB", false, true, 839680, 0,
         "image-x-generic"},
        {"archive.tar.zst", "/tmp/archive.tar.zst", "12.5 MB", false, false,
         13107200, 0, "package-x-generic"},
    };
    ldock::ui::FolderPopup::FileItem emptyTarget;

    ltk::UiContext ui;
    ltk::Painter painter = ltk::Painter::createOffscreen(400, 320, 1.0);
    painter.fillRect({0, 0, 400, 320}, ltk::Color::fromHex("#1a1b24"));

    ui.beginFrame(400, 320, 0.0, theme);
    ldock::ui::FolderPopup::buildDeclarativePopup(
        ui, "Downloads", files, icons, true, true, false, true, 210.0, 1.0,
        false, "Path copied", false, emptyTarget, {}, {}, {}, {}, {}, {}, {},
        {}, {}, {}, {}, {}, 1.0, {200.0, 310.0});
    ui.endFrame(painter);

    std::string outPath =
        std::string(LDOCK_SNAPSHOT_DIR) + "/dock_folder_popup.png";
    CHECK(painter.savePng(outPath));
    CHECK(painter.samplePixel(200, 180).a > 0.5);

    // Partial and zero pivot scale+fade transitions must render cleanly.
    ltk::Painter partialPainter = ltk::Painter::createOffscreen(400, 320, 1.0);
    ui.beginFrame(400, 320, 16.0, theme);
    ldock::ui::FolderPopup::buildDeclarativePopup(
        ui, "Downloads", files, icons, true, true, false, true, 210.0, 0.5,
        false, "Path copied", false, emptyTarget, {}, {}, {}, {}, {}, {}, {},
        {}, {}, {}, {}, {}, 0.5, {200.0, 310.0});
    ui.endFrame(partialPainter);
    double pa = partialPainter.samplePixel(200, 180).a;
    CHECK(pa > 0.15 && pa < 0.85);

    ltk::Painter zeroPainter = ltk::Painter::createOffscreen(400, 320, 1.0);
    ui.beginFrame(400, 320, 32.0, theme);
    ldock::ui::FolderPopup::buildDeclarativePopup(
        ui, "Downloads", files, icons, true, true, false, true, 210.0, 0.0,
        false, "Path copied", false, emptyTarget, {}, {}, {}, {}, {}, {}, {},
        {}, {}, {}, {}, {}, 0.0, {200.0, 310.0});
    ui.endFrame(zeroPainter);
    CHECK(zeroPainter.samplePixel(200, 180).a < 0.01);
  }
}

void testHyprlandFullscreenModes() {
  CHECK(!ldock::HyprlandClient::isTrueFullscreenMode(0));
  CHECK(!ldock::HyprlandClient::isTrueFullscreenMode(1));
  CHECK(ldock::HyprlandClient::isTrueFullscreenMode(2));
  CHECK(ldock::HyprlandClient::isTrueFullscreenMode(3));

  CHECK(ldock::HyprlandClient::shouldRefreshForEvent("fullscreen"));
  CHECK(ldock::HyprlandClient::shouldRefreshForEvent("activewindow"));
  CHECK(ldock::HyprlandClient::shouldRefreshForEvent("activewindowv2"));
  CHECK(ldock::HyprlandClient::shouldRefreshForEvent("workspace"));
  CHECK(ldock::HyprlandClient::shouldRefreshForEvent("workspacev2"));
  CHECK(ldock::HyprlandClient::shouldRefreshForEvent("activespecial"));
  CHECK(!ldock::HyprlandClient::shouldRefreshForEvent("windowtitle"));
  CHECK(!ldock::HyprlandClient::shouldRefreshForEvent("openlayer"));
  CHECK(!ldock::HyprlandClient::shouldRefreshForEvent("closelayer"));

  ldock::HyprlandClient hypr;
  ldock::HyprMonitorInfo mon;
  mon.id = 0;
  mon.name = "DP-1";
  mon.activeWorkspaceId = 1;

  std::vector<ldock::HyprClientInfo> cls = {
      {"0x1", "kitty", "kitty", 10, 1, 0, 1, true, false},
      {"0x2", "mpv", "mpv", 11, 2, 0, 2, true, false},
      {"0x3", "mpv", "mpv", 12, 3, 0, 3, true, false},
      {"0x4", "mpv", "mpv", 13, 4, 0, 2, false, false},
      {"0x5", "mpv", "mpv", 14, 5, 0, 2, true, true},
  };
  hypr.setSnapshotState({mon}, cls);
  CHECK(!hypr.monitorHasFullscreen("DP-1")); // Maximize (1)

  mon.activeWorkspaceId = 2;
  hypr.setSnapshotState({mon}, cls);
  CHECK(hypr.monitorHasFullscreen("DP-1")); // True fullscreen (2)

  mon.activeWorkspaceId = 3;
  hypr.setSnapshotState({mon}, cls);
  CHECK(hypr.monitorHasFullscreen("DP-1")); // Max + fullscreen (3)

  mon.activeWorkspaceId = 4;
  hypr.setSnapshotState({mon}, cls);
  CHECK(!hypr.monitorHasFullscreen("DP-1")); // Unmapped

  mon.activeWorkspaceId = 5;
  hypr.setSnapshotState({mon}, cls);
  CHECK(!hypr.monitorHasFullscreen("DP-1")); // Hidden

  mon.activeWorkspaceId = 1;
  hypr.setSnapshotState({mon}, cls);
  CHECK(!hypr.monitorHasFullscreen("DP-1")); // Back to maximized

  // External hide overrides pinned, hovered, and fullscreen orthogonally
  double off = 0.0;
  CHECK(!ldock::ui::DockWindow::computeRevealState(
      true, true, true, false, true, true, true, false, 69.0, 2.0, off));
  CHECK(off > 69.0);
  // Restoring externalHidden returns exact prior visibility state
  CHECK(ldock::ui::DockWindow::computeRevealState(
      true, false, true, false, true, false, false, true, 69.0, 2.0, off));
  CHECK(off == 0.0);
  CHECK(!ldock::ui::DockWindow::computeRevealState(
      true, false, true, true, true, false, false, true, 69.0, 2.0, off));
  CHECK(std::abs(off - 67.0) < 1e-6);
  CHECK(ldock::ui::DockWindow::computeRevealState(
      true, false, false, true, true, true, false, true, 69.0, 2.0, off));
  CHECK(off == 0.0);

  // OVERLAY elevation/restoration with wlr-layer-shell version guard
  {
    bool elev = false;
    CHECK(ldock::ui::DockWindow::computeExternalLayer(
              ltk::wayland::Layer::Top, true, false, elev, 2) ==
          ltk::wayland::Layer::Overlay);
    CHECK(elev);
    CHECK(ldock::ui::DockWindow::computeExternalLayer(
              ltk::wayland::Layer::Top, false, true, elev, 2) ==
          ltk::wayland::Layer::Overlay);
    CHECK(elev);
    CHECK(ldock::ui::DockWindow::computeExternalLayer(
              ltk::wayland::Layer::Top, false, false, elev, 2) ==
          ltk::wayland::Layer::Top);
    CHECK(!elev);

    elev = false;
    CHECK(ldock::ui::DockWindow::computeExternalLayer(
              ltk::wayland::Layer::Top, true, false, elev, 1) ==
          ltk::wayland::Layer::Top);
    CHECK(!elev);

    elev = false;
    CHECK(ldock::ui::DockWindow::computeExternalLayer(
              ltk::wayland::Layer::Overlay, true, false, elev, 4) ==
          ltk::wayland::Layer::Overlay);
    CHECK(elev);
    CHECK(ldock::ui::DockWindow::computeExternalLayer(
              ltk::wayland::Layer::Overlay, false, true, elev, 4) ==
          ltk::wayland::Layer::Overlay);
    CHECK(elev);
    CHECK(ldock::ui::DockWindow::computeExternalLayer(
              ltk::wayland::Layer::Overlay, false, false, elev, 4) ==
          ltk::wayland::Layer::Overlay);
    CHECK(!elev);
  }
}

} // namespace

int main() {
  testTaskbarAndUriHelpers();
  testHyprlandFullscreenModes();
  testExplicitProgressAndUriSecurity();
  testSnapAnimationsAndIpcPath();
  testThemeAndSnapshots();
  if (gFailures > 0) {
    std::cerr << gFailures << " failure(s).\n";
    return 1;
  }
  std::cout << "All logical-dock tests passed.\n";
  return 0;
}
