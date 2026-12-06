pragma ComponentBehavior: Bound
import Qt5Compat.GraphicalEffects
import QtQuick
import QtQuick.Layouts
import Quickshell
import Quickshell.Io
import Quickshell.Widgets
import Quickshell.Wayland
import qs.services
import qs.modules.common
import qs.modules.common.widgets
import qs.modules.common.functions

Item {
    id: root
    property real maxWindowPreviewHeight: 200
    property real maxWindowPreviewWidth: 300
    property real windowControlsHeight: 30
    property real buttonPadding: 5

    property Item lastHoveredButton: null
    property bool buttonHovered: false
    readonly property Item activeFolderButton: folderPopup.show ? folderPopup.targetButton : null
    property bool requestDockShow: previewPopup.show || contextMenu.show || folderPopup.show || externalFolderDragActive || dragSourceIndex !== -1

    // Staggered staircase entrance animation active only during initial startup
    property bool startupStaggerActive: true
    Timer {
        interval: 1200
        running: true
        onTriggered: root.startupStaggerActive = false
    }

    // Smooth 2D drag-and-drop reordering + drag-outside-to-remove state
    property string draggingAppId: ""
    property int dragSourceIndex: -1
    property int dragTargetIndex: -1
    readonly property var dockEntries: TaskbarApps.apps.filter(a => (a?.appId ?? "").toLowerCase() !== "apps")
    readonly property int totalAppCount: dockEntries.length

    property bool dragFloatingActive: false
    property bool dragOutsideDock: false
    property real dragOverlayScreenX: 0
    property real dragOverlayScreenY: 0
    property string dragOutsideIconSource: ""
    property bool dragOutsideIsApps: false
    property bool dragOutsideCanRemove: false
    property bool dragPoofActive: false
    property bool dragSnapActive: false
    property bool _snapCommitPending: false
    property real poofScale: 1.0
    property real poofOpacity: 1.0

    function startDrag(appId, index) {
        dragPoofAnim.stop();
        dragSnapAnim.stop();
        dragPoofActive = false;
        dragSnapActive = false;
        _snapCommitPending = false;
        dragOutsideDock = false;
        draggingAppId = appId;
        dragSourceIndex = index;
        dragTargetIndex = index;
    }

    function updateDragTarget(targetIndex) {
        if (targetIndex >= 0 && targetIndex < totalAppCount && targetIndex !== dragTargetIndex) {
            dragTargetIndex = targetIndex;
        }
    }

    function updateDragFloating(outside, screenX, screenY, iconSource, isApps, canRemove) {
        dragOutsideDock = outside;
        dragOverlayScreenX = screenX;
        dragOverlayScreenY = screenY;
        dragOutsideIconSource = iconSource;
        dragOutsideIsApps = isApps;
        dragOutsideCanRemove = outside && canRemove;
        dragFloatingActive = true;
    }

    function clearDragOutside() {
        if (!dragPoofActive && !dragSnapActive) {
            dragOutsideDock = false;
            dragFloatingActive = false;
        }
    }

    function triggerDragPoof() {
        dragSnapAnim.stop();
        dragSnapActive = false;
        dragFloatingActive = false;
        dragPoofActive = true;
        poofScale = 0.96;
        poofOpacity = 0.92;
        dragPoofAnim.restart();
    }

    function triggerDragSnap(targetX, targetY, commitReorder) {
        dragPoofAnim.stop();
        dragPoofActive = false;
        dragOutsideDock = false;
        dragFloatingActive = true;
        dragSnapActive = true;
        _snapCommitPending = commitReorder;
        dragSnapXAnim.from = dragOverlayScreenX;
        dragSnapXAnim.to = targetX;
        dragSnapYAnim.from = dragOverlayScreenY;
        dragSnapYAnim.to = targetY;
        dragSnapAnim.restart();
    }

    ParallelAnimation {
        id: dragSnapAnim
        NumberAnimation {
            id: dragSnapXAnim
            target: root
            property: "dragOverlayScreenX"
            duration: 120
            easing.type: Easing.OutCubic
        }
        NumberAnimation {
            id: dragSnapYAnim
            target: root
            property: "dragOverlayScreenY"
            duration: 120
            easing.type: Easing.OutCubic
        }
        onFinished: {
            const commit = root._snapCommitPending;
            root.dragSnapActive = false;
            root.dragFloatingActive = false;
            root._snapCommitPending = false;
            root.endDrag(commit);
        }
    }

    ParallelAnimation {
        id: dragPoofAnim
        NumberAnimation {
            target: root
            property: "poofScale"
            from: 0.96
            to: 0.25
            duration: 160
            easing.type: Easing.InBack
        }
        NumberAnimation {
            target: root
            property: "poofOpacity"
            from: 0.92
            to: 0.0
            duration: 150
            easing.type: Easing.InQuad
        }
        onFinished: {
            root.dragPoofActive = false;
            root.dragOutsideDock = false;
            root.dragFloatingActive = false;
        }
    }

    function endDrag(commit) {
        dragSnapAnim.stop();
        dragSnapActive = false;
        _snapCommitPending = false;
        const from = dragSourceIndex;
        const to = dragTargetIndex;
        if (commit && from !== -1 && to !== -1 && from !== to) {
            const entries = root.dockEntries;
            if (from < entries.length && to < entries.length) {
                const realFrom = TaskbarApps.apps.indexOf(entries[from]);
                const realTo = TaskbarApps.apps.indexOf(entries[to]);
                if (realFrom !== -1 && realTo !== -1) {
                    TaskbarApps.reorderApp(realFrom, realTo);
                }
            }
        }
        draggingAppId = "";
        dragSourceIndex = -1;
        dragTargetIndex = -1;
        if (!dragPoofActive) {
            dragOutsideDock = false;
            dragFloatingActive = false;
        }
    }

    readonly property real slotWidth: ((Config.options?.dock.squircleTiles ? 44 : 46) * root.dockScale) + listView.spacing

    // External folder drag-to-pin state (icons slide apart to show insertion slot)
    property bool externalFolderDragActive: false
    property bool externalDragChecking: false
    property string externalFolderCandidatePath: ""
    property int externalFolderInsertIndex: -1
    property real _pendingExternalDragX: 0

    function _extractSinglePath(urls) {
        if (!urls || urls.length !== 1) return "";
        let p = FileUtils.trimFileProtocol(urls[0].toString());
        try { p = decodeURIComponent(p); } catch (e) {}
        if (p.length > 1 && p.endsWith("/")) p = p.slice(0, -1);
        return p;
    }

    function _pinnedBounds() {
        const apps = root.dockEntries;
        let maxIdx = apps.length;
        for (let i = 0; i < apps.length; i++) {
            if (apps[i].appId === "SEPARATOR") {
                maxIdx = i;
                break;
            }
        }
        return { min: 0, max: maxIdx };
    }

    function updateExternalFolderInsertIndex(localX) {
        const bounds = _pinnedBounds();
        const sw = root.slotWidth;
        if (sw <= 0) {
            externalFolderInsertIndex = bounds.max;
            return;
        }
        const cur = externalFolderInsertIndex;
        let idx;
        if (cur >= 0) {
            const gapLeft = cur * sw - 6;
            const gapRight = (cur + 1) * sw + 6;
            if (localX >= gapLeft && localX <= gapRight) {
                idx = cur;
            } else if (localX < gapLeft) {
                idx = Math.floor(localX / sw + 0.5);
            } else {
                idx = Math.floor((localX - sw) / sw + 0.5);
            }
        } else {
            idx = Math.floor(localX / sw + 0.5);
        }
        externalFolderInsertIndex = Math.max(bounds.min, Math.min(bounds.max, idx));
    }

    function handleExternalDragEnter(drag, localX) {
        externalDragExitTimer.stop();
        _pendingExternalDragX = localX;
        if (!drag || !drag.hasUrls) return;
        const path = _extractSinglePath(drag.urls);
        if (!path) {
            if (externalFolderDragActive) resetExternalFolderDrag();
            return;
        }
        if (externalFolderDragActive && externalFolderCandidatePath === path) {
            updateExternalFolderInsertIndex(localX);
            return;
        }
        externalFolderCandidatePath = path;
        externalDragChecking = true;
        externalFolderCheckProcess.running = false;
        externalFolderCheckProcess.candidatePath = path;
        externalFolderCheckProcess.running = true;
    }

    function handleExternalDragMove(localX) {
        externalDragExitTimer.stop();
        _pendingExternalDragX = localX;
        if (externalFolderDragActive) {
            updateExternalFolderInsertIndex(localX);
        }
    }

    function handleExternalDragExit() {
        externalDragExitTimer.restart();
    }

    function resetExternalFolderDrag() {
        externalDragExitTimer.stop();
        externalFolderDragActive = false;
        externalDragChecking = false;
        externalFolderCandidatePath = "";
        externalFolderInsertIndex = -1;
    }

    function commitExternalFolderDrop(urls) {
        const path = externalFolderCandidatePath || _extractSinglePath(urls);
        const idx = externalFolderInsertIndex;
        resetExternalFolderDrag();
        if (path) {
            let realIdx = -1;
            const entries = root.dockEntries;
            if (idx >= 0) {
                if (idx < entries.length) {
                    const found = TaskbarApps.apps.indexOf(entries[idx]);
                    realIdx = found !== -1 ? found : TaskbarApps.apps.length;
                } else {
                    realIdx = TaskbarApps.apps.length;
                }
            }
            TaskbarApps.pinFolder(path, realIdx);
        }
    }

    Process {
        id: externalFolderCheckProcess
        property string candidatePath: ""
        command: ["test", "-d", candidatePath]
        onExited: (exitCode) => {
            root.externalDragChecking = false;
            if (exitCode === 0 && candidatePath !== "" && candidatePath === root.externalFolderCandidatePath) {
                root.externalFolderDragActive = true;
                root.buttonHovered = false;
                previewPopup.show = false;
                root.updateExternalFolderInsertIndex(root._pendingExternalDragX);
            } else if (candidatePath === root.externalFolderCandidatePath) {
                root.externalFolderDragActive = false;
                root.externalFolderCandidatePath = "";
                root.externalFolderInsertIndex = -1;
            }
        }
    }

    Timer {
        id: externalDragExitTimer
        interval: 60
        repeat: false
        onTriggered: root.resetExternalFolderDrag()
    }

    function getVisualShift(index) {
        if (externalFolderDragActive && externalFolderInsertIndex >= 0) {
            return index >= externalFolderInsertIndex ? root.slotWidth : 0;
        }
        if (dragSourceIndex !== -1 && dragOutsideDock) {
            if (index > dragSourceIndex) return -root.slotWidth;
            return 0;
        }
        if (dragSourceIndex === -1 || dragTargetIndex === -1 || index === dragSourceIndex) {
            return 0;
        }
        const slotWidth = root.slotWidth;
        if (dragSourceIndex < dragTargetIndex) {
            if (index > dragSourceIndex && index <= dragTargetIndex) {
                return -slotWidth;
            }
        } else if (dragSourceIndex > dragTargetIndex) {
            if (index >= dragTargetIndex && index < dragSourceIndex) {
                return slotWidth;
            }
        }
        return 0;
    }

    property bool suppressListTransitions: false
    property var dockScope: null
    property bool resizingDock: false
    readonly property bool isResizingDock: dockScope ? dockScope.isResizingDock : resizingDock
    readonly property real effectiveDockHeight: dockScope ? dockScope.effectiveDockHeight : (Config.options?.dock.height ?? 56)
    readonly property real dockScale: effectiveDockHeight / 56.0
    readonly property real computedContentWidth: {
        const entries = root.dockEntries;
        const hasPinned = (Config.options?.dock.pinnedApps?.length ?? 0) > 0;
        const squircle = Config.options?.dock.squircleTiles ?? false;
        const iconW = (squircle ? 44 : 46) * root.dockScale;
        const sepW = 9 * root.dockScale;
        let total = 0;
        let visibleCount = 0;
        for (let i = 0; i < entries.length; i++) {
            const isSep = entries[i]?.appId === "SEPARATOR";
            if (isSep && !hasPinned) continue;
            total += isSep ? sepW : iconW;
            visibleCount++;
        }
        if (visibleCount > 1) {
            total += (visibleCount - 1) * listView.spacing;
        }
        return total;
    }

    Layout.fillHeight: true
    implicitWidth: Math.max(0, (root.isResizingDock ? root.computedContentWidth : listView.contentWidth) + (root.externalFolderDragActive ? root.slotWidth : 0) - (root.dragOutsideDock && root.dragSourceIndex !== -1 ? root.slotWidth : 0))

    Behavior on implicitWidth {
        enabled: !root.isResizingDock
        animation: Appearance.animation.elementMoveFast.numberAnimation.createObject(this)
    }

    function popupCenterXForButton(button) {
        if (!button || !root.QsWindow)
            return 0;
        return root.QsWindow.mapFromItem(button, button.width / 2, 0).x;
    }

    function openContextMenuForButton(button) {
        folderPopup.close();
        contextMenu.openForButton(button);
    }

    function toggleFolderPopup(button) {
        contextMenu.close();
        root.buttonHovered = false;
        previewPopup.show = false;
        folderPopup.openForButton(button);
    }

    function closeFolderPopup() {
        folderPopup.close();
    }

    Transition {
        id: removeTransition
        ParallelAnimation {
            NumberAnimation {
                properties: "y,entranceY"
                to: 40
                duration: 220
                easing.type: Easing.InCubic
            }
            NumberAnimation {
                properties: "opacity,entranceOpacity"
                to: 0.0
                duration: 180
                easing.type: Easing.InCubic
            }
            NumberAnimation {
                properties: "scale,entranceScale"
                to: 0.88
                duration: 220
                easing.type: Easing.InCubic
            }
        }
    }

    Transition {
        id: displacedTransition
        NumberAnimation {
            property: "x"
            duration: 220
            easing.type: Easing.OutCubic
        }
    }

    ListView {
        id: listView
        spacing: 2 * root.dockScale
        orientation: ListView.Horizontal
        interactive: false
        boundsBehavior: Flickable.StopAtBounds
        anchors {
            left: parent.left
            top: parent.top
            bottom: parent.bottom
        }
        width: root.isResizingDock ? root.computedContentWidth : contentWidth
        implicitWidth: width

        model: ScriptModel {
            objectProp: "appId"
            values: root.dockEntries
        }
        remove: root.suppressListTransitions ? null : removeTransition
        displaced: root.suppressListTransitions ? null : displacedTransition

        delegate: DockAppButton {
            required property var modelData
            required property int index
            delegateIndex: index
            appToplevel: modelData
            appListRoot: root
            height: listView.height
            width: implicitWidth
        }
    }

    // Background DropArea across DockApps so gaps and expanded slot also track drags
    DropArea {
        id: dockAppsGapDropArea
        anchors.fill: parent
        z: -1
        onEntered: (drag) => {
            if (drag.hasUrls) drag.acceptProposedAction();
            root.handleExternalDragEnter(drag, drag.x);
        }
        onPositionChanged: (drag) => {
            if (drag.hasUrls) drag.acceptProposedAction();
            root.handleExternalDragMove(drag.x);
        }
        onExited: root.handleExternalDragExit()
        onDropped: (drop) => {
            if (root.externalFolderDragActive) {
                root.commitExternalFolderDrop(drop.urls);
                drop.acceptProposedAction();
            } else {
                root.resetExternalFolderDrag();
            }
        }
    }

    // Ghost placeholder inside the opened gap showing where the folder will be pinned
    Rectangle {
        id: folderDropPlaceholder
        readonly property bool squircle: Config.options?.dock.squircleTiles ?? false
        visible: opacity > 0.01
        opacity: (root.externalFolderDragActive && root.externalFolderInsertIndex >= 0) ? 1.0 : 0.0
        width: squircle ? 42 : 40
        height: squircle ? 42 : 40
        radius: squircle ? 14 : Appearance.rounding.small
        anchors.verticalCenter: parent.verticalCenter
        x: Math.max(0, root.externalFolderInsertIndex) * root.slotWidth + (root.slotWidth - width) / 2
        color: ColorUtils.transparentize(Appearance.colors.colPrimary, 0.85)
        border.width: 1.5
        border.color: ColorUtils.transparentize(Appearance.colors.colPrimary, 0.35)
        scale: opacity > 0.5 ? 1.0 : 0.8

        Behavior on opacity {
            NumberAnimation { duration: 130; easing.type: Easing.OutCubic }
        }
        Behavior on scale {
            NumberAnimation { duration: 140; easing.type: Easing.OutCubic }
        }
        Behavior on x {
            enabled: root.externalFolderDragActive
            NumberAnimation { duration: 140; easing.type: Easing.OutCubic }
        }

        MaterialSymbol {
            anchors.centerIn: parent
            text: "create_new_folder"
            iconSize: 20
            color: Appearance.colors.colPrimary
        }
    }

    DockContextMenu {
        id: contextMenu
    }

    // Transparent unclipped Overlay window so dragged dock icons can be thrown anywhere on screen
    PanelWindow {
        id: dragOverlayWindow
        screen: root.QsWindow?.window?.screen ?? null
        visible: (root.dragFloatingActive || root.dragPoofActive) && (root.QsWindow?.window?.screen ?? null) !== null
        WlrLayershell.layer: WlrLayer.Overlay
        WlrLayershell.exclusiveZone: -1
        WlrLayershell.namespace: "quickshell:overlay"
        anchors {
            top: true
            bottom: true
            left: true
            right: true
        }
        color: "transparent"
        mask: Region {}

        Item {
            id: floatingDragIcon
            readonly property bool squircle: Config.options?.dock.squircleTiles ?? false
            readonly property real dockHeight: Config.options?.dock.height ?? 56
            readonly property real baseTileSize: Math.round(dockHeight * 0.75)
            readonly property real squircleRadius: Math.round(baseTileSize * 0.24)
            readonly property real iconSize: floatingDragIcon.squircle ? Math.round(baseTileSize * 0.67) : Math.round(baseTileSize * 0.81)
            readonly property real tileSize: floatingDragIcon.squircle ? baseTileSize : iconSize
            width: tileSize
            height: tileSize
            x: root.dragOverlayScreenX - width / 2
            y: root.dragOverlayScreenY - height / 2
            scale: root.dragPoofActive ? root.poofScale : 1.0
            opacity: root.dragPoofActive ? root.poofOpacity : 1.0

            // Squircle backdrop matching DockAppButton
            Loader {
                anchors.fill: parent
                active: floatingDragIcon.squircle
                sourceComponent: Rectangle {
                    id: floatingSquircleBg
                    anchors.fill: parent
                    radius: floatingDragIcon.squircleRadius
                    color: "transparent"
                    border.width: 1
                    border.color: ColorUtils.transparentize(Appearance.colors.colOnLayer0, 0.89)
                    layer.enabled: true
                    layer.effect: OpacityMask {
                        maskSource: Rectangle {
                            width: floatingSquircleBg.width
                            height: floatingSquircleBg.height
                            radius: floatingSquircleBg.radius
                        }
                    }
                    IconImage {
                        id: floatingBackdropIcon
                        anchors.centerIn: parent
                        width: parent.width * 1.6
                        height: parent.height * 1.6
                        source: root.dragOutsideIconSource
                        visible: !root.dragOutsideIsApps && root.dragOutsideIconSource !== ""
                    }
                    Rectangle {
                        id: floatingBackdropApps
                        anchors.fill: parent
                        visible: root.dragOutsideIsApps
                        color: Appearance.colors.colPrimary
                    }
                    ShaderEffectSource {
                        id: floatingBlurSource
                        sourceItem: root.dragOutsideIsApps ? floatingBackdropApps : floatingBackdropIcon
                        hideSource: true
                        live: true
                        visible: false
                    }
                    Rectangle {
                        anchors.fill: parent
                        color: ColorUtils.transparentize(Appearance.colors.colOnLayer0, 0.90)
                    }
                    FastBlur {
                        anchors.fill: parent
                        anchors.margins: -12
                        source: floatingBlurSource
                        radius: 64
                        opacity: 0.36
                    }
                }
            }

            // Foreground icon + exact same monochrome effect as DockAppButton
            Item {
                anchors.centerIn: parent
                width: floatingDragIcon.iconSize
                height: floatingDragIcon.iconSize

                Loader {
                    id: floatingIconLoader
                    anchors.fill: parent
                    active: !root.dragOutsideIsApps && root.dragOutsideIconSource !== ""
                    sourceComponent: IconImage {
                        source: root.dragOutsideIconSource
                        implicitSize: floatingDragIcon.iconSize
                    }
                }

                Loader {
                    active: !floatingDragIcon.squircle && (Config.options?.dock.monochromeIcons ?? false) && !root.dragOutsideIsApps
                    anchors.fill: parent
                    sourceComponent: Item {
                        Desaturate {
                            id: floatingDesat
                            visible: false
                            anchors.fill: parent
                            source: floatingIconLoader
                            desaturation: 0.8
                        }
                        ColorOverlay {
                            anchors.fill: floatingDesat
                            source: floatingDesat
                            color: ColorUtils.transparentize(Appearance.colors.colPrimary, 0.9)
                        }
                    }
                }

                MaterialSymbol {
                    anchors.centerIn: parent
                    visible: root.dragOutsideIsApps
                    horizontalAlignment: Text.AlignHCenter
                    font.pixelSize: floatingDragIcon.squircle ? 24 : 22
                    iconSize: floatingDragIcon.squircle ? 24 : 22
                    text: "apps"
                    color: Appearance.colors.colOnLayer0
                }
            }

            // Small trash badge only when dragged outside dock bounds
            Rectangle {
                visible: root.dragOutsideCanRemove && !root.dragPoofActive
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                anchors.rightMargin: -5
                anchors.bottomMargin: -5
                width: 18
                height: 18
                radius: 9
                color: Appearance.m3colors.m3error
                border.width: 1.5
                border.color: Appearance.colors.colLayer0

                MaterialSymbol {
                    anchors.centerIn: parent
                    text: "delete"
                    iconSize: 12
                    color: Appearance.m3colors.m3onError
                }
            }
        }
    }

    DockFolderPopup {
        id: folderPopup
    }

    PopupWindow {
        id: previewPopup
        property var appTopLevel: root.lastHoveredButton?.appToplevel

        property bool shouldShow: (popupMouseArea.containsMouse || root.buttonHovered) && appTopLevel && appTopLevel.toplevels && appTopLevel.toplevels.length > 0 && root.dragSourceIndex === -1 && !contextMenu.show && !folderPopup.show && !root.externalFolderDragActive && !root.externalDragChecking

        property bool show: false
        property real cachedCenterX: 0

        Connections {
            target: root
            function onLastHoveredButtonChanged() {
                if (root.lastHoveredButton && root.QsWindow)
                    previewPopup.cachedCenterX = root.popupCenterXForButton(root.lastHoveredButton);
            }
            function onButtonHoveredChanged() {
                if (root.buttonHovered && root.lastHoveredButton && root.QsWindow)
                    previewPopup.cachedCenterX = root.popupCenterXForButton(root.lastHoveredButton);
                previewPopup.scheduleUpdate();
            }
        }

        onShouldShowChanged: {
            previewPopup.scheduleUpdate();
        }

        function scheduleUpdate() {
            if (shouldShow) {
                // If dragging over, open fast (150ms); otherwise wait 1000ms (or 80ms if already open)
                if (root.lastHoveredButton?.isDragOver) {
                    updateTimer.interval = 150;
                } else {
                    updateTimer.interval = previewPopup.show ? 80 : 1000;
                }
            } else {
                updateTimer.interval = 120;
            }
            updateTimer.restart();
        }

        Timer {
            id: updateTimer
            interval: 1000
            onTriggered: {
                previewPopup.show = previewPopup.shouldShow;
            }
        }

        anchor {
            window: root.QsWindow.window
            adjustment: PopupAdjustment.None
            gravity: Edges.Top | Edges.Right
            edges: Edges.Top | Edges.Left
        }

        visible: popupBackground.opacity > 0
        color: "transparent"
        implicitWidth: root.QsWindow.window?.width ?? 1
        implicitHeight: popupMouseArea.implicitHeight + root.windowControlsHeight + Appearance.sizes.elevationMargin * 2

        MouseArea {
            id: popupMouseArea
            anchors.bottom: parent.bottom
            implicitWidth: popupBackground.implicitWidth + Appearance.sizes.elevationMargin * 2
            implicitHeight: root.maxWindowPreviewHeight + root.windowControlsHeight + Appearance.sizes.elevationMargin * 2
            hoverEnabled: true
            x: previewPopup.cachedCenterX - width / 2

            StyledRectangularShadow {
                target: popupBackground
                opacity: previewPopup.show ? 1 : 0
                visible: opacity > 0
                Behavior on opacity {
                    animation: Appearance.animation.elementMoveFast.numberAnimation.createObject(this)
                }
            }

            Rectangle {
                id: popupBackground
                property real padding: 5
                opacity: previewPopup.show ? 1 : 0
                visible: opacity > 0
                Behavior on opacity {
                    animation: Appearance.animation.elementMoveFast.numberAnimation.createObject(this)
                }
                clip: true
                color: Appearance.m3colors.m3surfaceContainer
                radius: Appearance.rounding.normal
                anchors.bottom: parent.bottom
                anchors.bottomMargin: 0
                anchors.horizontalCenter: parent.horizontalCenter
                implicitHeight: previewRowLayout.implicitHeight + padding * 2
                implicitWidth: previewRowLayout.implicitWidth + padding * 2
                Behavior on implicitWidth {
                    animation: Appearance.animation.elementMoveFast.numberAnimation.createObject(this)
                }
                Behavior on implicitHeight {
                    animation: Appearance.animation.elementMoveFast.numberAnimation.createObject(this)
                }

                RowLayout {
                    id: previewRowLayout
                    anchors.centerIn: parent
                    Repeater {
                        model: ScriptModel {
                            values: previewPopup.appTopLevel?.toplevels ?? []
                        }
                        RippleButton {
                            id: windowButton
                            Layout.fillHeight: true
                            required property var modelData
                            padding: 0
                            middleClickAction: () => {
                                windowButton.modelData?.close();
                            }
                            onClicked: {
                                windowButton.modelData?.activate();
                            }

                            DropArea {
                                anchors.fill: parent
                                onEntered: (drag) => {
                                    drag.acceptProposedAction();
                                    if (windowButton.modelData) {
                                        if (windowButton.modelData.minimized)
                                            windowButton.modelData.minimized = false;
                                        windowButton.modelData.activate();
                                    }
                                }
                            }

                            contentItem: ColumnLayout {
                                implicitWidth: screencopyView.implicitWidth
                                implicitHeight: screencopyView.implicitHeight

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 5
                                    StyledText {
                                        Layout.margins: 5
                                        Layout.fillWidth: true
                                        font.pixelSize: Appearance.font.pixelSize.small
                                        text: windowButton.modelData?.title
                                        elide: Text.ElideRight
                                        color: Appearance.m3colors.m3onSurface
                                    }
                                    RippleButton {
                                        id: closeButton
                                        implicitWidth: root.windowControlsHeight
                                        implicitHeight: root.windowControlsHeight
                                        buttonRadius: Appearance.rounding.full
                                        contentItem: MaterialSymbol {
                                            anchors.centerIn: parent
                                            horizontalAlignment: Text.AlignHCenter
                                            text: "close"
                                            iconSize: Appearance.font.pixelSize.normal
                                            color: Appearance.m3colors.m3onSurface
                                        }
                                        onClicked: {
                                            windowButton.modelData?.close();
                                        }
                                    }
                                }
                                Item {
                                    Layout.fillWidth: true
                                    Layout.fillHeight: true
                                    implicitHeight: screencopyView.height
                                    implicitWidth: screencopyView.width
                                    ScreencopyView {
                                        id: screencopyView
                                        anchors.centerIn: parent
                                        captureSource: windowButton.modelData
                                        live: true
                                        paintCursor: true
                                        constraintSize: Qt.size(root.maxWindowPreviewWidth, root.maxWindowPreviewHeight)
                                        layer.enabled: true
                                        layer.effect: OpacityMask {
                                            maskSource: Rectangle {
                                                width: screencopyView.width
                                                height: screencopyView.height
                                                radius: Appearance.rounding.small
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
