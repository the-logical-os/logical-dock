pragma ComponentBehavior: Bound

import qs.modules.common
import qs.modules.common.functions
import qs.modules.common.widgets
import qs.services
import Qt.labs.folderlistmodel
import Qt5Compat.GraphicalEffects
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Quickshell
import Quickshell.Hyprland
import Quickshell.Io
import Quickshell.Widgets

PopupWindow {
    id: root

    property var targetButton: null
    property string rootFolderPath: ""
    property string currentPath: ""
    property var navStack: []

    property bool show: false
    property real cachedCenterX: 0

    property bool gridMode: true
    property bool sortByDate: false
    property bool showHidden: false

    // Inline file action menu state
    property var actionTargetItem: null // { fileName, filePath, fileUrl, fileIsDir, fileSize }

    // Drag-copy toast/feedback
    property string statusToast: ""

    // Drag-out state and HyprlandFocusGrab toggle guard
    property bool isDraggingOut: false
    property bool dragEnteredSelf: false
    property bool closedByDrag: false
    property var lastClearedButton: null
    property double lastClearedTime: 0

    readonly property real popupWidth: 368
    readonly property real headerHeight: 42
    readonly property real popupPadding: 8
    readonly property real maxBodyHeight: 356
    readonly property real minBodyHeight: 112

    readonly property real targetBodyHeight: {
        if (folderModel.status === FolderListModel.Loading && folderModel.count === 0) {
            return minBodyHeight;
        }
        if (folderModel.count === 0) {
            return 140;
        }
        if (root.gridMode) {
            const cols = 3;
            const rows = Math.ceil(folderModel.count / cols);
            const h = rows * 96 + 8;
            return Math.max(minBodyHeight, Math.min(maxBodyHeight, h));
        } else {
            const h = folderModel.count * 44 + 8;
            return Math.max(minBodyHeight, Math.min(maxBodyHeight, h));
        }
    }

    readonly property real targetHeight: headerHeight + targetBodyHeight + popupPadding * 2

    property real openProgress: show ? 1.0 : 0.0
    Behavior on openProgress {
        NumberAnimation {
            duration: root.show ? 220 : 140
            easing.type: root.show ? Easing.OutCubic : Easing.InQuad
            onRunningChanged: {
                if (!running && !root.show) {
                    root.targetButton = null;
                    root.actionTargetItem = null;
                    root.navStack = [];
                    root.closedByDrag = false;
                }
            }
        }
    }

    property real dragHideProgress: closedByDrag ? 0.0 : 1.0
    Behavior on dragHideProgress {
        enabled: root.closedByDrag
        NumberAnimation {
            duration: 150
            easing.type: Easing.InQuad
        }
    }

    readonly property real effectiveOpenProgress: root.openProgress * root.dragHideProgress

    function openForButton(button) {
        if (!button || !button.isFolderButton) return;
        const folderPath = button.folderPath;
        if (!folderPath) return;

        // Prevent HyprlandFocusGrab clearing on mouse press from immediately reopening on release
        if (root.lastClearedButton === button && (Date.now() - root.lastClearedTime) < 450) {
            root.lastClearedButton = null;
            return;
        }
        root.lastClearedButton = null;

        // Toggle if already open for the same button
        if (root.show && root.targetButton === button) {
            root.close();
            return;
        }

        root.closedByDrag = false;
        root.isDraggingOut = false;
        root.dragEnteredSelf = false;
        root.actionTargetItem = null;
        root.targetButton = button;
        root.rootFolderPath = folderPath;
        root.currentPath = folderPath;
        root.navStack = [];

        if (button.appListRoot) {
            button.appListRoot.buttonHovered = false;
            cachedCenterX = button.appListRoot.popupCenterXForButton(button);
        }

        root.show = true;
        focusGrab.active = true;
        popupKeyFocus.forceActiveFocus();
    }

    function navigateInto(folderPath) {
        if (!folderPath || folderPath === root.currentPath) return;
        root.actionTargetItem = null;
        const nextStack = Array.from(root.navStack);
        nextStack.push(root.currentPath);
        root.navStack = nextStack;
        root.currentPath = folderPath;
    }

    function navigateBack() {
        root.actionTargetItem = null;
        if (root.navStack.length === 0) return;
        const nextStack = Array.from(root.navStack);
        const prev = nextStack.pop();
        root.navStack = nextStack;
        root.currentPath = prev;
    }

    function close() {
        root.show = false;
        root.actionTargetItem = null;
        focusGrab.active = false;
        if (openProgress === 0) {
            root.targetButton = null;
            root.navStack = [];
        }
    }

    function openPathExternal(path) {
        if (!path) return;
        Quickshell.execDetached(["xdg-open", path]);
        root.close();
    }

    function showInFileManager(path) {
        if (!path) return;
        const fileUrl = "file://" + path;
        const parentDir = FileUtils.parentDirectory(path) || "/";
        // Use org.freedesktop.FileManager1.ShowItems if supported, fallback to opening parent directory
        Quickshell.execDetached([
            "sh", "-c",
            'dbus-send --session --dest=org.freedesktop.FileManager1 --type=method_call /org/freedesktop/FileManager1 org.freedesktop.FileManager1.ShowItems array:string:"$1" string:"" >/dev/null 2>&1 || xdg-open "$2"',
            "sh", fileUrl, parentDir
        ]);
        root.close();
    }

    function copyPath(path) {
        if (!path) return;
        Quickshell.execDetached(["wl-copy", "--", path]);
        root.showToast(Translation.tr("Path copied"));
        root.actionTargetItem = null;
    }

    function copyFileUri(path) {
        if (!path) return;
        const uri = "file://" + encodeURI(path).replace(/#/g, "%23");
        Quickshell.execDetached(["sh", "-c", "printf '%s\\n' \"$1\" | wl-copy -t text/uri-list", "sh", uri]);
        root.showToast(Translation.tr("File copied"));
        root.actionTargetItem = null;
    }

    function trashFile(path) {
        if (!path) return;
        Quickshell.execDetached(["gio", "trash", path]);
        root.showToast(Translation.tr("Moved to trash"));
        root.actionTargetItem = null;
    }

    function showToast(msg) {
        root.statusToast = msg;
        toastTimer.restart();
    }

    function formatSize(bytes) {
        if (bytes === undefined || bytes === null || bytes < 0) return "";
        if (bytes < 1024) return bytes + " B";
        if (bytes < 1024 * 1024) return (bytes / 1024).toFixed(1) + " KB";
        if (bytes < 1024 * 1024 * 1024) return (bytes / (1024 * 1024)).toFixed(1) + " MB";
        return (bytes / (1024 * 1024 * 1024)).toFixed(2) + " GB";
    }

    function iconNameForFolder(folderPath, fileName) {
        return TaskbarApps.folderIconName(folderPath);
    }

    function guessMimeIconByName(fileName) {
        if (!fileName) return "";
        const lower = fileName.toLowerCase();
        const dotIdx = lower.lastIndexOf(".");
        if (dotIdx === -1) return "";
        const ext = lower.slice(dotIdx + 1);

        if (ext === "pdf") return "application-pdf";
        if (["zip", "tar", "gz", "bz2", "xz", "zst", "7z", "rar", "tgz"].indexOf(ext) !== -1)
            return "application-x-archive";
        if (["mp4", "mkv", "webm", "mov", "avi", "flv", "m4v"].indexOf(ext) !== -1)
            return "video-x-generic";
        if (["mp3", "flac", "ogg", "wav", "m4a", "opus", "aac"].indexOf(ext) !== -1)
            return "audio-x-generic";
        if (["txt", "md", "log", "ini", "conf", "cfg", "toml", "yaml", "yml", "csv"].indexOf(ext) !== -1)
            return "text-plain";
        if (ext === "py") return "text-x-python";
        if (["js", "ts", "qml", "json", "html", "css", "sh", "bash", "zsh", "c", "cpp", "h", "rs", "go", "java", "kt"].indexOf(ext) !== -1)
            return "text-x-script";
        if (ext === "rpm") return "application-x-rpm";
        if (ext === "deb") return "application-x-deb";
        if (["appimage", "exe", "msi"].indexOf(ext) !== -1)
            return "application-x-executable";
        if (["doc", "docx", "odt", "rtf"].indexOf(ext) !== -1)
            return "x-office-document";
        if (["xls", "xlsx", "ods"].indexOf(ext) !== -1)
            return "x-office-spreadsheet";
        if (["ppt", "pptx", "odp"].indexOf(ext) !== -1)
            return "x-office-presentation";
        if (["iso", "img"].indexOf(ext) !== -1)
            return "application-x-cd-image";
        if (ext === "desktop") return "application-x-desktop";
        return "";
    }

    function isImageFile(fileName) {
        if (!fileName) return false;
        const lower = fileName.toLowerCase();
        return Images.isValidImageByName(lower) || lower.endsWith(".gif");
    }

    Timer {
        id: toastTimer
        interval: 1600
        onTriggered: root.statusToast = ""
    }

    Timer {
        id: dragExitFallbackTimer
        interval: 80
        repeat: false
        onTriggered: {
            if (root.isDraggingOut && !root.dragEnteredSelf) {
                root.closedByDrag = true;
            }
        }
    }

    FolderListModel {
        id: folderModel
        folder: root.currentPath ? ("file://" + root.currentPath) : ""
        showDirs: true
        showFiles: true
        showDotAndDotDot: false
        showHidden: root.showHidden
        showDirsFirst: true
        sortField: root.sortByDate ? FolderListModel.Time : FolderListModel.Name
        sortReversed: root.sortByDate
    }

    HyprlandFocusGrab {
        id: focusGrab
        active: false
        windows: [root]
        onCleared: {
            if (root.isDraggingOut) return;
            root.lastClearedButton = root.targetButton;
            root.lastClearedTime = Date.now();
            root.close();
        }
    }

    anchor {
        window: targetButton?.QsWindow?.window ?? null
        adjustment: PopupAdjustment.None
        gravity: Edges.Top | Edges.Right
        edges: Edges.Top | Edges.Left
    }

    visible: openProgress > 0.001
    mask: Region {
        item: root.closedByDrag ? emptyDragMask : popupBackground
    }
    color: "transparent"
    implicitWidth: targetButton?.QsWindow?.window?.width ?? 1
    implicitHeight: Math.max(1, headerHeight + maxBodyHeight + popupPadding * 2 + Appearance.sizes.elevationMargin * 2 + 12)

    Item {
        id: emptyDragMask
        width: 0
        height: 0
    }

    Item {
        id: popupKeyFocus
        focus: true
        anchors.fill: parent

        Keys.onEscapePressed: {
            if (root.actionTargetItem) {
                root.actionTargetItem = null;
            } else {
                root.close();
            }
        }
        Keys.onPressed: event => {
            if (event.key === Qt.Key_Backspace) {
                if (root.actionTargetItem) {
                    root.actionTargetItem = null;
                } else {
                    root.navigateBack();
                }
                event.accepted = true;
            }
        }

        Item {
            id: popupContainer
            anchors.bottom: parent.bottom
            anchors.bottomMargin: 8
            width: root.popupWidth
            height: root.targetHeight

            x: Math.max(10, Math.min((root.implicitWidth - width - 10), root.cachedCenterX - width / 2))

            Behavior on height {
                NumberAnimation {
                    duration: 180
                    easing.type: Easing.OutCubic
                }
            }

            opacity: Math.min(1.0, root.effectiveOpenProgress * 2.2)
            transform: [
                Translate {
                    y: (1.0 - root.effectiveOpenProgress) * 18
                },
                Scale {
                    origin.x: popupContainer.width / 2
                    origin.y: popupContainer.height
                    xScale: 0.90 + 0.10 * root.effectiveOpenProgress
                    yScale: 0.88 + 0.12 * root.effectiveOpenProgress
                }
            ]

            StyledRectangularShadow {
                target: popupBackground
                opacity: popupContainer.opacity
                visible: root.effectiveOpenProgress > 0.05
            }

            Rectangle {
                id: popupBackground
                anchors.fill: parent
                color: Appearance.colors.colLayer0
                radius: Appearance.rounding.windowRounding
                border.width: 1
                border.color: Appearance.colors.colLayer0Border
                clip: true

                // External drag-drop into folder to copy files directly into currentPath
                DropArea {
                    id: folderDropIntoArea
                    anchors.fill: parent
                    z: 20

                    onEntered: drag => {
                        if (root.isDraggingOut) {
                            root.dragEnteredSelf = true;
                            dragExitFallbackTimer.stop();
                            drag.acceptProposedAction();
                            return;
                        }
                        if (drag.hasUrls) {
                            drag.acceptProposedAction();
                        }
                    }
                    onPositionChanged: drag => {
                        if (root.isDraggingOut) {
                            drag.acceptProposedAction();
                            return;
                        }
                        if (drag.hasUrls) {
                            drag.acceptProposedAction();
                        }
                    }
                    onExited: {
                        if (root.isDraggingOut) {
                            root.closedByDrag = true;
                        }
                    }
                    onDropped: drop => {
                        if (root.isDraggingOut) {
                            drop.accepted = false;
                            return;
                        }
                        if (!drop.hasUrls || !root.currentPath) return;
                        let copied = 0;
                        for (let i = 0; i < drop.urls.length; i++) {
                            let p = FileUtils.trimFileProtocol(drop.urls[i].toString());
                            try { p = decodeURIComponent(p); } catch (e) {}
                            if (p && p !== root.currentPath) {
                                Quickshell.execDetached(["gio", "copy", p, root.currentPath]);
                                copied++;
                            }
                        }
                        if (copied > 0) {
                            drop.acceptProposedAction();
                            root.showToast(Translation.tr("Copied into folder"));
                        }
                    }
                }

                // Subtle border highlight when dragging files over popup
                Rectangle {
                    anchors.fill: parent
                    radius: parent.radius
                    color: ColorUtils.transparentize(Appearance.colors.colPrimary, 0.92)
                    border.width: 2
                    border.color: Appearance.colors.colPrimary
                    visible: folderDropIntoArea.containsDrag && !root.isDraggingOut
                    z: 19
                }

                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: root.popupPadding
                    spacing: 4

                    // =====================================================
                    // Header Bar (Back button, folder title, view/sort btns)
                    // =====================================================
                    Item {
                        Layout.fillWidth: true
                        implicitHeight: root.headerHeight - 4

                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 4
                            anchors.rightMargin: 2
                            spacing: 4

                            // Back button when inside subfolder
                            RippleButton {
                                visible: root.navStack.length > 0
                                implicitWidth: 28
                                implicitHeight: 28
                                buttonRadius: Appearance.rounding.full
                                colBackground: "transparent"
                                colBackgroundHover: ColorUtils.transparentize(Appearance.colors.colOnLayer0, 0.90)
                                releaseAction: () => root.navigateBack()
                                contentItem: MaterialSymbol {
                                    anchors.centerIn: parent
                                    text: "arrow_back"
                                    iconSize: 18
                                    color: Appearance.colors.colOnLayer0
                                }
                                StyledToolTip {
                                    text: Translation.tr("Back")
                                }
                            }

                            // Folder icon
                            IconImage {
                                id: headerFolderIcon
                                implicitSize: 20
                                source: Quickshell.iconPath(
                                    root.iconNameForFolder(root.currentPath, FileUtils.folderNameForPath(root.currentPath)),
                                    "folder"
                                )
                            }

                            // Current folder name
                            StyledText {
                                Layout.fillWidth: true
                                text: root.currentPath === "/" ? "/" : (FileUtils.folderNameForPath(root.currentPath) || root.currentPath)
                                font.pixelSize: Appearance.font.pixelSize.normal
                                font.weight: Font.DemiBold
                                color: Appearance.colors.colOnLayer0
                                elide: Text.ElideMiddle
                            }

                            // Item count pill
                            Rectangle {
                                implicitWidth: countText.implicitWidth + 10
                                implicitHeight: 20
                                radius: 10
                                color: ColorUtils.transparentize(Appearance.colors.colOnLayer0, 0.92)
                                visible: folderModel.count > 0

                                StyledText {
                                    id: countText
                                    anchors.centerIn: parent
                                    text: folderModel.count.toString()
                                    font.pixelSize: Appearance.font.pixelSize.smallest
                                    color: Appearance.colors.colSubtext
                                }
                            }

                            // Sort toggle (Name vs Date)
                            RippleButton {
                                implicitWidth: 28
                                implicitHeight: 28
                                buttonRadius: Appearance.rounding.full
                                colBackground: root.sortByDate ? ColorUtils.transparentize(Appearance.colors.colPrimary, 0.85) : "transparent"
                                colBackgroundHover: ColorUtils.transparentize(Appearance.colors.colOnLayer0, 0.90)
                                releaseAction: () => { root.sortByDate = !root.sortByDate; }
                                contentItem: MaterialSymbol {
                                    anchors.centerIn: parent
                                    text: root.sortByDate ? "schedule" : "sort_by_alpha"
                                    iconSize: 17
                                    color: root.sortByDate ? Appearance.colors.colPrimary : Appearance.colors.colOnLayer0
                                }
                                StyledToolTip {
                                    text: root.sortByDate ? Translation.tr("Sorted by date (newest first)") : Translation.tr("Sorted by name")
                                }
                            }

                            // Hidden files toggle
                            RippleButton {
                                implicitWidth: 28
                                implicitHeight: 28
                                buttonRadius: Appearance.rounding.full
                                colBackground: root.showHidden ? ColorUtils.transparentize(Appearance.colors.colPrimary, 0.85) : "transparent"
                                colBackgroundHover: ColorUtils.transparentize(Appearance.colors.colOnLayer0, 0.90)
                                releaseAction: () => { root.showHidden = !root.showHidden; }
                                contentItem: MaterialSymbol {
                                    anchors.centerIn: parent
                                    text: root.showHidden ? "visibility" : "visibility_off"
                                    iconSize: 17
                                    color: root.showHidden ? Appearance.colors.colPrimary : Appearance.colors.colSubtext
                                }
                                StyledToolTip {
                                    text: root.showHidden ? Translation.tr("Hide hidden files") : Translation.tr("Show hidden files")
                                }
                            }

                            // View toggle (Grid vs List)
                            RippleButton {
                                implicitWidth: 28
                                implicitHeight: 28
                                buttonRadius: Appearance.rounding.full
                                colBackground: "transparent"
                                colBackgroundHover: ColorUtils.transparentize(Appearance.colors.colOnLayer0, 0.90)
                                releaseAction: () => { root.gridMode = !root.gridMode; }
                                contentItem: MaterialSymbol {
                                    anchors.centerIn: parent
                                    text: root.gridMode ? "view_list" : "grid_view"
                                    iconSize: 17
                                    color: Appearance.colors.colOnLayer0
                                }
                                StyledToolTip {
                                    text: root.gridMode ? Translation.tr("List view") : Translation.tr("Grid view")
                                }
                            }

                            // Open current folder in File Manager
                            RippleButton {
                                implicitWidth: 28
                                implicitHeight: 28
                                buttonRadius: Appearance.rounding.full
                                colBackground: "transparent"
                                colBackgroundHover: ColorUtils.transparentize(Appearance.colors.colOnLayer0, 0.90)
                                releaseAction: () => root.openPathExternal(root.currentPath)
                                contentItem: MaterialSymbol {
                                    anchors.centerIn: parent
                                    text: "open_in_new"
                                    iconSize: 17
                                    color: Appearance.colors.colOnLayer0
                                }
                                StyledToolTip {
                                    text: Translation.tr("Open in file manager")
                                }
                            }
                        }
                    }

                    // Header divider
                    Rectangle {
                        Layout.fillWidth: true
                        implicitHeight: 1
                        color: Appearance.colors.colSubtext
                        opacity: 0.18
                    }

                    // =====================================================
                    // Scrollable Content Area (Grid / List + Empty State)
                    // =====================================================
                    Item {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        clip: true

                        // Empty folder placeholder
                        ColumnLayout {
                            anchors.centerIn: parent
                            spacing: 6
                            visible: folderModel.count === 0 && folderModel.status !== FolderListModel.Loading

                            MaterialSymbol {
                                Layout.alignment: Qt.AlignHCenter
                                text: "folder_open"
                                iconSize: 34
                                color: Appearance.colors.colSubtext
                                opacity: 0.65
                            }
                            StyledText {
                                Layout.alignment: Qt.AlignHCenter
                                text: Translation.tr("Folder is empty")
                                font.pixelSize: Appearance.font.pixelSize.small
                                color: Appearance.colors.colSubtext
                            }
                        }

                        // GRID VIEW (macOS Dock Stack style)
                        GridView {
                            id: gridView
                            anchors.fill: parent
                            anchors.margins: 4
                            visible: root.gridMode && folderModel.count > 0
                            activeFocusOnTab: false
                            clip: true
                            cellWidth: Math.floor((width - 4) / 3)
                            cellHeight: 96
                            boundsBehavior: Flickable.StopAtBounds
                            maximumFlickVelocity: 3000

                            ScrollBar.vertical: StyledScrollBar {}

                            model: root.gridMode ? folderModel : null

                            delegate: DockFolderItemDelegate {
                                isGrid: true
                                width: gridView.cellWidth
                                height: gridView.cellHeight
                            }
                        }

                        // LIST VIEW (Compact scrollable rows)
                        ListView {
                            id: listView
                            anchors.fill: parent
                            anchors.margins: 4
                            visible: !root.gridMode && folderModel.count > 0
                            spacing: 2
                            clip: true
                            boundsBehavior: Flickable.StopAtBounds
                            maximumFlickVelocity: 3000

                            ScrollBar.vertical: StyledScrollBar {}

                            model: !root.gridMode ? folderModel : null

                            delegate: DockFolderItemDelegate {
                                isGrid: false
                                width: listView.width - 6
                                height: 42
                            }
                        }

                        // Inline File Context Action Overlay (Right-click on any item)
                        Rectangle {
                            id: actionOverlay
                            anchors.fill: parent
                            color: ColorUtils.transparentize(Appearance.colors.colLayer0, 0.15)
                            visible: root.actionTargetItem !== null
                            z: 15

                            MouseArea {
                                anchors.fill: parent
                                onClicked: root.actionTargetItem = null
                            }

                            Rectangle {
                                anchors.centerIn: parent
                                width: Math.min(parent.width - 24, 240)
                                height: actionCol.implicitHeight + 14
                                radius: Appearance.rounding.normal
                                color: Appearance.colors.colLayer1
                                border.width: 1
                                border.color: Appearance.colors.colLayer0Border

                                MouseArea {
                                    anchors.fill: parent
                                }

                                ColumnLayout {
                                    id: actionCol
                                    anchors {
                                        left: parent.left
                                        right: parent.right
                                        verticalCenter: parent.verticalCenter
                                        margins: 7
                                    }
                                    spacing: 2

                                    // Item header
                                    RowLayout {
                                        Layout.fillWidth: true
                                        Layout.leftMargin: 8
                                        Layout.rightMargin: 8
                                        Layout.bottomMargin: 2
                                        spacing: 6

                                        StyledText {
                                            Layout.fillWidth: true
                                            text: root.actionTargetItem?.fileName ?? ""
                                            font.pixelSize: Appearance.font.pixelSize.small
                                            font.weight: Font.DemiBold
                                            color: Appearance.colors.colOnLayer0
                                            elide: Text.ElideMiddle
                                        }
                                        StyledText {
                                            visible: !(root.actionTargetItem?.fileIsDir ?? false)
                                            text: root.formatSize(root.actionTargetItem?.fileSize ?? 0)
                                            font.pixelSize: Appearance.font.pixelSize.smallest
                                            color: Appearance.colors.colSubtext
                                        }
                                    }

                                    Rectangle {
                                        Layout.fillWidth: true
                                        implicitHeight: 1
                                        color: Appearance.colors.colSubtext
                                        opacity: 0.2
                                    }

                                    ActionMenuRow {
                                        iconText: "open_in_new"
                                        labelText: (root.actionTargetItem?.fileIsDir ?? false)
                                            ? Translation.tr("Open in file manager")
                                            : Translation.tr("Open")
                                        onTriggered: root.openPathExternal(root.actionTargetItem?.filePath)
                                    }

                                    ActionMenuRow {
                                        iconText: "folder_open"
                                        labelText: Translation.tr("Show in folder")
                                        onTriggered: root.showInFileManager(root.actionTargetItem?.filePath)
                                    }

                                    ActionMenuRow {
                                        iconText: "file_copy"
                                        labelText: Translation.tr("Copy file")
                                        onTriggered: root.copyFileUri(root.actionTargetItem?.filePath)
                                    }

                                    ActionMenuRow {
                                        iconText: "content_copy"
                                        labelText: Translation.tr("Copy path")
                                        onTriggered: root.copyPath(root.actionTargetItem?.filePath)
                                    }

                                    Rectangle {
                                        Layout.fillWidth: true
                                        implicitHeight: 1
                                        color: Appearance.colors.colSubtext
                                        opacity: 0.2
                                    }

                                    ActionMenuRow {
                                        iconText: "delete"
                                        labelText: Translation.tr("Move to trash")
                                        destructive: true
                                        onTriggered: root.trashFile(root.actionTargetItem?.filePath)
                                    }
                                }
                            }
                        }

                        // Subtle toast feedback bar
                        Rectangle {
                            anchors {
                                bottom: parent.bottom
                                horizontalCenter: parent.horizontalCenter
                                bottomMargin: 8
                            }
                            visible: root.statusToast !== ""
                            implicitWidth: toastLabel.implicitWidth + 20
                            implicitHeight: 28
                            radius: 14
                            color: Appearance.colors.colLayer2
                            border.width: 1
                            border.color: Appearance.colors.colLayer0Border
                            z: 18

                            StyledText {
                                id: toastLabel
                                anchors.centerIn: parent
                                text: root.statusToast
                                font.pixelSize: Appearance.font.pixelSize.smaller
                                color: Appearance.colors.colOnLayer0
                            }
                        }
                    }
                }
            }
        }
    }

    component ActionMenuRow: RippleButton {
        id: menuBtn
        required property string iconText
        required property string labelText
        property bool destructive: false
        signal triggered()

        Layout.fillWidth: true
        implicitHeight: 32
        buttonRadius: Appearance.rounding.verysmall
        horizontalPadding: 8
        colBackground: "transparent"
        colBackgroundHover: menuBtn.destructive
            ? ColorUtils.transparentize(Appearance.m3colors.m3error, 0.85)
            : ColorUtils.transparentize(Appearance.colors.colOnLayer0, 0.90)

        releaseAction: () => menuBtn.triggered()

        contentItem: RowLayout {
            anchors {
                fill: parent
                leftMargin: menuBtn.horizontalPadding
                rightMargin: menuBtn.horizontalPadding
            }
            spacing: 8

            MaterialSymbol {
                text: menuBtn.iconText
                iconSize: 17
                color: menuBtn.destructive ? Appearance.m3colors.m3error : Appearance.colors.colOnLayer0
            }

            StyledText {
                Layout.fillWidth: true
                text: menuBtn.labelText
                font.pixelSize: Appearance.font.pixelSize.small
                color: menuBtn.destructive ? Appearance.m3colors.m3error : Appearance.colors.colOnLayer0
                elide: Text.ElideRight
            }
        }
    }

    component DockFolderItemDelegate: Item {
        id: itemRoot

        required property bool isGrid
        required property int index
        required property string fileName
        required property string filePath
        required property url fileUrl
        required property bool fileIsDir
        required property real fileSize

        readonly property bool isImage: !fileIsDir && root.isImageFile(fileName)
        readonly property string guessedMimeIcon: fileIsDir
            ? root.iconNameForFolder(filePath, fileName)
            : root.guessMimeIconByName(fileName)
        property string probedMimeIcon: ""

        // Fallback MIME check ONLY when extension wasn't mapped and not an image
        Process {
            id: mimeProbe
            running: !itemRoot.fileIsDir && !itemRoot.isImage && itemRoot.guessedMimeIcon === "" && itemRoot.filePath !== ""
            command: ["file", "--mime", "-b", itemRoot.filePath]
            stdout: StdioCollector {
                onStreamFinished: {
                    const mime = text.trim().split(";")[0].replace("/", "-");
                    if (mime) itemRoot.probedMimeIcon = mime;
                }
            }
        }

        readonly property string resolvedIconSource: {
            if (itemRoot.fileIsDir) {
                return Quickshell.iconPath(itemRoot.guessedMimeIcon, "folder");
            }
            if (itemRoot.guessedMimeIcon !== "") {
                return Quickshell.iconPath(itemRoot.guessedMimeIcon, "text-x-generic");
            }
            if (itemRoot.probedMimeIcon !== "") {
                return Quickshell.iconPath(itemRoot.probedMimeIcon, "text-x-generic");
            }
            return Quickshell.iconPath("text-x-generic", "application-x-zerosize");
        }

        readonly property string dragFileUri: {
            const path = itemRoot.filePath || FileUtils.trimFileProtocol(itemRoot.fileUrl.toString());
            return "file://" + encodeURI(path).replace(/#/g, "%23").replace(/\?/g, "%3F");
        }

        Item {
            id: dragProxy
            width: 1
            height: 1
            property var grabResult: null
            Drag.dragType: Drag.None
            Drag.supportedActions: Qt.CopyAction | Qt.MoveAction | Qt.LinkAction
            Drag.mimeData: ({
                "text/uri-list": itemRoot.dragFileUri + "\r\n",
                "x-special/gnome-copied-files": "copy\n" + itemRoot.dragFileUri
            })
            Drag.imageSource: itemRoot.isImage
                ? (dragProxy.grabResult ? dragProxy.grabResult.url : Quickshell.iconPath("image-x-generic", "text-x-generic"))
                : itemRoot.resolvedIconSource
            Drag.hotSpot.x: 24
            Drag.hotSpot.y: 24
        }

        Rectangle {
            id: tileBg
            anchors.fill: parent
            anchors.margins: itemRoot.isGrid ? 3 : 0
            radius: Appearance.rounding.small
            color: itemMouse.containsMouse
                ? ColorUtils.transparentize(Appearance.colors.colOnLayer0, 0.90)
                : "transparent"

            Behavior on color {
                ColorAnimation { duration: 100 }
            }

            // GRID MODE CONTENT
            ColumnLayout {
                visible: itemRoot.isGrid
                anchors {
                    fill: parent
                    margins: 6
                }
                spacing: 4

                Item {
                    id: gridIconBox
                    Layout.alignment: Qt.AlignHCenter
                    implicitWidth: 46
                    implicitHeight: 46

                    // Image thumbnail
                    Loader {
                        anchors.fill: parent
                        active: itemRoot.isImage
                        sourceComponent: Item {
                            anchors.fill: parent
                            Image {
                                id: gridThumb
                                anchors.fill: parent
                                source: itemRoot.fileUrl
                                asynchronous: true
                                fillMode: Image.PreserveAspectCrop
                                sourceSize: Qt.size(92, 92)
                                layer.enabled: true
                                layer.effect: OpacityMask {
                                    maskSource: Rectangle {
                                        width: gridThumb.width
                                        height: gridThumb.height
                                        radius: 8
                                    }
                                }
                            }
                        }
                    }

                    // Standard file / folder icon (synchronous IconImage + Material fallback)
                    Loader {
                        id: gridIconLoader
                        anchors.centerIn: parent
                        width: 44
                        height: 44
                        active: !itemRoot.isImage
                        sourceComponent: IconImage {
                            anchors.fill: parent
                            implicitSize: 44
                            source: itemRoot.resolvedIconSource
                        }
                    }
                    MaterialSymbol {
                        anchors.centerIn: parent
                        visible: !itemRoot.isImage && (!gridIconLoader.item || gridIconLoader.item.status !== Image.Ready)
                        text: itemRoot.fileIsDir ? "folder" : "draft"
                        iconSize: 38
                        fill: itemRoot.fileIsDir ? 1 : 0
                        color: itemRoot.fileIsDir ? Appearance.colors.colPrimary : Appearance.colors.colSubtext
                    }

                    // Subtle subfolder chevron badge
                    Rectangle {
                        visible: itemRoot.fileIsDir && itemMouse.containsMouse
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        width: 16
                        height: 16
                        radius: 8
                        color: Appearance.colors.colLayer2
                        border.width: 1
                        border.color: Appearance.colors.colLayer0Border

                        MaterialSymbol {
                            anchors.centerIn: parent
                            text: "chevron_right"
                            iconSize: 12
                            color: Appearance.colors.colOnLayer0
                        }
                    }
                }

                StyledText {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    text: itemRoot.fileName
                    font.pixelSize: Appearance.font.pixelSize.smaller
                    color: Appearance.colors.colOnLayer0
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignTop
                    wrapMode: Text.WrapAnywhere
                    maximumLineCount: 2
                    elide: Text.ElideRight
                }
            }

            // LIST MODE CONTENT
            RowLayout {
                visible: !itemRoot.isGrid
                anchors {
                    fill: parent
                    leftMargin: 8
                    rightMargin: 8
                }
                spacing: 10

                Item {
                    id: listIconBox
                    implicitWidth: 28
                    implicitHeight: 28

                    Loader {
                        anchors.fill: parent
                        active: itemRoot.isImage
                        sourceComponent: Image {
                            id: listThumb
                            anchors.fill: parent
                            source: itemRoot.fileUrl
                            asynchronous: true
                            fillMode: Image.PreserveAspectCrop
                            sourceSize: Qt.size(56, 56)
                            layer.enabled: true
                            layer.effect: OpacityMask {
                                maskSource: Rectangle {
                                    width: listThumb.width
                                    height: listThumb.height
                                    radius: 5
                                }
                            }
                        }
                    }

                    Loader {
                        id: listIconLoader
                        anchors.centerIn: parent
                        width: 26
                        height: 26
                        active: !itemRoot.isImage
                        sourceComponent: IconImage {
                            anchors.fill: parent
                            implicitSize: 26
                            source: itemRoot.resolvedIconSource
                        }
                    }
                    MaterialSymbol {
                        anchors.centerIn: parent
                        visible: !itemRoot.isImage && (!listIconLoader.item || listIconLoader.item.status !== Image.Ready)
                        text: itemRoot.fileIsDir ? "folder" : "draft"
                        iconSize: 22
                        fill: itemRoot.fileIsDir ? 1 : 0
                        color: itemRoot.fileIsDir ? Appearance.colors.colPrimary : Appearance.colors.colSubtext
                    }
                }

                StyledText {
                    Layout.fillWidth: true
                    text: itemRoot.fileName
                    font.pixelSize: Appearance.font.pixelSize.small
                    color: Appearance.colors.colOnLayer0
                    elide: Text.ElideMiddle
                }

                StyledText {
                    visible: !itemRoot.fileIsDir
                    text: root.formatSize(itemRoot.fileSize)
                    font.pixelSize: Appearance.font.pixelSize.smallest
                    color: Appearance.colors.colSubtext
                }

                MaterialSymbol {
                    visible: itemRoot.fileIsDir
                    text: "chevron_right"
                    iconSize: 18
                    color: Appearance.colors.colSubtext
                }
            }

            MouseArea {
                id: itemMouse
                anchors.fill: parent
                hoverEnabled: true
                preventStealing: true
                acceptedButtons: Qt.LeftButton | Qt.MiddleButton | Qt.RightButton

                property real pressX: 0
                property real pressY: 0
                property bool dragStarted: false
                property bool suppressClick: false

                onPressed: mouse => {
                    pressX = mouse.x;
                    pressY = mouse.y;
                    dragStarted = false;
                    suppressClick = false;
                    if (mouse.button === Qt.LeftButton && itemRoot.isImage) {
                        const targetBox = itemRoot.isGrid ? gridIconBox : listIconBox;
                        targetBox.grabToImage(res => {
                            dragProxy.grabResult = res;
                        }, Qt.size(56, 56));
                    }
                }

                onPositionChanged: mouse => {
                    if (!(mouse.buttons & Qt.LeftButton) || dragStarted || root.actionTargetItem !== null)
                        return;
                    if (Math.hypot(mouse.x - pressX, mouse.y - pressY) > 8) {
                        dragStarted = true;
                        suppressClick = true;
                        root.isDraggingOut = true;
                        root.dragEnteredSelf = false;
                        root.closedByDrag = false;
                        focusGrab.active = false;
                        dragExitFallbackTimer.restart();
                        dragProxy.Drag.active = true;
                        const action = dragProxy.Drag.startDrag(Qt.CopyAction | Qt.MoveAction | Qt.LinkAction);
                        dragExitFallbackTimer.stop();
                        dragProxy.Drag.active = false;
                        const shouldClose = root.closedByDrag || action !== Qt.IgnoreAction;
                        root.isDraggingOut = false;
                        dragStarted = false;
                        if (shouldClose) {
                            root.close();
                        } else if (root.show) {
                            focusGrab.active = true;
                        }
                    }
                }

                onCanceled: {
                    dragStarted = false;
                }

                onClicked: mouse => {
                    if (suppressClick) {
                        suppressClick = false;
                        return;
                    }
                    if (mouse.button === Qt.RightButton) {
                        root.actionTargetItem = {
                            fileName: itemRoot.fileName,
                            filePath: itemRoot.filePath,
                            fileUrl: itemRoot.fileUrl,
                            fileIsDir: itemRoot.fileIsDir,
                            fileSize: itemRoot.fileSize
                        };
                        return;
                    }
                    if (mouse.button === Qt.MiddleButton) {
                        root.openPathExternal(itemRoot.filePath);
                        return;
                    }
                    if (mouse.button === Qt.LeftButton) {
                        if (itemRoot.fileIsDir) {
                            root.navigateInto(itemRoot.filePath);
                        } else {
                            root.openPathExternal(itemRoot.filePath);
                        }
                    }
                }
            }

            StyledToolTip {
                delay: 450
                extraVisibleCondition: itemMouse.containsMouse && root.actionTargetItem === null && itemRoot.isGrid
                text: itemRoot.fileIsDir
                    ? itemRoot.fileName
                    : `${itemRoot.fileName} (${root.formatSize(itemRoot.fileSize)})`
            }
        }
    }
}
