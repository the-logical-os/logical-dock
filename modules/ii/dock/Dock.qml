import qs.services
import qs.modules.common
import qs.modules.common.widgets
import qs.modules.common.functions
import QtQuick
import QtQuick.Layouts
import Quickshell.Io
import Quickshell
import Quickshell.Wayland

Scope { // Scope
    id: root
    property bool pinned: Config.options?.dock.pinnedOnStartup ?? false
    property real dragDockHeight: Config.options?.dock.height ?? 56
    property bool isResizingDock: false
    property real effectiveDockHeight: isResizingDock ? dragDockHeight : (Config.options?.dock.height ?? 56)
    readonly property real dockScale: effectiveDockHeight / 56.0

    Behavior on effectiveDockHeight {
        enabled: !root.isResizingDock
        NumberAnimation {
            duration: 160
            easing.type: Easing.OutCubic
        }
    }

    Variants {
        // For each monitor
        model: Quickshell.screens

        PanelWindow {
            id: dockRoot
            // Window
            required property var modelData
            screen: modelData

            property real dockElevation: 8
            property bool reveal: root.pinned || (Config.options?.dock.hoverToReveal && (dockMouseArea.containsMouse || dockDropArea.containsDrag)) || dockApps.requestDockShow || root.isResizingDock || dockSearchWidget.inputFocused || (!ToplevelManager.activeToplevel?.activated)

            anchors {
                bottom: true
                left: true
                right: true
            }

            readonly property real activeSurfaceHeight: root.effectiveDockHeight + dockElevation + Appearance.sizes.hyprlandGapsOut
            readonly property real maxSurfaceHeight: 96 + dockElevation + Appearance.sizes.hyprlandGapsOut

            // Keep exclusiveZone tied to committed config height so tiled windows don't relayout every pixel during resize
            exclusiveZone: root.pinned ? ((Config.options?.dock.height ?? 56) + Appearance.sizes.hyprlandGapsOut) : 0

            implicitWidth: dockBackground.implicitWidth
            WlrLayershell.namespace: "quickshell:dock"
            WlrLayershell.keyboardFocus: dockSearchWidget.inputFocused ? WlrKeyboardFocus.OnDemand : WlrKeyboardFocus.None
            color: "transparent"

            // Constant max height eliminates Wayland LayerShell surface resizes/configure lag during drag
            implicitHeight: maxSurfaceHeight

            mask: Region {
                item: dockMouseArea
            }

            MouseArea {
                id: dockMouseArea
                height: dockRoot.activeSurfaceHeight
                anchors {
                    bottom: parent.bottom
                    bottomMargin: dockRoot.reveal ? 0 : Config.options?.dock.hoverToReveal ? -(dockRoot.activeSurfaceHeight - Config.options.dock.hoverRegionHeight) : -(dockRoot.activeSurfaceHeight + 1)
                    horizontalCenter: parent.horizontalCenter
                }
                implicitWidth: dockHoverRegion.implicitWidth + dockRoot.dockElevation * 2
                hoverEnabled: true

                Process {
                    id: dockDropCheckProcess
                    property string candidatePath: ""
                    command: ["test", "-d", candidatePath]
                    onExited: (exitCode) => {
                        if (exitCode === 0 && candidatePath !== "") {
                            TaskbarApps.pinFolder(candidatePath);
                        }
                        candidatePath = "";
                    }
                }

                DropArea {
                    id: dockDropArea
                    anchors.fill: parent
                    z: -1
                    onEntered: (drag) => {
                        if (drag.hasUrls) {
                            drag.acceptProposedAction();
                            const mappedX = dockMouseArea.mapToItem(dockApps, drag.x, drag.y).x;
                            dockApps.handleExternalDragEnter(drag, mappedX);
                        }
                    }
                    onPositionChanged: (drag) => {
                        if (drag.hasUrls) {
                            drag.acceptProposedAction();
                            const mappedX = dockMouseArea.mapToItem(dockApps, drag.x, drag.y).x;
                            dockApps.handleExternalDragMove(mappedX);
                        }
                    }
                    onExited: dockApps.handleExternalDragExit()
                    onDropped: (drop) => {
                        if (dockApps.externalFolderDragActive) {
                            dockApps.commitExternalFolderDrop(drop.urls);
                            drop.acceptProposedAction();
                            return;
                        }
                        dockApps.resetExternalFolderDrag();
                        if (drop.hasUrls && drop.urls.length > 0) {
                            let p = FileUtils.trimFileProtocol(drop.urls[0].toString());
                            try { p = decodeURIComponent(p); } catch (e) {}
                            if (p) {
                                dockDropCheckProcess.candidatePath = p;
                                dockDropCheckProcess.running = true;
                                drop.acceptProposedAction();
                            }
                        }
                    }
                }

                Behavior on anchors.bottomMargin {
                    enabled: !root.isResizingDock
                    animation: Appearance.animation.elementMoveFast.numberAnimation.createObject(this)
                }

                Item {
                    id: dockHoverRegion
                    anchors.fill: parent
                    implicitWidth: dockBackground.implicitWidth

                    Item { // Wrapper for the dock background
                        id: dockBackground
                        anchors {
                            top: parent.top
                            bottom: parent.bottom
                            horizontalCenter: parent.horizontalCenter
                        }

                        implicitWidth: dockRow.implicitWidth + dockRow.padding * 2

                        StyledRectangularShadow {
                            target: dockVisualBackground
                        }
                        Rectangle { // The real rectangle that is visible
                            id: dockVisualBackground
                            property real margin: dockRoot.dockElevation
                            anchors.fill: parent
                            anchors.topMargin: dockRoot.dockElevation
                            anchors.bottomMargin: Appearance.sizes.hyprlandGapsOut
                            color: Appearance.colors.colLayer0
                            border.width: 1
                            border.color: Appearance.colors.colLayer0Border
                            radius: Appearance.rounding.large * root.dockScale
                        }

                        RowLayout {
                            id: dockRow
                            anchors.top: dockVisualBackground.top
                            anchors.bottom: dockVisualBackground.bottom
                            anchors.horizontalCenter: parent.horizontalCenter
                            spacing: 3 * root.dockScale
                            property real padding: 5 * root.dockScale

                            Item {
                                id: pinButtonGroup
                                Layout.alignment: Qt.AlignVCenter
                                implicitWidth: pinButton.implicitWidth
                                implicitHeight: pinButton.implicitHeight
                                property real entranceY: 40
                                property real entranceOpacity: 0.0
                                property real entranceScale: 0.85
                                opacity: entranceOpacity
                                transform: [
                                    Translate { y: pinButtonGroup.entranceY },
                                    Scale {
                                        origin.x: pinButtonGroup.width / 2
                                        origin.y: pinButtonGroup.height
                                        xScale: pinButtonGroup.entranceScale
                                        yScale: pinButtonGroup.entranceScale
                                    }
                                ]

                                ParallelAnimation {
                                    running: true
                                    NumberAnimation {
                                        target: pinButtonGroup
                                        property: "entranceY"
                                        from: 40
                                        to: 0
                                        duration: 260
                                        easing.type: Easing.OutCubic
                                    }
                                    NumberAnimation {
                                        target: pinButtonGroup
                                        property: "entranceOpacity"
                                        from: 0.0
                                        to: 1.0
                                        duration: 220
                                        easing.type: Easing.OutCubic
                                    }
                                    NumberAnimation {
                                        target: pinButtonGroup
                                        property: "entranceScale"
                                        from: 0.88
                                        to: 1.0
                                        duration: 260
                                        easing.type: Easing.OutCubic
                                    }
                                }

                                RippleButton {
                                    id: pinButton
                                    anchors.centerIn: parent
                                    readonly property real baseSize: 35 * root.dockScale
                                    implicitWidth: baseSize
                                    implicitHeight: down ? (baseSize + 20 * root.dockScale) : baseSize
                                    buttonRadius: Appearance.rounding.normal * root.dockScale
                                    buttonRadiusPressed: Appearance.rounding.small * root.dockScale
                                    toggled: root.pinned
                                    onClicked: root.pinned = !root.pinned

                                    Behavior on implicitHeight {
                                        enabled: !root.isResizingDock
                                        NumberAnimation {
                                            duration: 200
                                            easing.type: Easing.OutCubic
                                        }
                                    }

                                    contentItem: MaterialSymbol {
                                        text: "keep"
                                        horizontalAlignment: Text.AlignHCenter
                                        iconSize: Appearance.font.pixelSize.larger * root.dockScale
                                        color: root.pinned ? Appearance.m3colors.m3onPrimary : Appearance.colors.colOnLayer0
                                    }
                                }
                            }
                            DockSeparator { id: dockSeparator; dockScope: root }
                            DockAppButton {
                                id: appsButton
                                Layout.fillHeight: true
                                Layout.topMargin: 0
                                Layout.bottomMargin: 0
                                delegateIndex: -10
                                appListRoot: dockApps
                                appToplevel: ({ appId: "apps", pinned: true, toplevels: [] })
                            }
                            DockSearchWidget {
                                id: dockSearchWidget
                                appListRoot: dockApps
                            }
                            DockApps {
                                id: dockApps
                                dockScope: root
                                buttonPadding: dockRow.padding
                            }
                        }
                    }
                }
            }
        }
    }
}
