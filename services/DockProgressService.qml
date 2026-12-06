pragma Singleton
pragma ComponentBehavior: Bound

import qs.modules.common
import qs.modules.common.functions
import QtQuick
import Quickshell
import Quickshell.Io

Singleton {
    id: root

    property var progressMap: ({})
    readonly property string scriptPath: `${FileUtils.trimFileProtocol(Directories.scriptPath)}/dock/dock-progress-service.py`

    function parseData(text) {
        if (!text || text.trim().length === 0) return;
        try {
            const parsed = JSON.parse(text.trim());
            root.progressMap = parsed;
        } catch (e) {
            // ignore
        }
    }

    // Extract progress percentage or busy state from window title (Kitty, terminals, tools)
    function getProgressFromTitle(title) {
        if (!title) return null;
        // 1. Percentage check (e.g. "45%", "[45%]", "45.5%")
        const pctMatch = title.match(/(?:^|[\s\[\(])([0-9]{1,2}(?:\.[0-9]+)?|100)\s*%(?:[\s\]\)]|$)/);
        if (pctMatch) {
            const val = parseFloat(pctMatch[1]);
            if (!isNaN(val) && val >= 0 && val <= 100) {
                return {
                    progress: val / 100.0,
                    indeterminate: false
                };
            }
        }
        // 2. Generic busy keywords
        if (/(?:downloading|uploading|compiling|building|copying|transferring|extracting|installing)\b/i.test(title)) {
            return {
                progress: -1.0,
                indeterminate: true
            };
        }
        // 3. Known CLI tasks in window title (dnf, dnf5, sudo dnf, git, make, cargo, curl, etc.)
        if (/(?:^|[\s/])(?:sudo\s+)?(?:dnf5?|rpm|apt(?:-get)?|pacman|yay|paru|zypper|curl|wget|rsync|git|make|ninja|cargo|pip\d?|npm|yarn|pnpm|ffmpeg|tar|unzip|gzip|bzip2|xz|dd)\b/i.test(title)) {
            return {
                progress: -1.0,
                indeterminate: true
            };
        }
        return null;
    }

    function getProgress(map, appToplevel, appId, desktopId) {
        const candidates = [];
        if (appId) {
            const cleanAppId = appId.toLowerCase().trim();
            candidates.push(cleanAppId);
            const withoutHash = cleanAppId.replace(/_[a-f0-9]+$/, "");
            if (withoutHash !== cleanAppId) candidates.push(withoutHash);
            const parts = withoutHash.split(".");
            if (parts.length > 1) {
                candidates.push(parts[parts.length - 1]);
            }
        }
        if (desktopId) {
            const cleanDesktop = desktopId.toLowerCase().trim().replace(/\.desktop$/, "");
            candidates.push(cleanDesktop);
            const parts = cleanDesktop.split(".");
            if (parts.length > 1) {
                candidates.push(parts[parts.length - 1]);
            }
        }

        // 1. Check window titles of the open toplevels (Kitty, terminals, Chrome, etc.)
        if (appToplevel && appToplevel.toplevels && appToplevel.toplevels.length > 0) {
            for (let i = 0; i < appToplevel.toplevels.length; i++) {
                const toplevel = appToplevel.toplevels[i];
                if (toplevel && toplevel.title) {
                    const tp = root.getProgressFromTitle(toplevel.title);
                    if (tp) return tp;
                }
            }
        }

        // 2. Check D-Bus and system progress map
        const pmap = map || root.progressMap;
        if (pmap) {
            const keys = Object.keys(pmap);
            for (const cand of candidates) {
                if (!cand) continue;
                if (pmap[cand] !== undefined) {
                    return pmap[cand];
                }
            }
            for (const key of keys) {
                for (const cand of candidates) {
                    if (cand.length >= 3 && (cand.includes(key) || key.includes(cand))) {
                        return pmap[key];
                    }
                }
            }
        }

        return null;
    }

    Process {
        id: monitorProc
        running: true
        command: [root.scriptPath]
        stdout: SplitParser {
            onRead: data => {
                root.parseData(data);
            }
        }
        onExited: (exitCode, exitStatus) => {
            restartTimer.start();
        }
    }

    Timer {
        id: restartTimer
        interval: 3000
        repeat: false
        onTriggered: {
            monitorProc.running = true;
        }
    }
}
