import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

import Logos.Theme
import Logos.Controls

import "powDefaults.js" as PowDefaults

// The node's auto-claim targets, set up from the node's own default or changed.
// Saving writes them to the config and restarts the node, which reads its
// targets when it starts and then turns auto-claim on by itself.
LogosDialog {
    id: root

    // Rows { address, name, label, … } of the node's accounts.
    property var accounts: []
    property var balances: ({})
    property bool busy: false
    property string errorMessage: ""

    signal saveRequested(var targets)

    // Starts from `targets` ({ public_key, threshold }), or from the node's
    // default without. Taken here, not bound, so an account list published while
    // the dialog is open can't wipe what the user changed.
    function begin(targets) {
        root.busy = false
        root.errorMessage = ""
        d.changing = targets !== undefined
        d.startTargets = d.changing ? targets : PowDefaults.nodeDefaultTargets(root.accounts)
        targetsView.reset()
        root.open()
    }

    QtObject {
        id: d
        property var startTargets: []
        property bool changing: false
    }

    readonly property Item hostOverlay: Overlay.overlay
    parent: hostOverlay
    anchors.centerIn: parent

    title: d.changing ? qsTr("Change auto-claim targets") : qsTr("Set up auto-claim")
    modal: true
    closePolicy: root.busy ? Popup.NoAutoClose
                           : Popup.CloseOnEscape | Popup.CloseOnPressOutside
    width: hostOverlay ? Math.min(600, hostOverlay.width - 2 * Theme.spacing.xxlarge) : 600
    readonly property real maxHeight:
        hostOverlay ? hostOverlay.height - 2 * Theme.spacing.xxlarge : 600
    height: Math.min(implicitHeight, maxHeight)

    contentItem: ColumnLayout {
        spacing: Theme.spacing.medium

        PowAutoClaimTargets {
            id: targetsView
            objectName: "autoClaimSetupTargets"
            handlePrefix: "setupPow"
            Layout.fillWidth: true
            accounts: root.accounts
            balances: root.balances
            initialTargets: d.startTargets
            busy: root.busy
        }

        LogosNotice {
            objectName: "autoClaimSetupAllMet"
            Layout.fillWidth: true
            shown: targetsView.everyTargetMet
            severity: LogosNotice.Warning
            title: qsTr("Auto-claim would turn straight back off")
            message: qsTr("Every account here already holds its threshold. Add another "
                          + "account, or remove one and add it again with a higher threshold "
                          + "or No cap.")
        }

        LogosText {
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            text: qsTr("Saving restarts the node: it reads these when it starts.")
            color: Theme.palette.textSecondary
            font.pixelSize: Theme.typography.secondaryText
        }

        LogosNotice {
            objectName: "autoClaimSetupError"
            Layout.fillWidth: true
            shown: root.errorMessage.length > 0
            severity: LogosNotice.Error
            title: qsTr("Auto-claim was not set up")
            message: root.errorMessage
        }
    }

    leftActions: [
        LogosButton {
            objectName: "autoClaimSetupCancel"
            text: qsTr("Cancel")
            enabled: !root.busy
            onClicked: root.close()
        }
    ]
    rightActions: [
        LogosButton {
            objectName: "autoClaimSetupSave"
            variant: LogosButton.Variant.Primary
            text: root.busy ? qsTr("Saving…") : qsTr("Save & restart")
            enabled: !root.busy && targetsView.targetCount > 0 && !targetsView.everyTargetMet
            onClicked: root.saveRequested(targetsView.targets())
        }
    ]
}
