pragma Singleton

import qs.modules.common
import qs.modules.common.functions
import QtQuick
import Quickshell
import Quickshell.Io
import Quickshell.Wayland

Singleton {
    id: root

    // =========================================================
    // XDG & custom folder icon resolution (user-dirs.dirs, .directory, gio)
    // =========================================================
    property int _folderIconRev: 0
    property var _userDirsMap: ({})
    property var _probedFolderIcons: ({})
    property var _probeQueue: []
    property var _queuedSet: ({})

    function _normalizePath(path) {
        if (!path) return "";
        let p = FileUtils.trimFileProtocol(path.toString().trim());
        while (p.length > 1 && p.endsWith("/")) p = p.slice(0, -1);
        return p;
    }

    function _candidatesForXdgKey(key) {
        switch (key) {
        case "DESKTOP": return ["user-desktop", "folder-desktop", "desktop"];
        case "DOWNLOAD":
        case "DOWNLOADS": return ["folder-download", "folder-downloads"];
        case "DOCUMENTS": return ["folder-documents", "folder-document"];
        case "MUSIC": return ["folder-music", "folder-sound", "library-music"];
        case "PICTURES": return ["folder-pictures", "folder-picture", "folder-images", "folder-image"];
        case "VIDEOS": return ["folder-videos", "folder-video"];
        case "PUBLICSHARE": return ["folder-publicshare", "folder-public"];
        case "TEMPLATES": return ["folder-templates", "folder-template"];
        case "PROJECTS": return ["folder-projects", "folder-development", "folder-git"];
        default: return ["folder-" + key.toLowerCase()];
        }
    }

    function _parseUserDirs(content) {
        const home = _normalizePath(Directories.home);
        const map = {};
        if (content) {
            const lines = content.split(/\r?\n/);
            for (let i = 0; i < lines.length; i++) {
                const line = lines[i].trim();
                if (!line || line.startsWith("#")) continue;
                const m = line.match(/^XDG_([A-Z0-9_]+)_DIR\s*=\s*"?([^"]+)"?$/);
                if (!m) continue;
                const key = m[1];
                let dirPath = m[2].trim();
                dirPath = dirPath.replace(/^\$HOME(?=$|\/)/, home).replace(/^\$\{HOME\}(?=$|\/)/, home);
                dirPath = _normalizePath(dirPath);
                if (dirPath && dirPath !== home) {
                    map[dirPath] = _candidatesForXdgKey(key);
                }
            }
        }
        root._userDirsMap = map;
        root._folderIconRev += 1;
    }

    FileView {
        id: userDirsFileView
        path: root._normalizePath(Directories.config) + "/user-dirs.dirs"
        watchChanges: true
        onFileChanged: reload()
        onLoaded: root._parseUserDirs(text())
        onLoadFailed: {}
    }

    function _pickExistingIcon(candidates, fallback) {
        for (let i = 0; i < candidates.length; i++) {
            const c = candidates[i];
            if (!c) continue;
            if (c.startsWith("/") || c.startsWith("file://")) return c;
            if (Quickshell.iconPath(c, true).length > 0 && !c.includes("image-missing")) return c;
        }
        return fallback || "folder";
    }

    function _queueFolderProbe(cleanPath) {
        if (!cleanPath || root._probedFolderIcons[cleanPath] !== undefined || root._queuedSet[cleanPath])
            return;
        root._queuedSet[cleanPath] = true;
        const q = root._probeQueue.slice();
        q.push(cleanPath);
        root._probeQueue = q;
        if (!folderIconProbeProc.running) {
            root._runNextFolderProbe();
        }
    }

    function _runNextFolderProbe() {
        if (root._probeQueue.length === 0) return;
        const q = root._probeQueue.slice();
        const nextPath = q.shift();
        root._probeQueue = q;
        folderIconProbeProc.targetPath = nextPath;
        folderIconProbeProc.running = true;
    }

    Process {
        id: folderIconProbeProc
        property string targetPath: ""
        command: [
            "sh", "-c",
            "p=\"$1\"; " +
            "if [ -f \"$p/.directory\" ]; then " +
            "  ic=$(awk -F= '/^\\[Desktop Entry\\]/{in_de=1;next} /^\\[/{in_de=0} in_de && /^Icon=/{sub(/^Icon=/,\x22\x22);print;exit}' \"$p/.directory\" | tr -d \"\\r\"); " +
            "  if [ -n \"$ic\" ]; then printf \"%s\\n\" \"$ic\"; exit 0; fi; " +
            "fi; " +
            "gio info -a metadata::custom-icon-name,metadata::custom-icon,standard::icon \"$p\" 2>/dev/null | " +
            "awk -F': ' '/metadata::custom-icon-name:/{print $2} /metadata::custom-icon:/{print $2} /standard::icon:/{print $2}'" ,
            "sh", targetPath
        ]
        stdout: StdioCollector {
            onStreamFinished: {
                const p = folderIconProbeProc.targetPath;
                const candidates = [];
                const lines = text.trim().split(/\r?\n/);
                for (let i = 0; i < lines.length; i++) {
                    const parts = lines[i].split(",");
                    for (let j = 0; j < parts.length; j++) {
                        const tok = parts[j].trim();
                        if (tok && !tok.endsWith("-symbolic") && tok !== "inode-directory" && tok !== "folder") {
                            candidates.push(tok);
                        }
                    }
                }
                const resolved = candidates.length > 0 ? root._pickExistingIcon(candidates, "") : "";
                const nextCache = Object.assign({}, root._probedFolderIcons);
                nextCache[p] = resolved;
                root._probedFolderIcons = nextCache;
                if (resolved !== "") {
                    root._folderIconRev += 1;
                }
                root._runNextFolderProbe();
            }
        }
        onExited: (exitCode) => {
            if (exitCode !== 0) {
                const p = folderIconProbeProc.targetPath;
                if (p && root._probedFolderIcons[p] === undefined) {
                    const nextCache = Object.assign({}, root._probedFolderIcons);
                    nextCache[p] = "";
                    root._probedFolderIcons = nextCache;
                }
                root._runNextFolderProbe();
            }
        }
    }

    function folderIconName(folderPath) {
        const _rev = root._folderIconRev;
        const p = _normalizePath(folderPath);
        if (!p) return "folder";

        if (p === "/") return _pickExistingIcon(["folder-root", "drive-harddisk"], "folder");

        const home = _normalizePath(Directories.home);
        if (home && p === home) return _pickExistingIcon(["user-home", "folder-home"], "folder");

        // 1. Check user-dirs.dirs mappings first
        if (root._userDirsMap[p]) {
            return _pickExistingIcon(root._userDirsMap[p], "folder");
        }

        // 2. Fallback checks against Qt StandardPaths in Directories
        const dl = _normalizePath(Directories.downloads);
        const docs = _normalizePath(Directories.documents);
        const mus = _normalizePath(Directories.music);
        const pic = _normalizePath(Directories.pictures);
        const vid = _normalizePath(Directories.videos);
        if (dl && p === dl) return _pickExistingIcon(["folder-download", "folder-downloads"], "folder");
        if (docs && p === docs) return _pickExistingIcon(["folder-documents", "folder-document"], "folder");
        if (mus && p === mus) return _pickExistingIcon(["folder-music", "folder-sound", "library-music"], "folder");
        if (pic && p === pic) return _pickExistingIcon(["folder-pictures", "folder-picture", "folder-images"], "folder");
        if (vid && p === vid) return _pickExistingIcon(["folder-videos", "folder-video"], "folder");

        if (home) {
            if (p === home + "/Desktop") return _pickExistingIcon(["user-desktop", "folder-desktop"], "folder");
            if (p === home + "/Public") return _pickExistingIcon(["folder-publicshare", "folder-public"], "folder");
            if (p === home + "/Templates") return _pickExistingIcon(["folder-templates", "folder-template"], "folder");
            if (p === home + "/Projects") return _pickExistingIcon(["folder-projects", "folder-development", "folder-git"], "folder");
            if (p === home + "/.local/share/Trash" || p === home + "/.local/share/Trash/files")
                return _pickExistingIcon(["user-trash", "folder-trash"], "folder");
        }

        // 3. Cached .directory / gio custom or standard::icon probe
        const cached = root._probedFolderIcons[p];
        if (cached !== undefined) {
            return cached !== "" ? cached : "folder";
        }
        Qt.callLater(() => root._queueFolderProbe(p));
        return "folder";
    }

    function isFolder(appId) {
        return typeof appId === "string" && appId.startsWith("folder:");
    }

    function folderPathForId(appId) {
        if (!isFolder(appId)) return "";
        let p = appId.slice(7);
        if (p.length > 1 && p.endsWith("/")) p = p.slice(0, -1);
        return p;
    }

    function normalizeId(appId) {
        if (!appId) return "";
        if (isFolder(appId)) {
            return "folder:" + folderPathForId(appId);
        }
        return appId.toLowerCase();
    }

    function pinFolder(folderPath, insertIndex) {
        if (!folderPath) return;
        let clean = folderPath.toString().trim();
        if (clean.startsWith("file://")) clean = clean.slice(7);
        try { clean = decodeURIComponent(clean); } catch (e) {}
        if (clean.length > 1 && clean.endsWith("/")) clean = clean.slice(0, -1);
        if (!clean) return;
        const folderId = "folder:" + clean;
        let pinned = Array.from(Config.options?.dock.pinnedApps ?? []).map(x => root.normalizeId(x || ""));
        if (pinned.indexOf("apps") === -1) {
            pinned.unshift("apps");
        }
        const existingIdx = pinned.indexOf(folderId);
        if (insertIndex !== undefined && insertIndex !== null && insertIndex >= 0) {
            let targetIdx = Math.max(0, Math.min(pinned.length, insertIndex));
            if (existingIdx !== -1) {
                pinned.splice(existingIdx, 1);
                if (existingIdx < targetIdx) targetIdx = Math.max(0, targetIdx - 1);
            }
            pinned.splice(targetIdx, 0, folderId);
            Config.options.dock.pinnedApps = pinned;
        } else if (existingIdx === -1) {
            Config.options.dock.pinnedApps = pinned.concat([folderId]);
        }
    }

    function isPinned(appId) {
        if (!appId || appId === "SEPARATOR") return false;
        if (appId.toLowerCase() === "apps") return true;
        const norm = root.normalizeId(appId);
        return (Config.options?.dock.pinnedApps ?? []).map(x => root.normalizeId(x || "")).indexOf(norm) !== -1;
    }

    function togglePin(appId) {
        if (!appId || appId === "SEPARATOR" || appId.toLowerCase() === "apps") return;
        const cleanId = root.normalizeId(appId);
        const pinned = Array.from(Config.options?.dock.pinnedApps ?? []).map(x => root.normalizeId(x || ""));
        if (root.isPinned(cleanId)) {
            Config.options.dock.pinnedApps = pinned.filter(id => id !== cleanId);
        } else {
            Config.options.dock.pinnedApps = pinned.concat([cleanId]);
        }
    }

    function unpinApp(appId) {
        if (!appId || appId === "SEPARATOR" || appId.toLowerCase() === "apps") return;
        const cleanId = root.normalizeId(appId);
        const pinned = Array.from(Config.options?.dock.pinnedApps ?? []).map(x => root.normalizeId(x || ""));
        Config.options.dock.pinnedApps = pinned.filter(id => id !== cleanId);
    }

    function reorderApp(fromIndex, toIndex) {
        if (fromIndex === toIndex || fromIndex < 0 || toIndex < 0) return false;
        const currentApps = root.apps;
        if (fromIndex >= currentApps.length || toIndex >= currentApps.length) return false;

        const srcApp = currentApps[fromIndex];
        const dstApp = currentApps[toIndex];
        if (!srcApp || !dstApp || srcApp.appId === "SEPARATOR" || dstApp.appId === "SEPARATOR") return false;

        const srcId = root.normalizeId(srcApp.appId);
        const dstId = root.normalizeId(dstApp.appId);

        let pinned = Array.from(Config.options?.dock.pinnedApps ?? []).map(x => root.normalizeId(x || ""));

        // Ensure "apps" is in pinned array if missing
        if (pinned.indexOf("apps") === -1) {
            pinned.push("apps");
        }

        // Ensure both src and dst are in pinned so they can be reordered
        if (pinned.indexOf(srcId) === -1) {
            pinned.push(srcId);
        }
        if (pinned.indexOf(dstId) === -1) {
            pinned.push(dstId);
        }

        const srcIdx = pinned.indexOf(srcId);
        const dstIdx = pinned.indexOf(dstId);
        if (srcIdx !== -1 && dstIdx !== -1 && srcIdx !== dstIdx) {
            const item = pinned.splice(srcIdx, 1)[0];
            pinned.splice(dstIdx, 0, item);
            Config.options.dock.pinnedApps = pinned;
            return true;
        }
        return false;
    }


    readonly property var _entryCache: new Map()

    property list<var> apps: {
        var map = new Map();

        // Pinned apps (ensure "apps" is included)
        let pinnedApps = Array.from(Config.options?.dock.pinnedApps ?? []).map(x => root.normalizeId(x || ""));
        if (pinnedApps.indexOf("apps") === -1) {
            pinnedApps.push("apps");
        }

        for (const appId of pinnedApps) {
            if (appId && !map.has(appId)) map.set(appId, ({
                pinned: true,
                toplevels: []
            }));
        }

        // Ignored apps
        const ignoredRegexStrings = Config.options?.dock.ignoredAppRegexes ?? [];
        const ignoredRegexes = ignoredRegexStrings.map(pattern => new RegExp(pattern, "i"));

        // Check if there are any unpinned windows to determine if separator is needed
        var hasUnpinned = false;
        for (const toplevel of ToplevelManager.toplevels.values) {
            if (ignoredRegexes.some(re => re.test(toplevel.appId))) continue;
            if (!map.has(toplevel.appId.toLowerCase())) {
                hasUnpinned = true;
                break;
            }
        }

        // Separator between pinned apps and unpinned running apps
        if (hasUnpinned && pinnedApps.length > 0) {
            map.set("SEPARATOR", { pinned: false, toplevels: [] });
        }

        // Open windows
        for (const toplevel of ToplevelManager.toplevels.values) {
            if (ignoredRegexes.some(re => re.test(toplevel.appId))) continue;
            if (!map.has(toplevel.appId.toLowerCase())) map.set(toplevel.appId.toLowerCase(), ({
                pinned: false,
                toplevels: []
            }));
            map.get(toplevel.appId.toLowerCase()).toplevels.push(toplevel);
        }

        var values = [];
        var currentKeys = new Set();

        for (const [key, value] of map) {
            currentKeys.add(key);
            let entry = root._entryCache.get(key);
            if (!entry) {
                entry = appEntryComp.createObject(root, { appId: key, toplevels: value.toplevels, pinned: value.pinned });
                root._entryCache.set(key, entry);
            } else {
                entry.toplevels = value.toplevels;
                entry.pinned = value.pinned;
            }
            values.push(entry);
        }

        // Clean up removed apps
        for (const [cachedKey, cachedObj] of root._entryCache.entries()) {
            if (!currentKeys.has(cachedKey)) {
                if (cachedObj) cachedObj.destroy();
                root._entryCache.delete(cachedKey);
            }
        }

        return values;
    }

    component TaskbarAppEntry: QtObject {
        id: wrapper
        property string appId: ""
        property list<var> toplevels: []
        property bool pinned: false
    }
    Component {
        id: appEntryComp
        TaskbarAppEntry {}
    }
}
