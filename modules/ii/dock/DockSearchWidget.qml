pragma ComponentBehavior: Bound

import qs.modules.common
import qs.modules.common.functions
import qs.modules.common.widgets
import qs.services
import Qt5Compat.GraphicalEffects
import QtQuick
import QtQuick.Layouts
import Quickshell

Item {
    id: root

    property var appListRoot: null
    readonly property bool isSearchWidget: true
    readonly property bool isSeparator: false

    readonly property string searchStyle: Config.options?.dock.searchStyle ?? "pill"
    readonly property bool isSquircleMode: Config.options?.dock.squircleTiles ?? false
    readonly property real dockHeight: appListRoot ? appListRoot.effectiveDockHeight : (Config.options?.dock.height ?? 56)
    readonly property real dockScale: dockHeight / 56.0
    readonly property real tileSize: 42 * dockScale
    readonly property real squircleRadius: tileSize * (10.0 / 42.0)
    readonly property bool isActive: searchStyle !== "off"
    readonly property bool inputFocused: searchStyle === "input" && searchField.activeFocus

    readonly property real targetWidth: {
        switch (searchStyle) {
        case "off":
            return 0;
        case "icon":
            return tileSize + (isSquircleMode ? 2 : 4) * dockScale;
        case "pill":
            return 146 * dockScale;
        case "input":
            return 210 * dockScale;
        default:
            return 146 * dockScale;
        }
    }

    Layout.fillHeight: true
    Layout.topMargin: 0
    Layout.bottomMargin: 0
    implicitWidth: targetWidth
    width: implicitWidth
    visible: width > 0.5
    clip: width < targetWidth - 1

    Behavior on implicitWidth {
        enabled: !(root.appListRoot?.isResizingDock ?? false)
        NumberAnimation {
            duration: 200
            easing.type: Easing.OutCubic
        }
    }

    // Matching staircase entrance animation
    property real entranceY: 40
    property real entranceOpacity: 0.0
    property real entranceScale: 0.88

    SequentialAnimation {
        running: true
        PauseAnimation {
            duration: (root.appListRoot?.startupStaggerActive) ? 24 : 0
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

    function openSearchCenter() {
        if (root.appListRoot) {
            root.appListRoot.closeFolderPopup();
        }
        Quickshell.execDetached(["qs", "-c", "ii", "ipc", "call", "search", "toggle"]);
    }

    function openContextMenu() {
        if (root.appListRoot) {
            root.appListRoot.openContextMenuForButton(root);
        }
    }

    onSearchStyleChanged: {
        if (searchStyle !== "input" && searchField.activeFocus) {
            searchField.text = "";
            searchField.focus = false;
        }
    }

    Item {
        id: container
        anchors.fill: parent
        opacity: root.entranceOpacity
        transform: [
            Translate { y: root.entranceY },
            Scale {
                origin.x: container.width / 2
                origin.y: container.height
                xScale: root.entranceScale
                yScale: root.entranceScale
            }
        ]

        // =========================================================
        // Mode 1: "icon" (Magnifying glass button, matches DockAppButton)
        // =========================================================
        Item {
            id: iconModeItem
            anchors.fill: parent
            visible: root.searchStyle === "icon"

            PopupToolTip {
                extraVisibleCondition: iconMouse.containsMouse
                verticalMargin: 8
                text: Translation.tr("Search")
            }

            Rectangle {
                id: iconButtonRect
                anchors.centerIn: parent
                width: root.isSquircleMode ? root.tileSize : (48 * root.dockScale)
                height: width
                radius: root.isSquircleMode ? root.squircleRadius : (Appearance.rounding.verysmall * root.dockScale)
                color: (!root.isSquircleMode && iconMouse.containsMouse)
                    ? ColorUtils.transparentize(Appearance.colors.colOnLayer0, 0.92)
                    : "transparent"

                Behavior on color {
                    ColorAnimation { duration: 140 }
                }

                // Squircle backdrop matching DockAppButton
                Loader {
                    anchors.fill: parent
                    active: root.isSquircleMode
                    visible: active
                    sourceComponent: Rectangle {
                        id: squircleBg
                        anchors.fill: parent
                        radius: root.squircleRadius
                        color: "transparent"
                        border.width: 1
                        border.color: ColorUtils.transparentize(Appearance.colors.colOnLayer0, 0.89)

                        layer.enabled: true
                        layer.effect: OpacityMask {
                            maskSource: Rectangle {
                                width: squircleBg.width
                                height: squircleBg.height
                                radius: squircleBg.radius
                            }
                        }

                        Rectangle {
                            id: tintSource
                            anchors.fill: parent
                            color: Appearance.colors.colPrimary
                        }
                        ShaderEffectSource {
                            id: tintBlurSource
                            sourceItem: tintSource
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
                            source: tintBlurSource
                            radius: 64
                            opacity: 0.30
                        }
                        Rectangle {
                            anchors.fill: parent
                            color: iconMouse.containsMouse
                                ? ColorUtils.transparentize(Appearance.colors.colOnLayer0, 0.93)
                                : "transparent"
                            Behavior on color {
                                ColorAnimation { duration: 120 }
                            }
                        }
                    }
                }

                MaterialSymbol {
                    anchors.centerIn: parent
                    text: "search"
                    iconSize: root.tileSize * (root.isSquircleMode ? 0.52 : 0.57)
                    color: Appearance.colors.colOnLayer0
                }

                scale: iconMouse.pressed ? 0.86 : 1.0
                Behavior on scale {
                    NumberAnimation { duration: 90; easing.type: Easing.OutCubic }
                }
            }

            MouseArea {
                id: iconMouse
                anchors.fill: parent
                hoverEnabled: true
                acceptedButtons: Qt.LeftButton | Qt.RightButton
                onClicked: mouse => {
                    if (mouse.button === Qt.RightButton) {
                        root.openContextMenu();
                    } else if (mouse.button === Qt.LeftButton) {
                        root.openSearchCenter();
                    }
                }
            }
        }

        // =========================================================
        // Mode 2: "pill" (Windows 11-style Search pill button)
        // =========================================================
        Item {
            id: pillModeItem
            anchors.fill: parent
            visible: root.searchStyle === "pill"

            Rectangle {
                id: pillBg
                anchors.verticalCenter: parent.verticalCenter
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.leftMargin: 3 * root.dockScale
                anchors.rightMargin: 3 * root.dockScale
                height: root.isSquircleMode ? root.tileSize : (36 * root.dockScale)
                radius: root.isSquircleMode ? root.squircleRadius : Appearance.rounding.full
                color: pillMouse.containsMouse
                    ? Appearance.colors.colLayer1Hover
                    : Appearance.colors.colLayer1
                border.width: 1
                border.color: ColorUtils.transparentize(Appearance.colors.colLayer0Border, 0.2)

                Behavior on color {
                    ColorAnimation { duration: 140 }
                }
                Behavior on border.color {
                    ColorAnimation { duration: 140 }
                }

                scale: pillMouse.pressed ? 0.96 : 1.0
                Behavior on scale {
                    NumberAnimation { duration: 90; easing.type: Easing.OutCubic }
                }

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 12 * root.dockScale
                    anchors.rightMargin: 12 * root.dockScale
                    spacing: 8 * root.dockScale

                    MaterialSymbol {
                        text: "search"
                        iconSize: 18 * root.dockScale
                        color: Appearance.colors.colOnLayer0
                        Layout.alignment: Qt.AlignVCenter
                    }

                    StyledText {
                        text: Translation.tr("Search")
                        font.pixelSize: Appearance.font.pixelSize.small * root.dockScale
                        color: Appearance.colors.colSubtext
                        elide: Text.ElideRight
                        Layout.fillWidth: true
                        Layout.alignment: Qt.AlignVCenter
                    }
                }
            }

            MouseArea {
                id: pillMouse
                anchors.fill: parent
                hoverEnabled: true
                acceptedButtons: Qt.LeftButton | Qt.RightButton
                onClicked: mouse => {
                    if (mouse.button === Qt.RightButton) {
                        root.openContextMenu();
                    } else if (mouse.button === Qt.LeftButton) {
                        root.openSearchCenter();
                    }
                }
            }
        }

        // =========================================================
        // Mode 3: "input" (Live search input field that opens Overview on typing)
        // =========================================================
        Item {
            id: inputModeItem
            anchors.fill: parent
            visible: root.searchStyle === "input"

            Rectangle {
                id: inputBg
                anchors.verticalCenter: parent.verticalCenter
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.leftMargin: 3 * root.dockScale
                anchors.rightMargin: 3 * root.dockScale
                height: root.isSquircleMode ? root.tileSize : (36 * root.dockScale)
                radius: root.isSquircleMode ? root.squircleRadius : Appearance.rounding.full
                color: searchField.activeFocus
                    ? Appearance.colors.colLayer2
                    : (inputHoverArea.containsMouse ? Appearance.colors.colLayer1Hover : Appearance.colors.colLayer1)
                border.width: searchField.activeFocus ? 1.5 : 1
                border.color: searchField.activeFocus
                    ? Appearance.colors.colPrimary
                    : ColorUtils.transparentize(Appearance.colors.colLayer0Border, 0.15)

                Behavior on color {
                    ColorAnimation { duration: 140 }
                }
                Behavior on border.color {
                    ColorAnimation { duration: 140 }
                }

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 12 * root.dockScale
                    anchors.rightMargin: 12 * root.dockScale
                    spacing: 8 * root.dockScale

                    MaterialSymbol {
                        text: "search"
                        iconSize: 18 * root.dockScale
                        color: searchField.activeFocus
                            ? Appearance.colors.colPrimary
                            : Appearance.colors.colOnLayer0
                        Layout.alignment: Qt.AlignVCenter
                    }

                    Item {
                        Layout.fillWidth: true
                        Layout.fillHeight: true

                        StyledText {
                            anchors.verticalCenter: parent.verticalCenter
                            anchors.left: parent.left
                            anchors.right: parent.right
                            text: Translation.tr("Search...")
                            font.pixelSize: Appearance.font.pixelSize.small * root.dockScale
                            color: Appearance.colors.colSubtext
                            elide: Text.ElideRight
                            visible: searchField.text.length === 0
                        }

                        TextInput {
                            id: searchField
                            anchors.verticalCenter: parent.verticalCenter
                            anchors.left: parent.left
                            anchors.right: parent.right
                            color: Appearance.colors.colOnLayer1
                            selectionColor: Appearance.colors.colSecondaryContainer
                            selectedTextColor: Appearance.colors.colOnSecondaryContainer
                            font.family: Appearance.font.family.main
                            font.pixelSize: Appearance.font.pixelSize.small * root.dockScale
                            font.hintingPreference: Font.PreferFullHinting
                            clip: true
                            selectByMouse: true
                            cursorVisible: activeFocus
                            onActiveFocusChanged: {
                                if (!activeFocus) {
                                    focus = false;
                                    text = "";
                                }
                            }

                            onTextEdited: {
                                if (text !== "") {
                                    text = "";
                                    focus = false;
                                    if (root.appListRoot) {
                                        root.appListRoot.closeFolderPopup();
                                    }
                                    Quickshell.execDetached(["qs", "-c", "ii", "ipc", "call", "search", "appsToggle"]);
                                }
                            }

                            Keys.onPressed: event => {
                                if (event.key === Qt.Key_Escape) {
                                    searchField.text = "";
                                    searchField.focus = false;
                                    event.accepted = true;
                                } else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                                    searchField.text = "";
                                    searchField.focus = false;
                                    root.openSearchCenter();
                                    event.accepted = true;
                                }
                            }
                        }
                    }
                }
            }

            MouseArea {
                id: inputHoverArea
                anchors.fill: parent
                hoverEnabled: true
                acceptedButtons: Qt.LeftButton | Qt.RightButton
                cursorShape: Qt.IBeamCursor
                onClicked: mouse => {
                    if (mouse.button === Qt.RightButton) {
                        root.openContextMenu();
                    } else if (mouse.button === Qt.LeftButton) {
                        if (root.appListRoot) {
                            root.appListRoot.closeFolderPopup();
                        }
                        searchField.forceActiveFocus();
                    }
                }
            }
        }
    }
}
