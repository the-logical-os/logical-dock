pragma ComponentBehavior: Bound

import qs.modules.common
import qs.modules.common.functions
import qs.modules.common.widgets
import qs.services
import Qt5Compat.GraphicalEffects
import QtQuick
import QtQuick.Layouts
import Quickshell
import Quickshell.Io
import Quickshell.Widgets

DockButton {
    id: root

    property var appListRoot
    property var appToplevel
    property int lastFocused: -1
    readonly property real dockHeight: appListRoot ? appListRoot.effectiveDockHeight : (Config.options?.dock.height ?? 56)
    readonly property real dockScale: dockHeight / 56.0
    readonly property real tileSize: 42 * dockScale
    readonly property real squircleRadius: tileSize * (10.0 / 42.0)
    readonly property real squircleIconSize: tileSize * (28.0 / 42.0)
    property real iconSize: tileSize * (34.0 / 42.0)
    property int delegateIndex: -1
    property real dragVisualX: 0
    property bool isDragging: false

    property real iconAnimY: 0
    property real iconAnimScale: 1.0

    property bool isDraggedOutside: false
    readonly property bool isBeingDragged: root.isDragging || (appListRoot !== null && appListRoot !== undefined && appListRoot.dragSourceIndex === root.delegateIndex)
    readonly property int entranceDelay: (appListRoot?.startupStaggerActive && root.delegateIndex >= 0)
        ? Math.min((root.delegateIndex + 1) * 48, 700)
        : 0

    property real entranceY: 40
    property real entranceOpacity: 0.0
    property real entranceScale: 0.88

    SequentialAnimation {
        id: entranceAnim
        running: true
        PauseAnimation {
            duration: root.entranceDelay
        }
        ParallelAnimation {
            NumberAnimation {
                target: root
                property: "entranceY"
                from: 40
                to: 0
                duration: 260
                easing.type: Easing.OutCubic
            }
            NumberAnimation {
                target: root
                property: "entranceOpacity"
                from: 0.0
                to: 1.0
                duration: 220
                easing.type: Easing.OutCubic
            }
            NumberAnimation {
                target: root
                property: "entranceScale"
                from: 0.88
                to: 1.0
                duration: 260
                easing.type: Easing.OutCubic
            }
        }
    }

    readonly property real effectiveShiftX: root.isDragging
        ? root.dragVisualX
        : (appListRoot ? appListRoot.getVisualShift(root.delegateIndex) : 0)

    visualShiftX: root.effectiveShiftX
    disableShiftAnim: root.isDragging || (appListRoot?.suppressListTransitions ?? false)
    backgroundZ: root.isDragging ? 998 : 0
    backgroundOpacity: root.isBeingDragged ? 0.0 : 1.0

    readonly property bool isSquircleMode: (Config.options?.dock.squircleTiles ?? false)
    readonly property real slotWidth: implicitWidth + 2
    readonly property string appId: appToplevel?.appId ?? ""
    readonly property bool isAppsButton: appId.toLowerCase() === "apps"
    readonly property bool isFolderButton: TaskbarApps.isFolder(appId)
    readonly property string folderPath: isFolderButton ? TaskbarApps.folderPathForId(appId) : ""
    readonly property string folderName: {
        if (!isFolderButton) return "";
        if (folderPath === "/") return "/";
        return FileUtils.folderNameForPath(folderPath) || folderPath;
    }
    readonly property bool isFolderOpen: isFolderButton && appListRoot && appListRoot.activeFolderButton === root
    readonly property string folderIconName: isFolderButton ? TaskbarApps.folderIconName(folderPath) : ""
    readonly property bool isWindowActive: appToplevel?.toplevels?.some(t => (t.activated == true && !t.floating)) ?? false
    readonly property bool appIsActive: appToplevel?.toplevels?.some(t => (t.activated == true)) ?? false
    readonly property bool hasWindows: (appToplevel?.toplevels?.length ?? 0) > 0
    readonly property bool isRunningApp: root.hasWindows || root.isFolderOpen

    readonly property bool isSeparator: appId === "SEPARATOR"
    property var desktopEntry: (isSeparator || isFolderButton || isAppsButton) ? null : DesktopEntries.heuristicLookup(appId)

    onAppIdChanged: {
        root.desktopEntry = (root.isSeparator || root.isFolderButton || root.isAppsButton) ? null : DesktopEntries.heuristicLookup(root.appId);
        root.lastFocused = -1;
        root.isDragging = false;
        root.isDraggedOutside = false;
        root.dragVisualX = 0;
        pressAnim.stop();
        popAnim.stop();
        quickSnapAnim.stop();
        root.iconAnimY = 0;
        root.iconAnimScale = 1.0;
    }

    Component.onDestruction: {
        if (appListRoot && appListRoot.lastHoveredButton === root) {
            appListRoot.buttonHovered = false;
            appListRoot.lastHoveredButton = null;
        }
    }

    enabled: true
    hoverEnabled: !isSeparator
    visible: !isSeparator || Config.options?.dock.pinnedApps.length > 0
    implicitWidth: isSeparator ? (9 * root.dockScale) : (root.tileSize + (root.isSquircleMode ? 2 : 4) * root.dockScale)
    topInset: (isSeparator || root.isSquircleMode) ? 0 : (4 * root.dockScale)
    bottomInset: (isSeparator || root.isSquircleMode) ? 0 : (4 * root.dockScale)

    // Clean transparent background (no active box highlight)
    colBackground: (!isSeparator && !root.isSquircleMode && !root.isBeingDragged && (isHovered || isFolderOpen)) ? ColorUtils.transparentize(Appearance.colors.colOnLayer0, 0.92) : "transparent"
    colBackgroundHover: (!isSeparator && !root.isSquircleMode && !root.isBeingDragged) ? ColorUtils.transparentize(Appearance.colors.colOnLayer0, 0.92) : "transparent"
    colRipple: (!isSeparator && !root.isSquircleMode) ? ColorUtils.transparentize(Appearance.colors.colOnLayer0, 0.88) : "transparent"
    buttonRadius: root.isSquircleMode ? root.squircleRadius : (Appearance.rounding.verysmall * root.dockScale)

    // External file drag-and-drop hover state
    property bool isDragOver: fileDropArea.containsDrag && !(appListRoot?.externalFolderDragActive ?? false) && !(appListRoot?.externalDragChecking ?? false)

    // Hover state: true when mouse is over button and not currently dragging
    readonly property bool isHovered: (root.hovered || dragArea.containsMouse || root.isDragOver) && !root.isDragging && (!appListRoot || appListRoot.dragSourceIndex === -1)

    // Window titles tracked reactively so any title progress update triggers immediately
    readonly property string activeWindowTitles: {
        if (!appToplevel || !appToplevel.toplevels) return "";
        let res = "";
        for (let i = 0; i < appToplevel.toplevels.length; i++) {
            res += (appToplevel.toplevels[i]?.title || "") + "###";
        }
        return res;
    }

    // Progress information from D-Bus, Downloads monitoring, and window titles
    readonly property var progressInfo: {
        const _titles = activeWindowTitles;
        const _map = DockProgressService.progressMap;
        return DockProgressService.getProgress(_map, appToplevel, root.appId, root.desktopEntry?.id);
    }
    readonly property bool hasProgress: progressInfo !== null && progressInfo !== undefined
    readonly property bool isIndeterminate: hasProgress && (progressInfo.indeterminate === true || progressInfo.progress < 0)
    readonly property real progressFraction: hasProgress && !isIndeterminate ? Math.max(0.0, Math.min(1.0, progressInfo.progress)) : 0.0

    Connections {
        target: DesktopEntries

        function onApplicationsChanged() {
            root.desktopEntry = (root.isSeparator || root.isFolderButton || root.isAppsButton) ? null : DesktopEntries.heuristicLookup(root.appId);
        }
    }

    // System tooltip for unlaunched pinned apps (like Windows 11)
    PopupToolTip {
        extraVisibleCondition: root.isHovered && !root.hasWindows && !root.isDragging && !root.isFolderOpen
        verticalMargin: 8
        text: root.isAppsButton
            ? Translation.tr("All applications")
            : (root.isFolderButton
                ? root.folderName
                : (root.desktopEntry ? root.desktopEntry.name : StringUtils.toTitleCase(root.appId)))
    }

    Loader {
        active: isSeparator
        z: 5
        anchors {
            fill: parent
            topMargin: (typeof dockRow !== "undefined" && dockRow ? dockRow.padding : 5) + Appearance.rounding.normal
            bottomMargin: (typeof dockRow !== "undefined" && dockRow ? dockRow.padding : 5) + Appearance.rounding.normal
        }
        sourceComponent: DockSeparator {
            appListRoot: root.appListRoot
        }
    }

    ParallelAnimation {
        id: pressAnim
        NumberAnimation {
            target: root
            property: "iconAnimY"
            to: 0
            duration: 65
            easing.type: Easing.OutQuad
        }
        NumberAnimation {
            target: root
            property: "iconAnimScale"
            to: 0.82
            duration: 65
            easing.type: Easing.OutQuad
        }
    }

    // Original Windows 11 jump animation for open apps
    SequentialAnimation {
        id: popAnim
        ParallelAnimation {
            NumberAnimation {
                target: root
                property: "iconAnimY"
                to: -2.0
                duration: 90
                easing.type: Easing.OutCubic
            }
            NumberAnimation {
                target: root
                property: "iconAnimScale"
                to: 1.0
                duration: 90
                easing.type: Easing.OutCubic
            }
        }
        NumberAnimation {
            target: root
            property: "iconAnimY"
            to: 0
            duration: 110
            easing.type: Easing.OutQuad
        }
    }

    // Smooth jelly scale pulse for unlaunched apps (pure scale, no vertical jitter)
    SequentialAnimation {
        id: quickSnapAnim
        NumberAnimation {
            target: root
            property: "iconAnimY"
            to: 0
            duration: 1
        }
        NumberAnimation {
            target: root
            property: "iconAnimScale"
            to: 1.0
            duration: 70
            easing.type: Easing.OutCubic
        }
        NumberAnimation {
            target: root
            property: "iconAnimScale"
            to: 0.94
            duration: 60
            easing.type: Easing.InOutQuad
        }
        NumberAnimation {
            target: root
            property: "iconAnimScale"
            to: 1.0
            duration: 55
            easing.type: Easing.OutQuad
        }
    }

    // Smooth glide to target position on release
    ParallelAnimation {
        id: dropAnim
        property alias from: dropXAnim.from
        property alias to: dropXAnim.to
        NumberAnimation {
            id: dropXAnim
            target: root
            property: "dragVisualX"
            duration: 110
            easing.type: Easing.OutCubic
        }
        NumberAnimation {
            target: root
            property: "iconAnimScale"
            to: 1.0
            duration: 110
            easing.type: Easing.OutCubic
        }
        NumberAnimation {
            target: root
            property: "iconAnimY"
            to: 0
            duration: 110
            easing.type: Easing.OutCubic
        }
        onFinished: {
            root.isDragging = false;
            root.dragVisualX = 0;
            root.iconAnimScale = 1.0;
            root.iconAnimY = 0;
            if (appListRoot) {
                appListRoot.endDrag(true);
            }
        }
    }

    Process {
        id: folderDropCheckProcess
        property string candidatePath: ""
        command: ["test", "-d", candidatePath]
        onExited: (exitCode) => {
            if (exitCode === 0 && candidatePath !== "") {
                TaskbarApps.pinFolder(candidatePath);
            }
            candidatePath = "";
        }
    }

    // External drag'n'drop area: hover to raise window / open folder, or spread dock icons when dragging a folder
    DropArea {
        id: fileDropArea
        anchors.fill: parent
        enabled: !root.isSeparator

        Timer {
            id: dndActivateTimer
            interval: 300
            repeat: false
            onTriggered: {
                if (appListRoot && (appListRoot.externalFolderDragActive || appListRoot.externalDragChecking))
                    return;
                if (root.isFolderButton) {
                    if (!root.isFolderOpen && appListRoot) {
                        appListRoot.toggleFolderPopup(root);
                    }
                    return;
                }
                if (!appToplevel || !appToplevel.toplevels || appToplevel.toplevels.length === 0)
                    return;

                const target = appToplevel.toplevels[0];
                if (target) {
                    if (target.minimized) {
                        target.minimized = false;
                    }
                    target.activate();
                }

                if (appListRoot) {
                    appListRoot.lastHoveredButton = root;
                    appListRoot.buttonHovered = true;
                }
            }
        }

        onEntered: (drag) => {
            drag.acceptProposedAction();
            if (appListRoot) {
                const mappedX = root.mapToItem(appListRoot, drag.x, drag.y).x;
                appListRoot.handleExternalDragEnter(drag, mappedX);
                if (!appListRoot.externalFolderDragActive) {
                    appListRoot.lastHoveredButton = root;
                    dndActivateTimer.restart();
                } else {
                    dndActivateTimer.stop();
                }
            } else {
                dndActivateTimer.restart();
            }
        }

        onPositionChanged: (drag) => {
            drag.acceptProposedAction();
            if (appListRoot) {
                const mappedX = root.mapToItem(appListRoot, drag.x, drag.y).x;
                appListRoot.handleExternalDragMove(mappedX);
                if (appListRoot.externalFolderDragActive) {
                    dndActivateTimer.stop();
                }
            }
        }

        onExited: {
            dndActivateTimer.stop();
            if (appListRoot) {
                appListRoot.handleExternalDragExit();
                if (appListRoot.lastHoveredButton === root) {
                    appListRoot.buttonHovered = false;
                }
            }
        }

        onDropped: (drop) => {
            dndActivateTimer.stop();
            if (appListRoot && appListRoot.externalFolderDragActive) {
                appListRoot.commitExternalFolderDrop(drop.urls);
                drop.acceptProposedAction();
                return;
            }
            if (appListRoot) {
                appListRoot.resetExternalFolderDrag();
            }
            if (root.isFolderButton && drop.hasUrls) {
                for (let i = 0; i < drop.urls.length; i++) {
                    let p = FileUtils.trimFileProtocol(drop.urls[i].toString());
                    try { p = decodeURIComponent(p); } catch (e) {}
                    if (p && p !== root.folderPath) {
                        Quickshell.execDetached(["gio", "copy", p, root.folderPath]);
                    }
                }
                drop.acceptProposedAction();
                return;
            }
            if (root.isAppsButton && drop.hasUrls && drop.urls.length > 0) {
                let p = FileUtils.trimFileProtocol(drop.urls[0].toString());
                try { p = decodeURIComponent(p); } catch (e) {}
                if (p) {
                    folderDropCheckProcess.candidatePath = p;
                    folderDropCheckProcess.running = true;
                    drop.acceptProposedAction();
                    return;
                }
            }
            if (appToplevel && appToplevel.toplevels && appToplevel.toplevels.length > 0) {
                const target = appToplevel.toplevels[0];
                if (target) {
                    if (target.minimized) target.minimized = false;
                    target.activate();
                }
                drop.acceptProposedAction();
            } else if (root.desktopEntry) {
                root.desktopEntry.execute();
            }
        }
    }

    // Interactive mouse area: handles click, middle click, right click (context menu), window preview, and smooth drag reordering
    MouseArea {
        id: dragArea
        anchors.fill: parent
        enabled: !root.isSeparator
        hoverEnabled: true
        preventStealing: true
        acceptedButtons: Qt.LeftButton | Qt.MiddleButton | Qt.RightButton

        property real startMouseX: 0
        property real startMouseY: 0

        onEntered: {
            if (appListRoot) {
                appListRoot.lastHoveredButton = root;
                appListRoot.buttonHovered = !root.isDragging && (appListRoot.dragSourceIndex === -1);
            }
            if (appToplevel && appToplevel.toplevels && appToplevel.toplevels.length > 0) {
                lastFocused = appToplevel.toplevels.length - 1;
            }
        }

        onExited: {
            if (appListRoot && appListRoot.lastHoveredButton === root) {
                appListRoot.buttonHovered = false;
            }
        }

        onPressed: mouse => {
            root.down = true;
            if (root.isSquircleMode && contentLoader.item) {
                contentLoader.item.triggerSquircleRipple(mouse.x, mouse.y);
            } else if (root.rippleEnabled) {
                root.startRipple(mouse.x, mouse.y);
            }
            if (mouse.button === Qt.LeftButton) {
                root.isDragging = false;
                root.isDraggedOutside = false;
                root.dragVisualX = 0;
                dragArea.startMouseX = mouse.x;
                dragArea.startMouseY = mouse.y;
                popAnim.stop();
                quickSnapAnim.stop();
                pressAnim.start();
            }
        }

        onPositionChanged: mouse => {
            if (!(mouse.buttons & Qt.LeftButton)) return;
            if (root.delegateIndex < 0) return;

            var dx = mouse.x - dragArea.startMouseX;
            var dy = mouse.y - dragArea.startMouseY;

            if (!root.isDragging) {
                if (Math.hypot(dx, dy) > 6) {
                    root.down = false;
                    if (root.isSquircleMode && contentLoader.item) {
                        contentLoader.item.fadeSquircleRipple();
                    } else {
                        root.endRipple();
                    }
                    pressAnim.stop();
                    root.iconAnimY = 0;
                    root.iconAnimScale = 1.0;
                    root.isDragging = true;
                    root.isDraggedOutside = false;
                    if (appListRoot) {
                        appListRoot.buttonHovered = false;
                        appListRoot.startDrag(root.appId, root.delegateIndex);
                    }
                }
            }

            if (root.isDragging) {
                root.dragVisualX = dx;

                if (appListRoot) {
                    const ptInList = root.mapToItem(appListRoot, mouse.x, mouse.y);
                    const outside = ptInList.y < -26 || ptInList.y > appListRoot.height + 26
                                 || ptInList.x < -38 || ptInList.x > appListRoot.width + 38;
                    root.isDraggedOutside = outside;

                    // Compute exact 2D floating icon center relative to screen
                    const dockWin = root.QsWindow?.window;
                    const scr = dockWin?.screen;
                    const ptInWin = contentLoader.mapToItem(null, contentLoader.width / 2 + dx, contentLoader.height / 2 + dy);
                    const scrW = scr ? scr.width : (dockWin ? dockWin.width : 1920);
                    const scrH = scr ? scr.height : (dockWin ? dockWin.height : 1080);
                    const sx = (dockWin ? (scrW - dockWin.width) / 2 : 0) + ptInWin.x;
                    const sy = (dockWin ? (scrH - dockWin.height) : 0) + ptInWin.y;
                    const iconSrc = root.isFolderButton
                        ? Quickshell.iconPath(root.folderIconName, "folder")
                        : Quickshell.iconPath(AppSearch.guessIcon(root.appId), "image-missing");
                    const canRemove = !root.isAppsButton && TaskbarApps.isPinned(root.appId);
                    appListRoot.updateDragFloating(outside, sx, sy, iconSrc, root.isAppsButton, canRemove);

                    if (!outside) {
                        // Slot width with hysteresis deadband
                        const slotWidth = root.slotWidth;
                        var currentTarget = appListRoot.dragTargetIndex >= 0 ? appListRoot.dragTargetIndex : root.delegateIndex;
                        var currentSlotDelta = currentTarget - root.delegateIndex;
                        var rawDelta = dx / slotWidth;
                        var newDelta = currentSlotDelta;
                        if (rawDelta > currentSlotDelta + 0.58) {
                            newDelta = Math.floor(rawDelta + 0.42);
                        } else if (rawDelta < currentSlotDelta - 0.58) {
                            newDelta = Math.ceil(rawDelta - 0.42);
                        }
                        var targetIdx = root.delegateIndex + newDelta;
                        appListRoot.updateDragTarget(Math.max(0, Math.min(appListRoot.totalAppCount - 1, targetIdx)));
                    }
                }
            }
        }

        onReleased: mouse => {
            root.down = false;
            if (root.isSquircleMode && contentLoader.item) {
                contentLoader.item.fadeSquircleRipple();
            } else {
                root.endRipple();
            }
            if (mouse.button === Qt.RightButton) {
                pressAnim.stop();
                popAnim.stop();
                quickSnapAnim.stop();
                root.iconAnimY = 0;
                root.iconAnimScale = 1.0;
                if (appListRoot) {
                    appListRoot.openContextMenuForButton(root);
                }
                return;
            }
            if (mouse.button === Qt.MiddleButton) {
                pressAnim.stop();
                if (root.isRunningApp) {
                    popAnim.start();
                } else {
                    quickSnapAnim.start();
                }
                if (root.isAppsButton) {
                    root.handleAppClick();
                } else if (root.isFolderButton) {
                    Quickshell.execDetached(["xdg-open", root.folderPath]);
                } else {
                    root.desktopEntry?.execute();
                }
                return;
            }
            if (mouse.button === Qt.LeftButton) {
                if (root.isDragging) {
                    const canRemove = !root.isAppsButton && TaskbarApps.isPinned(root.appId);
                    if (root.isDraggedOutside && canRemove) {
                        const listRoot = appListRoot;
                        const removeId = root.appId;
                        root.isDragging = false;
                        root.isDraggedOutside = false;
                        root.dragVisualX = 0;
                        root.iconAnimScale = 1.0;
                        root.iconAnimY = 0;
                        if (listRoot) {
                            listRoot.suppressListTransitions = true;
                            listRoot.triggerDragPoof();
                        }
                        TaskbarApps.unpinApp(removeId);
                        if (listRoot) {
                            listRoot.endDrag(false);
                            Qt.callLater(() => { listRoot.suppressListTransitions = false; });
                        }
                        return;
                    }

                    const wasOutside = root.isDraggedOutside;
                    root.isDragging = false;
                    root.isDraggedOutside = false;
                    root.dragVisualX = 0;
                    root.iconAnimScale = 1.0;
                    root.iconAnimY = 0;

                    if (appListRoot) {
                        const from = appListRoot.dragSourceIndex;
                        const to = (!wasOutside && appListRoot.dragTargetIndex >= 0)
                            ? appListRoot.dragTargetIndex
                            : from;
                        const commit = (from !== -1 && to !== -1 && from !== to);
                        const slotWidth = root.slotWidth;
                        const dockWin = root.QsWindow?.window;
                        const scr = dockWin?.screen;
                        const ptInWin = contentLoader.mapToItem(null, contentLoader.width / 2 + (to - from) * slotWidth, contentLoader.height / 2);
                        const scrW = scr ? scr.width : (dockWin ? dockWin.width : 1920);
                        const scrH = scr ? scr.height : (dockWin ? dockWin.height : 1080);
                        const tx = (dockWin ? (scrW - dockWin.width) / 2 : 0) + ptInWin.x;
                        const ty = (dockWin ? (scrH - dockWin.height) : 0) + ptInWin.y;
                        appListRoot.triggerDragSnap(tx, ty, commit);
                    }
                    return;
                }
                pressAnim.stop();
                if (root.isRunningApp) {
                    popAnim.start();
                } else {
                    quickSnapAnim.start();
                }
                root.handleAppClick();
            }
        }

        onCanceled: {
            root.down = false;
            if (root.isSquircleMode && contentLoader.item) {
                contentLoader.item.fadeSquircleRipple();
            } else {
                root.endRipple();
            }
            pressAnim.stop();
            popAnim.stop();
            quickSnapAnim.stop();
            dropAnim.stop();
            root.iconAnimY = 0;
            root.iconAnimScale = 1.0;
            if (root.isDragging) {
                root.isDragging = false;
                root.isDraggedOutside = false;
                root.dragVisualX = 0;
                if (appListRoot) {
                    appListRoot.clearDragOutside();
                    appListRoot.endDrag(false);
                }
            }
        }
    }

    // Taskbar interaction behavior (Windows 11 style)
    function handleAppClick() {
        if (root.isFolderButton) {
            if (appListRoot) {
                appListRoot.toggleFolderPopup(root);
            }
            return;
        }

        if (appListRoot) {
            appListRoot.closeFolderPopup();
        }

        if (root.isAppsButton) {
            Quickshell.execDetached(["qs", "-c", "ii", "ipc", "call", "search", "appsToggle"]);
            return;
        }

        if (!appToplevel || appToplevel.toplevels.length === 0) {
            root.desktopEntry?.execute();
            return;
        }

        // Multiple windows: in Windows 11, clicking opens the preview popup
        if (appToplevel.toplevels.length > 1) {
            if (appListRoot) {
                appListRoot.lastHoveredButton = root;
                if (!appListRoot.buttonHovered) {
                    appListRoot.buttonHovered = true;
                } else {
                    lastFocused = (lastFocused + 1) % appToplevel.toplevels.length;
                    appToplevel.toplevels[lastFocused].activate();
                }
            }
            return;
        }

        // Single window:
        if (root.appIsActive) {
            // Already active! Minimize window like Windows 11
            appToplevel.toplevels[0].minimized = true;
            return;
        }

        // Not active: activate / focus window
        appToplevel.toplevels[0].activate();
    }

    contentItem: Loader {
        id: contentLoader
        active: !isSeparator
        sourceComponent: Item {
            id: contentWrapper
            anchors.fill: parent
            z: root.isDragging ? 999 : 1
            opacity: root.isBeingDragged ? 0.0 : root.entranceOpacity

            function triggerSquircleRipple(mouseX, mouseY) {
                if (squircleTileLoader.item) {
                    const localX = mouseX - (root.width - tileContainer.width) / 2;
                    const localY = mouseY - (root.height - tileContainer.height) / 2;
                    squircleTileLoader.item.triggerRipple(localX, localY);
                }
            }

            function fadeSquircleRipple() {
                if (squircleTileLoader.item) {
                    squircleTileLoader.item.fadeRipple();
                }
            }

            transform: [
                Translate {
                    x: root.effectiveShiftX

                    Behavior on x {
                        enabled: !root.isDragging && !(appListRoot?.suppressListTransitions ?? false)
                        NumberAnimation {
                            duration: 140
                            easing.type: Easing.OutCubic
                        }
                    }
                },
                Translate {
                    y: root.entranceY
                },
                Scale {
                    origin.x: contentWrapper.width / 2
                    origin.y: contentWrapper.height
                    xScale: root.entranceScale
                    yScale: root.entranceScale
                }
            ]

            // Tile container: squishes down into taskbar baseline and pops back up
            Item {
                id: tileContainer
                anchors.centerIn: parent
                anchors.verticalCenterOffset: root.iconAnimY - (root.isSquircleMode && (root.hasWindows || root.isFolderOpen || root.hasProgress) ? (2 * root.dockScale) : 0)
                width: root.isSquircleMode ? root.tileSize : root.iconSize
                height: root.isSquircleMode ? root.tileSize : root.iconSize
                scale: root.iconAnimScale

                // Squircle tile loader (recreates freshly on toggle so blur never disappears)
                Loader {
                    id: squircleTileLoader
                    anchors.fill: parent
                    active: root.isSquircleMode && !root.isSeparator
                    visible: active

                    sourceComponent: Rectangle {
                        id: squircleBackdrop
                        anchors.fill: parent
                        radius: root.squircleRadius
                        color: "transparent"
                        border.width: root.isFolderOpen ? 1.5 : 1
                        border.color: root.isFolderOpen
                            ? Appearance.colors.colPrimary
                            : ColorUtils.transparentize(Appearance.colors.colOnLayer0, 0.89)

                        layer.enabled: true
                        layer.effect: OpacityMask {
                            maskSource: Rectangle {
                                width: squircleBackdrop.width
                                height: squircleBackdrop.height
                                radius: squircleBackdrop.radius
                            }
                        }

                        // Scaled backdrop icon source for blur (hidden via ShaderEffectSource.hideSource)
                        IconImage {
                            id: backdropIcon
                            anchors.centerIn: parent
                            width: parent.width * 1.45
                            height: parent.height * 1.45
                            implicitSize: 96
                            mipmap: true
                            smooth: true
                            source: root.isFolderButton ? Quickshell.iconPath(root.folderIconName, "folder") : Quickshell.iconPath(AppSearch.guessIcon(root.appId), "image-missing")
                            visible: !root.isAppsButton
                        }

                        Rectangle {
                            id: backdropAppsRect
                            anchors.fill: parent
                            visible: root.isAppsButton
                            color: Appearance.colors.colPrimary
                        }

                        ShaderEffectSource {
                            id: backdropBlurSource
                            sourceItem: root.isAppsButton ? backdropAppsRect : backdropIcon
                            hideSource: true
                            live: true
                            visible: false
                        }

                        // Subtle translucent base (10% opacity)
                        Rectangle {
                            anchors.fill: parent
                            color: ColorUtils.transparentize(Appearance.colors.colOnLayer0, 0.90)
                        }

                        // Soft blurred colored ambient background from icon
                        FastBlur {
                            anchors.fill: parent
                            anchors.margins: -12
                            source: backdropBlurSource
                            radius: 64
                            opacity: 0.36
                        }

                        // Hover highlight
                        Rectangle {
                            anchors.fill: parent
                            color: (!root.isBeingDragged && root.isHovered)
                                ? ColorUtils.transparentize(Appearance.colors.colOnLayer0, 0.92)
                                : "transparent"
                            Behavior on color {
                                ColorAnimation { duration: 120 }
                            }
                        }

                        // Squircle ripple layer (strictly clipped by squircle radius)
                        Item {
                            id: squircleRippleContainer
                            anchors.fill: parent

                            Rectangle {
                                id: squircleRippleCircle
                                property real centerX: 0
                                property real centerY: 0
                                property real targetRadius: 46
                                x: centerX - width / 2
                                y: centerY - height / 2
                                width: 0
                                height: width
                                radius: width / 2
                                color: ColorUtils.transparentize(Appearance.colors.colOnLayer0, 0.88)
                                opacity: 0

                                ParallelAnimation {
                                    id: squircleRippleAnim
                                    NumberAnimation {
                                        target: squircleRippleCircle
                                        property: "width"
                                        from: 0
                                        to: squircleRippleCircle.targetRadius * 2
                                        duration: 260
                                        easing.type: Easing.OutCubic
                                    }
                                    NumberAnimation {
                                        target: squircleRippleCircle
                                        property: "opacity"
                                        from: 0.22
                                        to: 0.22
                                        duration: 30
                                    }
                                }

                                NumberAnimation {
                                    id: squircleRippleFade
                                    target: squircleRippleCircle
                                    property: "opacity"
                                    to: 0
                                    duration: 180
                                    easing.type: Easing.OutQuad
                                }
                            }
                        }

                        function triggerRipple(localX, localY) {
                            squircleRippleCircle.centerX = localX;
                            squircleRippleCircle.centerY = localY;
                            squircleRippleFade.stop();
                            squircleRippleAnim.restart();
                        }

                        function fadeRipple() {
                            squircleRippleFade.restart();
                        }
                    }
                }

                // 3. Foreground sharp, vibrant icon
                Item {
                    id: iconWrapper
                    anchors.centerIn: parent
                    width: root.isSquircleMode ? root.squircleIconSize : root.iconSize
                    height: root.isSquircleMode ? root.squircleIconSize : root.iconSize

                    Loader {
                        anchors.centerIn: parent
                        active: root.isAppsButton
                        sourceComponent: MaterialSymbol {
                            anchors.centerIn: parent
                            horizontalAlignment: Text.AlignHCenter
                            iconSize: root.tileSize * (root.isSquircleMode ? 0.57 : 0.52)
                            text: "apps"
                            color: Appearance.colors.colOnLayer0
                        }
                    }

                    Loader {
                        id: iconImageLoader
                        anchors.fill: parent
                        active: !root.isSeparator && !root.isAppsButton
                        sourceComponent: IconImage {
                            source: root.isFolderButton ? Quickshell.iconPath(root.folderIconName, "folder") : Quickshell.iconPath(AppSearch.guessIcon(root.appId), "image-missing")
                            implicitSize: 96
                            mipmap: true
                            smooth: true
                        }
                    }

                    Loader {
                        active: !root.isSquircleMode && Config.options.dock.monochromeIcons && !root.isAppsButton
                        anchors.fill: parent
                        sourceComponent: Item {
                            Desaturate {
                                id: desaturatedIcon
                                visible: false
                                anchors.fill: parent
                                source: iconImageLoader
                                desaturation: 0.8
                            }
                            ColorOverlay {
                                anchors.fill: desaturatedIcon
                                source: desaturatedIcon
                                color: ColorUtils.transparentize(Appearance.colors.colPrimary, 0.9)
                            }
                        }
                    }
                }
            }

        }
    }

    // Bottom Indicators: macOS dot in squircle mode, original Windows 11 marks in normal mode
    Item {
        id: bottomIndicatorArea
        visible: !root.isSeparator && (root.hasProgress || root.hasWindows || root.isFolderOpen)
        anchors {
            bottom: parent.bottom
            bottomMargin: (root.isSquircleMode ? 2 : 6.5) * root.dockScale
            horizontalCenter: parent.horizontalCenter
        }
        height: (root.isSquircleMode ? 5 : 3) * root.dockScale
        implicitHeight: height
        implicitWidth: root.hasProgress ? progressTrack.width : (root.isSquircleMode ? macosDotContainer.implicitWidth : windowDotsRow.implicitWidth)
        z: 2
        opacity: root.isBeingDragged ? 0.0 : root.entranceOpacity

        transform: [
            Translate {
                x: root.effectiveShiftX

                Behavior on x {
                    enabled: !root.isDragging && !(appListRoot?.suppressListTransitions ?? false)
                    NumberAnimation {
                        duration: 140
                        easing.type: Easing.OutCubic
                    }
                }
            },
            Translate {
                y: root.entranceY
            }
        ]

        // --- PROGRESS TRACK: Solid clean track, NO borders ---
        Rectangle {
            id: progressTrack
            anchors.centerIn: parent
            width: 32 * root.dockScale
            height: 3.5 * root.dockScale
            radius: height / 2
            color: Appearance.colors.colLayer2
            clip: true
            opacity: root.hasProgress ? 1.0 : 0.0
            visible: opacity > 0

            Behavior on opacity {
                NumberAnimation { duration: 160 }
            }

            // Determinate Progress Fill (when % exists)
            Rectangle {
                id: progressFill
                visible: !root.isIndeterminate
                anchors {
                    left: parent.left
                    top: parent.top
                    bottom: parent.bottom
                }
                radius: 1.75
                color: Appearance.colors.colPrimary
                width: Math.max(parent.height, parent.width * root.progressFraction)

                Behavior on width {
                    NumberAnimation {
                        duration: 200
                        easing.type: Easing.OutCubic
                    }
                }
            }

            // Indeterminate Progress Runner (when task is active without %)
            Rectangle {
                id: progressRunner
                visible: root.isIndeterminate
                anchors {
                    top: parent.top
                    bottom: parent.bottom
                }
                width: 10 * root.dockScale
                radius: height / 2
                color: Appearance.colors.colPrimary

                NumberAnimation on x {
                    running: root.hasProgress && root.isIndeterminate
                    loops: Animation.Infinite
                    from: -progressRunner.width
                    to: progressTrack.width
                    duration: 900
                    easing.type: Easing.InOutSine
                }
            }
        }

        // --- SQUIRCLE MODE: macOS-style single dot ---
        Item {
            id: macosDotContainer
            anchors.centerIn: parent
            implicitWidth: macosDot.implicitWidth
            implicitHeight: macosDot.implicitHeight
            opacity: root.hasProgress ? 0.0 : 1.0
            visible: root.isSquircleMode && opacity > 0 && (root.hasWindows || root.isFolderOpen)

            Behavior on opacity {
                NumberAnimation { duration: 160 }
            }

            Rectangle {
                id: macosDot
                anchors.centerIn: parent
                readonly property bool activeDot: root.appIsActive || root.isFolderOpen
                implicitWidth: (activeDot ? 5 : 4) * root.dockScale
                implicitHeight: implicitWidth
                radius: width / 2
                color: activeDot
                    ? Appearance.colors.colPrimary
                    : ColorUtils.transparentize(Appearance.colors.colOnLayer0, 0.35)

                Behavior on implicitWidth {
                    NumberAnimation {
                        duration: 160
                        easing.type: Easing.OutCubic
                    }
                }
                Behavior on color {
                    ColorAnimation { duration: 160 }
                }
            }
        }

        // --- NORMAL MODE: Original Windows 11 folder bar & window marks ---
        Rectangle {
            visible: !root.isSquircleMode && root.isFolderOpen && !root.hasProgress
            anchors.centerIn: parent
            width: 16 * root.dockScale
            height: 3 * root.dockScale
            radius: height / 2
            color: Appearance.colors.colPrimary
        }

        RowLayout {
            id: windowDotsRow
            anchors.centerIn: parent
            spacing: 3 * root.dockScale
            opacity: root.hasProgress ? 0.0 : 1.0
            visible: !root.isSquircleMode && opacity > 0 && root.hasWindows

            Behavior on opacity {
                NumberAnimation { duration: 160 }
            }

            Repeater {
                model: Math.min(appToplevel?.toplevels?.length ?? 0, 3)
                delegate: Rectangle {
                    required property int index
                    readonly property var toplevel: appToplevel?.toplevels ? appToplevel.toplevels[index] : null
                    readonly property bool isWindowActive: toplevel?.activated ?? false
                    readonly property bool isThisAppActive: isWindowActive || (root.appIsActive && (appToplevel?.toplevels?.length ?? 0) === 1)

                    implicitHeight: 3 * root.dockScale
                    implicitWidth: (isThisAppActive ? 16 : 6) * root.dockScale
                    radius: implicitHeight / 2

                    color: isThisAppActive
                        ? Appearance.colors.colPrimary
                        : ColorUtils.transparentize(Appearance.colors.colOnLayer0, 0.45)

                    Behavior on implicitWidth {
                        NumberAnimation {
                            duration: 180
                            easing.type: Easing.OutCubic
                        }
                    }
                    Behavior on color {
                        ColorAnimation { duration: 160 }
                    }
                }
            }
        }
    }
}
