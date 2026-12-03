import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

import Logos.Theme
import Logos.Controls

import "../controls"

// The confirmation before Reset and restart deletes the node's database, from
// the Node page and from Settings alike. `path` is the folder it names, and the
// one confirmed() hands back to be deleted.
LogosDialog {
    id: root

    property string path: ""

    signal confirmed(string path)

    function ask(path) {
        root.path = path
        root.open()
    }

    readonly property Item hostOverlay: Overlay.overlay
    parent: hostOverlay
    anchors.centerIn: parent
    modal: true
    width: hostOverlay ? Math.min(480, hostOverlay.width - 2 * Theme.spacing.xxlarge) : 480

    title: qsTr("Reset the database?")

    contentItem: ColumnLayout {
        spacing: Theme.spacing.small

        LogosText {
            Layout.fillWidth: true
            text: qsTr("The node stops, the folder below is deleted, and the node starts "
                       + "again and re-syncs the chain from its peers. Your keys and config "
                       + "files stay; PoW tickets mined but not yet claimed are lost.")
            wrapMode: Text.WordWrap
            color: Theme.palette.textSecondary
            font.pixelSize: Theme.typography.secondaryText
        }

        HashRow {
            Layout.fillHeight: false
            label: qsTr("Database")
            labelWidth: 72
            value: root.path
        }
    }

    leftActions: [
        LogosButton {
            objectName: "resetDatabaseCancel"
            text: qsTr("Cancel")
            onClicked: root.close()
        }
    ]
    rightActions: [
        LogosButton {
            objectName: "resetDatabaseConfirm"
            variant: LogosButton.Variant.Primary
            text: qsTr("Delete and restart")
            onClicked: {
                root.close()
                root.confirmed(root.path)
            }
        }
    ]
}
