pragma ComponentBehavior: Bound

import qs.modules.common
import qs.modules.common.widgets
import qs.services
import QtQuick
import QtQuick.Layouts
import Quickshell
import Quickshell.Hyprland
import Quickshell.Io
import Quickshell.Widgets

PopupWindow {
    id: root

    property var targetButton: null
    property var appTopLevel: targetButton?.appToplevel
    property var desktopEntry: targetButton?.desktopEntry
    property string appId: targetButton?.appId ?? ""
    readonly property bool isSearchWidget: Boolean(targetButton?.isSearchWidget)
    readonly property bool isAppsButton: !isSearchWidget && appId.toLowerCase() === "apps"
    readonly property bool isFolderButton: TaskbarApps.isFolder(appId)
    readonly property string folderPath: targetButton?.folderPath ?? ""
    readonly property bool isPinned: TaskbarApps.isPinned(appId)
    readonly property bool hasWindows: (appTopLevel?.toplevels?.length ?? 0) > 0

    property bool show: false
    property real cachedCenterX: 0
    property real cachedTopY: 0

    readonly property real targetMenuWidth: menuLayout.implicitWidth + popupBackground.padding * 2
    readonly property real targetMenuHeight: menuLayout.implicitHeight + popupBackground.padding * 2

    property real openProgress: show ? 1.0 : 0.0
    Behavior on openProgress {
        NumberAnimation {
            id: openAnim
            duration: root.show ? 160 : 110
            easing.type: root.show ? Easing.OutCubic : Easing.InQuad
            onRunningChanged: {
                if (!running && !root.show) {
                    root.targetButton = null;
                }
            }
        }
    }

    function openForButton(button) {
        if (!button || button.isSeparator) return;
        targetButton = button;
        if (button.appListRoot) {
            button.appListRoot.buttonHovered = false;
            cachedCenterX = button.appListRoot.popupCenterXForButton(button);
        }
        if (button.QsWindow) {
            cachedTopY = button.QsWindow.mapFromItem(button, 0, 0).y;
        }
        show = true;
        focusGrab.active = true;
    }

    function close() {
        show = false;
        focusGrab.active = false;
        if (openProgress === 0) {
            targetButton = null;
        }
    }

    Process {
        id: folderPickerProcess
        command: [
            "sh", "-c",
            "if command -v zenity >/dev/null 2>&1; then exec zenity --file-selection --directory --title='Select folder to pin'; else exec kdialog --getexistingdirectory ~; fi"
        ]
        stdout: StdioCollector {
            onStreamFinished: {
                const picked = text.trim();
                if (picked !== "") {
                    TaskbarApps.pinFolder(picked);
                }
            }
        }
    }

    HyprlandFocusGrab {
        id: focusGrab
        active: false
        windows: [root]
        onCleared: root.close()
    }

    anchor {
        window: targetButton?.QsWindow?.window ?? null
        rect: Qt.rect(0, root.cachedTopY, targetButton?.QsWindow?.window?.width ?? 1, 1)
        adjustment: PopupAdjustment.None
        gravity: Edges.Top | Edges.Right
        edges: Edges.Top | Edges.Left
    }

    visible: openProgress > 0.001
    color: "transparent"
    implicitWidth: targetButton?.QsWindow?.window?.width ?? 1
    implicitHeight: Math.max(1, targetMenuHeight + Appearance.sizes.elevationMargin * 2 + 8)

    Item {
        id: popupContentArea
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 8
        width: root.targetMenuWidth
        height: root.targetMenuHeight
        implicitWidth: width
        implicitHeight: height

        // Center horizontally over the button, but clamp inside window bounds
        x: Math.max(10, Math.min((root.implicitWidth - width - 10), root.cachedCenterX - width / 2))

        StyledRectangularShadow {
            target: popupBackground
            opacity: popupBackground.opacity
            visible: popupBackground.visible && popupBackground.height > 10
        }

        Rectangle {
            id: popupBackground
            readonly property real padding: 6
            clip: true
            color: Appearance.colors.colLayer0
            radius: Appearance.rounding.windowRounding
            border.width: 1
            border.color: Appearance.colors.colLayer0Border

            anchors.bottom: parent.bottom
            anchors.horizontalCenter: parent.horizontalCenter
            width: root.targetMenuWidth
            height: Math.max(0, root.targetMenuHeight * root.openProgress)
            implicitWidth: root.targetMenuWidth
            implicitHeight: root.targetMenuHeight

            opacity: Math.min(1.0, root.openProgress * 2.5)
            visible: root.openProgress > 0.001

            ColumnLayout {
                id: menuLayout
                anchors.bottom: parent.bottom
                anchors.bottomMargin: popupBackground.padding
                anchors.horizontalCenter: parent.horizontalCenter
                spacing: 2
                implicitWidth: Math.max(200, contentColumn.implicitWidth)

                transform: Translate {
                    y: (1.0 - root.openProgress) * 12
                }

                ColumnLayout {
                    id: contentColumn
                    Layout.fillWidth: true
                    spacing: 2

                    // =========================================================
                    // 1. Context Menu for the "Show All Apps" button
                    // =========================================================
                    Loader {
                        Layout.fillWidth: true
                        active: root.isAppsButton
                        visible: root.isAppsButton
                        sourceComponent: ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 2

                            // Show Overview / All Apps
                            RippleButton {
                                id: overviewBtn
                                Layout.fillWidth: true
                                buttonRadius: popupBackground.radius - popupBackground.padding
                                horizontalPadding: 10
                                implicitHeight: 34
                                implicitWidth: overviewRow.implicitWidth + horizontalPadding * 2

                                releaseAction: () => {
                                    Quickshell.execDetached(["qs", "-c", "ii", "ipc", "call", "search", "appsToggle"]);
                                    root.close();
                                }

                                contentItem: RowLayout {
                                    id: overviewRow
                                    anchors {
                                        verticalCenter: parent.verticalCenter
                                        left: parent.left
                                        right: parent.right
                                        leftMargin: overviewBtn.horizontalPadding
                                        rightMargin: overviewBtn.horizontalPadding
                                    }
                                    spacing: 8

                                    MaterialSymbol {
                                        iconSize: 18
                                        text: "apps"
                                        color: Appearance.colors.colOnLayer0
                                        Layout.alignment: Qt.AlignVCenter
                                    }

                                    StyledText {
                                        text: Translation.tr("Overview")
                                        font.pixelSize: Appearance.font.pixelSize.small
                                        color: Appearance.colors.colOnLayer0
                                        Layout.fillWidth: true
                                    }
                                }
                            }

                            // Pin Folder to Dock
                            RippleButton {
                                id: pinFolderBtn
                                Layout.fillWidth: true
                                buttonRadius: popupBackground.radius - popupBackground.padding
                                horizontalPadding: 10
                                implicitHeight: 34
                                implicitWidth: pinFolderRow.implicitWidth + horizontalPadding * 2

                                releaseAction: () => {
                                    root.close();
                                    folderPickerProcess.running = true;
                                }

                                contentItem: RowLayout {
                                    id: pinFolderRow
                                    anchors {
                                        verticalCenter: parent.verticalCenter
                                        left: parent.left
                                        right: parent.right
                                        leftMargin: pinFolderBtn.horizontalPadding
                                        rightMargin: pinFolderBtn.horizontalPadding
                                    }
                                    spacing: 8

                                    MaterialSymbol {
                                        iconSize: 18
                                        text: "create_new_folder"
                                        color: Appearance.colors.colOnLayer0
                                        Layout.alignment: Qt.AlignVCenter
                                    }

                                    StyledText {
                                        text: Translation.tr("Pin folder...")
                                        font.pixelSize: Appearance.font.pixelSize.small
                                        color: Appearance.colors.colOnLayer0
                                        Layout.fillWidth: true
                                    }
                                }
                            }

                            // Squircle icons toggle
                            RippleButton {
                                id: squircleBtn
                                Layout.fillWidth: true
                                buttonRadius: popupBackground.radius - popupBackground.padding
                                horizontalPadding: 10
                                implicitHeight: 34
                                implicitWidth: squircleRow.implicitWidth + horizontalPadding * 2

                                releaseAction: () => {
                                    Config.options.dock.squircleTiles = !Config.options.dock.squircleTiles;
                                    root.close();
                                }

                                contentItem: RowLayout {
                                    id: squircleRow
                                    anchors {
                                        verticalCenter: parent.verticalCenter
                                        left: parent.left
                                        right: parent.right
                                        leftMargin: squircleBtn.horizontalPadding
                                        rightMargin: squircleBtn.horizontalPadding
                                    }
                                    spacing: 8

                                    MaterialSymbol {
                                        iconSize: 18
                                        text: Config.options?.dock.squircleTiles ? "check_box" : "check_box_outline_blank"
                                        color: Config.options?.dock.squircleTiles ? Appearance.colors.colPrimary : Appearance.colors.colOnLayer0
                                        Layout.alignment: Qt.AlignVCenter
                                    }

                                    StyledText {
                                        text: Translation.tr("Squircle icons")
                                        font.pixelSize: Appearance.font.pixelSize.small
                                        color: Appearance.colors.colOnLayer0
                                        Layout.fillWidth: true
                                    }
                                }
                            }

                            // Separator
                            Rectangle {
                                Layout.fillWidth: true
                                implicitHeight: 1
                                color: Appearance.colors.colSubtext
                                opacity: 0.25
                                Layout.topMargin: 2
                                Layout.bottomMargin: 2
                            }

                            // Search bar mode quick switcher
                            StyledText {
                                text: Translation.tr("Search widget")
                                font.pixelSize: Appearance.font.pixelSize.smaller
                                color: Appearance.colors.colSubtext
                                Layout.leftMargin: 10
                                Layout.topMargin: 2
                                Layout.bottomMargin: 2
                            }

                            Repeater {
                                model: [
                                    { label: Translation.tr("Hidden"), value: "off", icon: "visibility_off" },
                                    { label: Translation.tr("Search icon"), value: "icon", icon: "search" },
                                    { label: Translation.tr("Search pill"), value: "pill", icon: "saved_search" },
                                    { label: Translation.tr("Search bar"), value: "input", icon: "edit_note" }
                                ]
                                delegate: RippleButton {
                                    id: appsSearchModeBtn
                                    required property var modelData
                                    readonly property bool isSelected: (Config.options?.dock.searchStyle ?? "pill") === modelData.value
                                    Layout.fillWidth: true
                                    buttonRadius: popupBackground.radius - popupBackground.padding
                                    horizontalPadding: 10
                                    implicitHeight: 32
                                    implicitWidth: appsSearchModeRow.implicitWidth + horizontalPadding * 2

                                    releaseAction: () => {
                                        Config.options.dock.searchStyle = appsSearchModeBtn.modelData.value;
                                        root.close();
                                    }

                                    contentItem: RowLayout {
                                        id: appsSearchModeRow
                                        anchors {
                                            verticalCenter: parent.verticalCenter
                                            left: parent.left
                                            right: parent.right
                                            leftMargin: appsSearchModeBtn.horizontalPadding
                                            rightMargin: appsSearchModeBtn.horizontalPadding
                                        }
                                        spacing: 8

                                        MaterialSymbol {
                                            iconSize: 18
                                            text: appsSearchModeBtn.isSelected ? "radio_button_checked" : "radio_button_unchecked"
                                            color: appsSearchModeBtn.isSelected ? Appearance.colors.colPrimary : Appearance.colors.colSubtext
                                            Layout.alignment: Qt.AlignVCenter
                                        }

                                        StyledText {
                                            text: appsSearchModeBtn.modelData.label
                                            font.pixelSize: Appearance.font.pixelSize.small
                                            color: appsSearchModeBtn.isSelected ? Appearance.colors.colPrimary : Appearance.colors.colOnLayer0
                                            Layout.fillWidth: true
                                        }
                                    }
                                }
                            }

                            // Separator
                            Rectangle {
                                Layout.fillWidth: true
                                implicitHeight: 1
                                color: Appearance.colors.colSubtext
                                opacity: 0.25
                                Layout.topMargin: 2
                                Layout.bottomMargin: 2
                            }

                            // Reload Shell
                            RippleButton {
                                id: reloadBtn
                                Layout.fillWidth: true
                                buttonRadius: popupBackground.radius - popupBackground.padding
                                horizontalPadding: 10
                                implicitHeight: 34
                                implicitWidth: reloadRow.implicitWidth + horizontalPadding * 2

                                releaseAction: () => {
                                    Quickshell.reload(true);
                                    root.close();
                                }

                                contentItem: RowLayout {
                                    id: reloadRow
                                    anchors {
                                        verticalCenter: parent.verticalCenter
                                        left: parent.left
                                        right: parent.right
                                        leftMargin: reloadBtn.horizontalPadding
                                        rightMargin: reloadBtn.horizontalPadding
                                    }
                                    spacing: 8

                                    MaterialSymbol {
                                        iconSize: 18
                                        text: "refresh"
                                        color: Appearance.colors.colOnLayer0
                                        Layout.alignment: Qt.AlignVCenter
                                    }

                                    StyledText {
                                        text: Translation.tr("Reload shell")
                                        font.pixelSize: Appearance.font.pixelSize.small
                                        color: Appearance.colors.colOnLayer0
                                        Layout.fillWidth: true
                                    }
                                }
                            }
                        }
                    }

                    // =========================================================
                    // 2. Context Menu for Pinned Folders
                    // =========================================================
                    Loader {
                        Layout.fillWidth: true
                        active: root.isFolderButton
                        visible: root.isFolderButton
                        sourceComponent: ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 2

                            // Open popup
                            RippleButton {
                                id: openFolderPopupBtn
                                Layout.fillWidth: true
                                buttonRadius: popupBackground.radius - popupBackground.padding
                                horizontalPadding: 10
                                implicitHeight: 34
                                implicitWidth: openPopupRow.implicitWidth + horizontalPadding * 2

                                releaseAction: () => {
                                    const btn = root.targetButton;
                                    root.close();
                                    if (btn && btn.appListRoot) {
                                        btn.appListRoot.toggleFolderPopup(btn);
                                    }
                                }

                                contentItem: RowLayout {
                                    id: openPopupRow
                                    anchors {
                                        verticalCenter: parent.verticalCenter
                                        left: parent.left
                                        right: parent.right
                                        leftMargin: openFolderPopupBtn.horizontalPadding
                                        rightMargin: openFolderPopupBtn.horizontalPadding
                                    }
                                    spacing: 8

                                    MaterialSymbol {
                                        iconSize: 18
                                        text: "folder_open"
                                        color: Appearance.colors.colOnLayer0
                                        Layout.alignment: Qt.AlignVCenter
                                    }

                                    StyledText {
                                        text: Translation.tr("Browse folder")
                                        font.pixelSize: Appearance.font.pixelSize.small
                                        color: Appearance.colors.colOnLayer0
                                        Layout.fillWidth: true
                                    }
                                }
                            }

                            // Open in File Manager
                            RippleButton {
                                id: openInFmBtn
                                Layout.fillWidth: true
                                buttonRadius: popupBackground.radius - popupBackground.padding
                                horizontalPadding: 10
                                implicitHeight: 34
                                implicitWidth: openInFmRow.implicitWidth + horizontalPadding * 2

                                releaseAction: () => {
                                    if (root.folderPath) {
                                        Quickshell.execDetached(["xdg-open", root.folderPath]);
                                    }
                                    root.close();
                                }

                                contentItem: RowLayout {
                                    id: openInFmRow
                                    anchors {
                                        verticalCenter: parent.verticalCenter
                                        left: parent.left
                                        right: parent.right
                                        leftMargin: openInFmBtn.horizontalPadding
                                        rightMargin: openInFmBtn.horizontalPadding
                                    }
                                    spacing: 8

                                    MaterialSymbol {
                                        iconSize: 18
                                        text: "open_in_new"
                                        color: Appearance.colors.colOnLayer0
                                        Layout.alignment: Qt.AlignVCenter
                                    }

                                    StyledText {
                                        text: Translation.tr("Open in file manager")
                                        font.pixelSize: Appearance.font.pixelSize.small
                                        color: Appearance.colors.colOnLayer0
                                        Layout.fillWidth: true
                                    }
                                }
                            }

                            // Pin another folder
                            RippleButton {
                                id: pinAnotherFolderBtn
                                Layout.fillWidth: true
                                buttonRadius: popupBackground.radius - popupBackground.padding
                                horizontalPadding: 10
                                implicitHeight: 34
                                implicitWidth: pinAnotherRow.implicitWidth + horizontalPadding * 2

                                releaseAction: () => {
                                    root.close();
                                    folderPickerProcess.running = true;
                                }

                                contentItem: RowLayout {
                                    id: pinAnotherRow
                                    anchors {
                                        verticalCenter: parent.verticalCenter
                                        left: parent.left
                                        right: parent.right
                                        leftMargin: pinAnotherFolderBtn.horizontalPadding
                                        rightMargin: pinAnotherFolderBtn.horizontalPadding
                                    }
                                    spacing: 8

                                    MaterialSymbol {
                                        iconSize: 18
                                        text: "create_new_folder"
                                        color: Appearance.colors.colOnLayer0
                                        Layout.alignment: Qt.AlignVCenter
                                    }

                                    StyledText {
                                        text: Translation.tr("Pin another folder...")
                                        font.pixelSize: Appearance.font.pixelSize.small
                                        color: Appearance.colors.colOnLayer0
                                        Layout.fillWidth: true
                                    }
                                }
                            }

                            Rectangle {
                                Layout.fillWidth: true
                                implicitHeight: 1
                                color: Appearance.colors.colSubtext
                                opacity: 0.25
                                Layout.topMargin: 2
                                Layout.bottomMargin: 2
                            }

                            // Unpin folder
                            RippleButton {
                                id: unpinFolderBtn
                                Layout.fillWidth: true
                                buttonRadius: popupBackground.radius - popupBackground.padding
                                horizontalPadding: 10
                                implicitHeight: 34
                                implicitWidth: unpinFolderRow.implicitWidth + horizontalPadding * 2

                                releaseAction: () => {
                                    TaskbarApps.unpinApp(root.appId);
                                    root.close();
                                }

                                contentItem: RowLayout {
                                    id: unpinFolderRow
                                    anchors {
                                        verticalCenter: parent.verticalCenter
                                        left: parent.left
                                        right: parent.right
                                        leftMargin: unpinFolderBtn.horizontalPadding
                                        rightMargin: unpinFolderBtn.horizontalPadding
                                    }
                                    spacing: 8

                                    MaterialSymbol {
                                        iconSize: 18
                                        text: "keep_off"
                                        color: Appearance.colors.colOnLayer0
                                        Layout.alignment: Qt.AlignVCenter
                                    }

                                    StyledText {
                                        text: Translation.tr("Unpin from dock")
                                        font.pixelSize: Appearance.font.pixelSize.small
                                        color: Appearance.colors.colOnLayer0
                                        Layout.fillWidth: true
                                    }
                                }
                            }
                        }
                    }

                    // =========================================================
                    // 2.5. Context Menu for Dock Search Widget
                    // =========================================================
                    Loader {
                        Layout.fillWidth: true
                        active: root.isSearchWidget
                        visible: root.isSearchWidget
                        sourceComponent: ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 2

                            StyledText {
                                text: Translation.tr("Search widget")
                                font.pixelSize: Appearance.font.pixelSize.smaller
                                color: Appearance.colors.colSubtext
                                Layout.leftMargin: 10
                                Layout.topMargin: 2
                                Layout.bottomMargin: 2
                            }

                            Repeater {
                                model: [
                                    { label: Translation.tr("Hidden"), value: "off", icon: "visibility_off" },
                                    { label: Translation.tr("Search icon"), value: "icon", icon: "search" },
                                    { label: Translation.tr("Search pill"), value: "pill", icon: "saved_search" },
                                    { label: Translation.tr("Search bar"), value: "input", icon: "edit_note" }
                                ]
                                delegate: RippleButton {
                                    id: searchStyleBtn
                                    required property var modelData
                                    readonly property bool isSelected: (Config.options?.dock.searchStyle ?? "pill") === modelData.value
                                    Layout.fillWidth: true
                                    buttonRadius: popupBackground.radius - popupBackground.padding
                                    horizontalPadding: 10
                                    implicitHeight: 34
                                    implicitWidth: searchStyleRow.implicitWidth + horizontalPadding * 2

                                    releaseAction: () => {
                                        Config.options.dock.searchStyle = searchStyleBtn.modelData.value;
                                        root.close();
                                    }

                                    contentItem: RowLayout {
                                        id: searchStyleRow
                                        anchors {
                                            verticalCenter: parent.verticalCenter
                                            left: parent.left
                                            right: parent.right
                                            leftMargin: searchStyleBtn.horizontalPadding
                                            rightMargin: searchStyleBtn.horizontalPadding
                                        }
                                        spacing: 8

                                        MaterialSymbol {
                                            iconSize: 18
                                            text: searchStyleBtn.isSelected ? "radio_button_checked" : "radio_button_unchecked"
                                            color: searchStyleBtn.isSelected ? Appearance.colors.colPrimary : Appearance.colors.colSubtext
                                            Layout.alignment: Qt.AlignVCenter
                                        }

                                        StyledText {
                                            text: searchStyleBtn.modelData.label
                                            font.pixelSize: Appearance.font.pixelSize.small
                                            color: searchStyleBtn.isSelected ? Appearance.colors.colPrimary : Appearance.colors.colOnLayer0
                                            Layout.fillWidth: true
                                        }
                                    }
                                }
                            }

                            Rectangle {
                                Layout.fillWidth: true
                                implicitHeight: 1
                                color: Appearance.colors.colSubtext
                                opacity: 0.25
                                Layout.topMargin: 2
                                Layout.bottomMargin: 2
                            }

                            RippleButton {
                                id: openOverviewFromSearchMenu
                                Layout.fillWidth: true
                                buttonRadius: popupBackground.radius - popupBackground.padding
                                horizontalPadding: 10
                                implicitHeight: 34
                                implicitWidth: openOverviewRow.implicitWidth + horizontalPadding * 2

                                releaseAction: () => {
                                    Quickshell.execDetached(["qs", "-c", "ii", "ipc", "call", "search", "appsToggle"]);
                                    root.close();
                                }

                                contentItem: RowLayout {
                                    id: openOverviewRow
                                    anchors {
                                        verticalCenter: parent.verticalCenter
                                        left: parent.left
                                        right: parent.right
                                        leftMargin: openOverviewFromSearchMenu.horizontalPadding
                                        rightMargin: openOverviewFromSearchMenu.horizontalPadding
                                    }
                                    spacing: 8

                                    MaterialSymbol {
                                        iconSize: 18
                                        text: "search"
                                        color: Appearance.colors.colOnLayer0
                                        Layout.alignment: Qt.AlignVCenter
                                    }

                                    StyledText {
                                        text: Translation.tr("Open search")
                                        font.pixelSize: Appearance.font.pixelSize.small
                                        color: Appearance.colors.colOnLayer0
                                        Layout.fillWidth: true
                                    }
                                }
                            }
                        }
                    }

                    // =========================================================
                    // 3. Context Menu for Regular Applications
                    // =========================================================
                    Loader {
                        Layout.fillWidth: true
                        active: !root.isAppsButton && !root.isFolderButton && !root.isSearchWidget
                        visible: !root.isAppsButton && !root.isFolderButton && !root.isSearchWidget
                        sourceComponent: ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 2

                            // Desktop actions from .desktop file
                            Repeater {
                                model: (root.desktopEntry && root.desktopEntry.actions) ? root.desktopEntry.actions : []
                                delegate: RippleButton {
                                    id: desktopActionBtn
                                    required property var modelData
                                    Layout.fillWidth: true
                                    buttonRadius: popupBackground.radius - popupBackground.padding
                                    horizontalPadding: 10
                                    implicitHeight: 34
                                    implicitWidth: actionRow.implicitWidth + horizontalPadding * 2

                                    releaseAction: () => {
                                        desktopActionBtn.modelData?.execute();
                                        root.close();
                                    }

                                    contentItem: RowLayout {
                                        id: actionRow
                                        anchors {
                                            verticalCenter: parent.verticalCenter
                                            left: parent.left
                                            right: parent.right
                                            leftMargin: desktopActionBtn.horizontalPadding
                                            rightMargin: desktopActionBtn.horizontalPadding
                                        }
                                        spacing: 8

                                        Item {
                                            implicitWidth: 18
                                            implicitHeight: 18
                                            Layout.alignment: Qt.AlignVCenter

                                            Loader {
                                                anchors.centerIn: parent
                                                active: desktopActionBtn.modelData?.icon?.length > 0
                                                sourceComponent: IconImage {
                                                    asynchronous: true
                                                    source: Quickshell.iconPath(desktopActionBtn.modelData.icon, "application-x-executable")
                                                    implicitSize: 18
                                                    mipmap: true
                                                }
                                            }

                                            Loader {
                                                anchors.centerIn: parent
                                                active: !(desktopActionBtn.modelData?.icon?.length > 0)
                                                sourceComponent: MaterialSymbol {
                                                    iconSize: 18
                                                    text: "play_arrow"
                                                    color: Appearance.colors.colOnLayer0
                                                }
                                            }
                                        }

                                        StyledText {
                                            text: desktopActionBtn.modelData?.name ?? ""
                                            font.pixelSize: Appearance.font.pixelSize.small
                                            color: Appearance.colors.colOnLayer0
                                            elide: Text.ElideRight
                                            Layout.fillWidth: true
                                        }
                                    }
                                }
                            }

                            // Separator after desktop actions if any
                            Rectangle {
                                Layout.fillWidth: true
                                implicitHeight: 1
                                color: Appearance.colors.colSubtext
                                opacity: 0.25
                                Layout.topMargin: 2
                                Layout.bottomMargin: 2
                                visible: (root.desktopEntry?.actions?.length ?? 0) > 0
                            }

                            // "New window" action
                            RippleButton {
                                id: newWindowBtn
                                Layout.fillWidth: true
                                buttonRadius: popupBackground.radius - popupBackground.padding
                                horizontalPadding: 10
                                implicitHeight: 34
                                implicitWidth: newWindowRow.implicitWidth + horizontalPadding * 2

                                releaseAction: () => {
                                    if (root.desktopEntry) {
                                        root.desktopEntry.execute();
                                    } else if (root.appId) {
                                        Quickshell.execDetached([root.appId]);
                                    }
                                    root.close();
                                }

                                contentItem: RowLayout {
                                    id: newWindowRow
                                    anchors {
                                        verticalCenter: parent.verticalCenter
                                        left: parent.left
                                        right: parent.right
                                        leftMargin: newWindowBtn.horizontalPadding
                                        rightMargin: newWindowBtn.horizontalPadding
                                    }
                                    spacing: 8

                                    MaterialSymbol {
                                        iconSize: 18
                                        text: "add"
                                        color: Appearance.colors.colOnLayer0
                                        Layout.alignment: Qt.AlignVCenter
                                    }

                                    StyledText {
                                        text: Translation.tr("New window")
                                        font.pixelSize: Appearance.font.pixelSize.small
                                        color: Appearance.colors.colOnLayer0
                                        Layout.fillWidth: true
                                    }
                                }
                            }

                            // "Close window" / "Close all windows" action (only when hasWindows)
                            RippleButton {
                                id: closeWindowBtn
                                visible: root.hasWindows
                                Layout.fillWidth: true
                                buttonRadius: popupBackground.radius - popupBackground.padding
                                horizontalPadding: 10
                                implicitHeight: 34
                                implicitWidth: closeWindowRow.implicitWidth + horizontalPadding * 2

                                releaseAction: () => {
                                    const toplevels = root.appTopLevel?.toplevels ?? [];
                                    for (let i = 0; i < toplevels.length; i++) {
                                        toplevels[i]?.close();
                                    }
                                    root.close();
                                }

                                contentItem: RowLayout {
                                    id: closeWindowRow
                                    anchors {
                                        verticalCenter: parent.verticalCenter
                                        left: parent.left
                                        right: parent.right
                                        leftMargin: closeWindowBtn.horizontalPadding
                                        rightMargin: closeWindowBtn.horizontalPadding
                                    }
                                    spacing: 8

                                    MaterialSymbol {
                                        iconSize: 18
                                        text: "close"
                                        color: Appearance.colors.colOnLayer0
                                        Layout.alignment: Qt.AlignVCenter
                                    }

                                    StyledText {
                                        text: (root.appTopLevel?.toplevels?.length ?? 0) > 1
                                            ? Translation.tr("Close all windows")
                                            : Translation.tr("Close window")
                                        font.pixelSize: Appearance.font.pixelSize.small
                                        color: Appearance.colors.colOnLayer0
                                        Layout.fillWidth: true
                                    }
                                }
                            }

                            // "Force kill" action (only when hasWindows)
                            RippleButton {
                                id: forceKillBtn
                                visible: root.hasWindows
                                Layout.fillWidth: true
                                buttonRadius: popupBackground.radius - popupBackground.padding
                                horizontalPadding: 10
                                implicitHeight: 34
                                implicitWidth: forceKillRow.implicitWidth + horizontalPadding * 2

                                releaseAction: () => {
                                    const toplevels = root.appTopLevel?.toplevels ?? [];
                                    let pids = new Set();
                                    for (let i = 0; i < toplevels.length; i++) {
                                        const t = toplevels[i];
                                        const client = HyprlandData.clientForToplevel(t);
                                        if (client && client.pid) {
                                            pids.add(client.pid);
                                        }
                                        if (t?.HyprlandToplevel?.address) {
                                            Hyprland.dispatch(`hl.dsp.window.close({window = "address:0x${t.HyprlandToplevel.address}"})`);
                                        }
                                    }
                                    const lowerId = (root.appId || "").toLowerCase();
                                    for (let win of (HyprlandData.windowList || [])) {
                                        if ((win.class && win.class.toLowerCase() === lowerId) ||
                                            (win.initialClass && win.initialClass.toLowerCase() === lowerId)) {
                                            if (win.pid) pids.add(win.pid);
                                        }
                                    }
                                    for (let pid of pids) {
                                        Quickshell.execDetached(["kill", "-9", pid.toString()]);
                                    }
                                    root.close();
                                }

                                contentItem: RowLayout {
                                    id: forceKillRow
                                    anchors {
                                        verticalCenter: parent.verticalCenter
                                        left: parent.left
                                        right: parent.right
                                        leftMargin: forceKillBtn.horizontalPadding
                                        rightMargin: forceKillBtn.horizontalPadding
                                    }
                                    spacing: 8

                                    MaterialSymbol {
                                        iconSize: 18
                                        text: "cancel"
                                        color: Appearance.m3colors.m3error
                                        Layout.alignment: Qt.AlignVCenter
                                    }

                                    StyledText {
                                        text: Translation.tr("Force kill")
                                        font.pixelSize: Appearance.font.pixelSize.small
                                        color: Appearance.m3colors.m3error
                                        Layout.fillWidth: true
                                    }
                                }
                            }

                            // Separator before Unpin / Pin
                            Rectangle {
                                Layout.fillWidth: true
                                implicitHeight: 1
                                color: Appearance.colors.colSubtext
                                opacity: 0.25
                                Layout.topMargin: 2
                                Layout.bottomMargin: 2
                            }

                            // Pin / Unpin button at the very end
                            RippleButton {
                                id: pinToggleBtn
                                Layout.fillWidth: true
                                buttonRadius: popupBackground.radius - popupBackground.padding
                                horizontalPadding: 10
                                implicitHeight: 34
                                implicitWidth: pinToggleRow.implicitWidth + horizontalPadding * 2

                                releaseAction: () => {
                                    TaskbarApps.togglePin(root.appId);
                                    root.close();
                                }

                                contentItem: RowLayout {
                                    id: pinToggleRow
                                    anchors {
                                        verticalCenter: parent.verticalCenter
                                        left: parent.left
                                        right: parent.right
                                        leftMargin: pinToggleBtn.horizontalPadding
                                        rightMargin: pinToggleBtn.horizontalPadding
                                    }
                                    spacing: 8

                                    MaterialSymbol {
                                        iconSize: 18
                                        text: root.isPinned ? "keep_off" : "keep"
                                        color: Appearance.colors.colOnLayer0
                                        Layout.alignment: Qt.AlignVCenter
                                    }

                                    StyledText {
                                        text: root.isPinned
                                            ? Translation.tr("Unpin from taskbar")
                                            : Translation.tr("Pin to taskbar")
                                        font.pixelSize: Appearance.font.pixelSize.small
                                        color: Appearance.colors.colOnLayer0
                                        Layout.fillWidth: true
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
