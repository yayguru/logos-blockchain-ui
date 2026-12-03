import QtQuick
import QtQuick.Layouts

import Logos.Theme
import Logos.Controls

// One status in a colored strip (UI windows.8): kind = ok | wait | error |
// ready | info. Short text first; an optional detail line under it.
Rectangle {
    id: root

    property string kind: "info"
    property string text: ""
    property string detail: ""

    readonly property color accent: kind === "ok" ? Theme.palette.success
                                  : kind === "wait" ? Theme.palette.warning
                                  : kind === "error" ? Theme.palette.error
                                  : kind === "ready" ? Theme.palette.primary
                                  : Theme.palette.textSecondary

    Layout.fillWidth: true
    visible: text.length > 0
    implicitHeight: col.implicitHeight + 2 * Theme.spacing.small
    radius: Theme.spacing.radiusSmall
    color: Theme.colors.getColor(accent, 0.12)
    border.width: 1
    border.color: Theme.colors.getColor(accent, 0.55)
    Accessible.name: kind + ": " + text + (detail.length ? " " + detail : "")

    Rectangle {
        id: dot
        x: Theme.spacing.small
        y: Theme.spacing.small + 4
        width: 8; height: 8; radius: 4
        color: root.accent
        SequentialAnimation on opacity {
            running: root.kind === "wait" && root.visible
            loops: Animation.Infinite
            NumberAnimation { from: 1; to: 0.25; duration: 600 }
            NumberAnimation { from: 0.25; to: 1; duration: 600 }
            onRunningChanged: if (!running) dot.opacity = 1
        }
    }
    ColumnLayout {
        id: col
        x: Theme.spacing.small + 16
        y: Theme.spacing.small
        width: root.width - x - Theme.spacing.small
        spacing: 2
        LogosText {
            Layout.fillWidth: true
            text: root.text
            color: Theme.palette.text
            font.pixelSize: Theme.typography.primaryText
            font.weight: Theme.typography.weightMedium
            wrapMode: Text.WordWrap
        }
        LogosText {
            Layout.fillWidth: true
            visible: root.detail.length > 0
            text: root.detail
            color: Theme.palette.textSecondary
            font.pixelSize: Theme.typography.secondaryText
            wrapMode: Text.WrapAtWordBoundaryOrAnywhere
        }
    }
}
