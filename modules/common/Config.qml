pragma Singleton
pragma ComponentBehavior: Bound
import QtQuick
import Quickshell
import Quickshell.Io

Singleton {
    id: root
    property string filePath: Directories.shellConfigPath
    property alias options: configOptionsJsonAdapter
    property bool ready: false
    property int readWriteDelay: 50 // milliseconds
    property bool _suppressWrite: false

    function saveDockConfig() {
        let data = {};
        try {
            const raw = configFileView.text();
            if (raw && raw.trim().length > 0) {
                data = JSON.parse(raw);
            }
        } catch (e) {
            data = {};
        }
        const d = root.options.dock;
        data.dock = {
            enable: d.enable,
            monochromeIcons: d.monochromeIcons,
            squircleTiles: d.squircleTiles,
            searchStyle: d.searchStyle,
            height: d.height,
            hoverRegionHeight: d.hoverRegionHeight,
            pinnedOnStartup: d.pinnedOnStartup,
            hoverToReveal: d.hoverToReveal,
            pinnedApps: Array.from(d.pinnedApps),
            ignoredAppRegexes: Array.from(d.ignoredAppRegexes)
        };
        configFileView.setText(JSON.stringify(data, null, 4) + "\n");
    }

    Timer {
        id: fileReloadTimer
        interval: root.readWriteDelay
        repeat: false
        onTriggered: {
            root._suppressWrite = true;
            configFileView.reload();
        }
    }

    Timer {
        id: fileWriteTimer
        interval: root.readWriteDelay
        repeat: false
        onTriggered: root.saveDockConfig()
    }

    FileView {
        id: configFileView
        path: root.filePath
        watchChanges: true
        onFileChanged: fileReloadTimer.restart()
        onAdapterUpdated: {
            if (root.ready && !root._suppressWrite) {
                fileWriteTimer.restart();
            }
        }
        onLoaded: {
            root.ready = true;
            Qt.callLater(() => { root._suppressWrite = false; });
        }
        onLoadFailed: error => {
            if (error == FileViewError.FileNotFound) {
                root.saveDockConfig();
                root.ready = true;
            }
        }

        JsonAdapter {
            id: configOptionsJsonAdapter

            property JsonObject appearance: JsonObject {
                property bool extraBackgroundTint: true
                property JsonObject fonts: JsonObject {
                    property string main: "Google Sans Flex"
                    property string numbers: "Google Sans Flex"
                }
                property JsonObject transparency: JsonObject {
                    property bool enable: false
                    property bool automatic: true
                    property real backgroundTransparency: 0.11
                    property real contentTransparency: 0.57
                }
            }

            property JsonObject background: JsonObject {
                property string wallpaperPath: ""
                property string thumbnailPath: ""
            }

            property JsonObject dock: JsonObject {
                property bool enable: false
                property bool monochromeIcons: true
                property bool squircleTiles: true
                property string searchStyle: "pill" // "off", "icon", "pill", "input"
                property real height: 60
                property real hoverRegionHeight: 2
                property bool pinnedOnStartup: false
                property bool hoverToReveal: true // When false, only reveals on empty workspace
                property list<string> pinnedApps: [ // IDs of pinned entries
                    "org.kde.dolphin", "kitty"
                ]
                property list<string> ignoredAppRegexes: []
            }

            property JsonObject language: JsonObject {
                property string ui: "auto"
            }

            property JsonObject hacks: JsonObject {
                property int arbitraryRaceConditionDelay: 20
            }
        }
    }
}
