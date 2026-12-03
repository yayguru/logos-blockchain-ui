import QtQuick
import QtQuick.Layouts

import Logos.Theme
import Logos.Controls

// The steps of a flow in one line, each colored by its state (UI windows.8):
//   done    ok     green   (Theme.palette.success)
//   current ready  orange  (Theme.palette.primary)
//   wait    wait   yellow  (Theme.palette.warning)
//   error   error  red     (Theme.palette.error)
//   todo    muted  gray
// steps: [{ label: "To", state: "done" }, ...]
RowLayout {
    id: root
    objectName: "stepStrip"

    property var steps: []

    spacing: Theme.spacing.tiny

    function colorOf(state) {
        switch (state) {
        case "done": return Theme.palette.success
        case "current": return Theme.palette.primary
        case "wait": return Theme.palette.warning
        case "error": return Theme.palette.error
        default: return Theme.palette.textMuted
        }
    }

    Repeater {
        model: root.steps
        delegate: RowLayout {
            id: stepRow
            required property var modelData
            required property int index
            readonly property string st: modelData.state || "todo"
            readonly property color accent: root.colorOf(st)
            spacing: Theme.spacing.tiny
            objectName: "step_" + index + "_" + st
            Accessible.name: (index + 1) + " " + (modelData.label || "") + ": " + st

            Rectangle {
                visible: stepRow.index > 0
                Layout.preferredWidth: 16
                Layout.preferredHeight: 2
                Layout.alignment: Qt.AlignVCenter
                radius: 1
                color: root.steps[stepRow.index - 1] && root.steps[stepRow.index - 1].state === "done"
                       ? Theme.palette.success : Theme.palette.borderSubtle
            }
            Rectangle {
                Layout.preferredWidth: 22
                Layout.preferredHeight: 22
                Layout.alignment: Qt.AlignVCenter
                radius: 11
                color: stepRow.st === "todo" ? "transparent" : stepRow.accent
                border.width: stepRow.st === "todo" ? 1 : 0
                border.color: stepRow.accent
                LogosText {
                    anchors.centerIn: parent
                    text: stepRow.st === "done" ? "✓" : (stepRow.st === "error" ? "!" : String(stepRow.index + 1))
                    font.pixelSize: Theme.typography.secondaryText
                    font.weight: Theme.typography.weightBold
                    color: stepRow.st === "todo" ? Theme.palette.textTertiary : Theme.palette.background
                }
            }
            LogosText {
                Layout.alignment: Qt.AlignVCenter
                text: stepRow.modelData.label || ""
                font.pixelSize: Theme.typography.secondaryText
                font.weight: stepRow.st === "current" ? Theme.typography.weightBold : Theme.typography.weightMedium
                color: stepRow.st === "todo" ? Theme.palette.textTertiary
                     : stepRow.st === "current" ? Theme.palette.text : stepRow.accent
            }
        }
    }
    Item { Layout.fillWidth: true }
}
