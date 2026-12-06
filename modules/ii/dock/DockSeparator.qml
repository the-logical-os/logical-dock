import qs.modules.common
import QtQuick
import QtQuick.Layouts
import Quickshell

Item {
    id: root

    property var dockScope: null
    property var appListRoot: null
    readonly property bool dragging: resizeMouse.pressed
    readonly property real dockScale: {
        const scope = root.dockScope ?? root.appListRoot?.dockScope ?? null;
        const h = scope ? scope.effectiveDockHeight : (root.appListRoot ? root.appListRoot.effectiveDockHeight : (Config.options?.dock.height ?? 56));
        return h / 56.0;
    }

    Layout.topMargin: (typeof dockRow !== "undefined" && dockRow ? dockRow.padding : 5 * dockScale) + Appearance.rounding.normal * dockScale
    Layout.bottomMargin: (typeof dockRow !== "undefined" && dockRow ? dockRow.padding : 5 * dockScale) + Appearance.rounding.normal * dockScale
    Layout.fillHeight: true
    implicitWidth: 9 * dockScale

    opacity: 0.0
    NumberAnimation on opacity {
        from: 0.0
        to: 1.0
        duration: 300
        easing.type: Easing.OutCubic
    }

    Rectangle {
        id: sepLine
        anchors.centerIn: parent
        height: parent.height
        width: (resizeMouse.containsMouse || resizeMouse.pressed) ? 2 : 1
        radius: width / 2
        color: (resizeMouse.containsMouse || resizeMouse.pressed)
            ? Appearance.colors.colPrimary
            : Appearance.colors.colOutlineVariant

        Behavior on width {
            NumberAnimation { duration: 120; easing.type: Easing.OutCubic }
        }
        Behavior on color {
            ColorAnimation { duration: 120 }
        }
    }

    MouseArea {
        id: resizeMouse
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: Qt.SizeVerCursor
        acceptedButtons: Qt.LeftButton

        property real startDistFromBottom: 0
        property real startDockHeight: 56

        function activeScope() {
            return root.dockScope ?? root.appListRoot?.dockScope ?? null;
        }

        function setResizing(active) {
            const scope = activeScope();
            if (scope) {
                scope.isResizingDock = active;
            }
            if (root.appListRoot && root.appListRoot.resizingDock !== undefined) {
                root.appListRoot.resizingDock = active;
            }
        }

        function currentDistFromBottom(mouseY) {
            const win = root.QsWindow?.window;
            const winH = win ? win.height : (typeof dockRoot !== "undefined" ? dockRoot.height : 70);
            const ptInWin = root.mapToItem(null, 0, mouseY);
            return winH - ptInWin.y;
        }

        function commitHeight() {
            const scope = activeScope();
            if (scope && Config.options?.dock) {
                const rounded = Math.round(Math.max(42, Math.min(96, scope.dragDockHeight)));
                scope.dragDockHeight = rounded;
                Config.options.dock.height = rounded;
            }
            setResizing(false);
        }

        onPressed: mouse => {
            const scope = activeScope();
            startDistFromBottom = currentDistFromBottom(mouse.y);
            startDockHeight = scope ? scope.effectiveDockHeight : (Config.options?.dock.height ?? 56);
            if (scope) {
                scope.dragDockHeight = startDockHeight;
            }
            setResizing(true);
        }

        onPositionChanged: mouse => {
            if (!pressed) return;
            const scope = activeScope();
            const delta = currentDistFromBottom(mouse.y) - startDistFromBottom;
            const newHeight = Math.max(42, Math.min(96, startDockHeight + delta));
            if (scope) {
                scope.dragDockHeight = newHeight;
            } else if (Config.options?.dock) {
                Config.options.dock.height = Math.round(newHeight);
            }
        }

        onReleased: commitHeight()
        onCanceled: commitHeight()
    }
}
