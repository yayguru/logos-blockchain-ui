pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts

import Logos.Theme
import Logos.Controls

import "infoContent.js" as InfoContent
import "powDefaults.js" as PowDefaults

// Proof-of-Work setup, shown once the user config exists and before the node has
// ever started. That timing is the point: the node reads every value here once,
// when its PoW service starts, so setting them now avoids a "restart required"
// state entirely.
//
// Everything in the node's pow section is editable here, and all of it is
// written by one powConfigure call on Confirm. The defaults are what a desktop
// node wants, so an operator who does not care can pass straight through; the
// fields exist because the node offers no runtime setter for any of them, which
// makes this the only moment before start() when they can be changed.
ColumnLayout {
    id: root

    // --- Public API ---

    // Accounts as plain rows — { address, roles, roleLabel, label } — composed
    // by the backend from the same code that fills the shared AccountsModel.
    // Rows rather than that model because a combo box reads its model once as
    // the popup opens, and the model arrives as a QtRO replica that fills in
    // row data afterwards: the first open would be empty.
    property var accounts: []
    property string defaultThreshold: "100000000"
    property bool busy: false

    // Defaults for the editable mining settings. Never read back from the
    // config: a freshly generated one holds the node's own defaults (every CPU,
    // 4 searches per block, a 300 s claim period), not a choice the user made.
    property int maxThreads: PowDefaults.maxThreads
    property int maxTicketsPerBlock: PowDefaults.maxTicketsPerBlock
    property int claimTickSeconds: PowDefaults.claimTickSeconds

    property bool embedded: false
    readonly property bool valid: d.miningSettingsValid()
    function configJson() { return d.buildConfigJson() }

    spacing: Theme.spacing.medium

    QtObject {
        id: d

        property bool autoThreads: false


        // The validator is the rule; acceptableInput is it being asked. The node
        // types the mining counts as non-zero integers, so a 0 is a
        // deserialization error it only reports at startup — IntValidator's
        // bottom catches it here instead.
        function miningSettingsValid() {
            return (d.autoThreads || maxThreadsField.textInput.acceptableInput)
                && maxTicketsField.textInput.acceptableInput
                && claimTickField.textInput.acceptableInput
        }


        // The whole PoW section in one object, which is what powConfigure takes.
        // The mining knobs go with the targets rather than being written
        // separately, so what this screen displays and what lands in the file
        // cannot drift apart.
        function buildConfigJson() {
            return JSON.stringify({
                max_threads: d.autoThreads ? null : parseInt(maxThreadsField.text),
                max_tickets_per_block: parseInt(maxTicketsField.text),
                tick_seconds: parseInt(claimTickField.text),
                auto_claim_targets: []
            })
        }

    }

    LogosText {
        Layout.alignment: Qt.AlignLeft
        visible: !root.embedded
        font.bold: true
        text: qsTr("Proof of Work")
    }

    LogosText {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        Layout.topMargin: -Theme.spacing.small
        visible: !root.embedded
        text: qsTr("Mining searches for tickets your node can redeem for rewards. These "
                   + "settings are read once when the node starts, so they are set here "
                   + "rather than while it is running.")
        font.pixelSize: Theme.typography.secondaryText
        color: Theme.palette.textSecondary
        wrapMode: Text.WordWrap
    }

    // --- Mining settings ----------------------------------------------------

    LogosText {
        Layout.alignment: Qt.AlignLeft
        visible: root.embedded
        text: qsTr("Mining settings")
        color: Theme.palette.text
        font.pixelSize: Theme.typography.secondaryText
        font.weight: Theme.typography.weightMedium
    }

    LogosText {
        Layout.alignment: Qt.AlignLeft
        visible: !root.embedded
        text: qsTr("Mining")
        font.pixelSize: Theme.typography.secondaryText
        font.weight: Theme.typography.weightMedium
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: Theme.spacing.small
        LogosText {
            id: searchThreadsLabel
            text: qsTr("Search threads")
            font.pixelSize: Theme.typography.secondaryText
            color: Theme.palette.textSecondary
        }
        Item { Layout.fillWidth: true }
        LogosText {
            id: autoThreadsLabel
            text: qsTr("Auto")
            font.pixelSize: Theme.typography.secondaryText
            color: Theme.palette.textSecondary
        }
        LogosSwitch {
            objectName: "powAutoThreadsSwitch"
            checked: d.autoThreads
            Accessible.labelledBy: autoThreadsLabel
            Accessible.name: qsTr("Auto search threads")
            onToggled: d.autoThreads = checked
        }
        LogosTextField {
            id: maxThreadsField
            objectName: "powMaxThreadsField"
            Layout.preferredWidth: 90.
            visible: !d.autoThreads
            Accessible.labelledBy: searchThreadsLabel
            Accessible.name: searchThreadsLabel.text
            Component.onCompleted: text = String(root.maxThreads)
            validator: IntValidator { bottom: 1 }
        }
        LogosInfoButton {
            title: qsTr("Search threads")
            dialogContentItem: InfoSections { info: InfoContent.powSearchThreads }
        }
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: Theme.spacing.small
        LogosText {
            id: maxTicketsLabel
            text: qsTr("Parallel ticket searches per block")
            font.pixelSize: Theme.typography.secondaryText
            color: Theme.palette.textSecondary
        }
        Item { Layout.fillWidth: true }
        LogosTextField {
            id: maxTicketsField
            objectName: "powMaxTicketsField"
            Layout.preferredWidth: 90
            Accessible.labelledBy: maxTicketsLabel
            Accessible.name: maxTicketsLabel.text
            Component.onCompleted: text = String(root.maxTicketsPerBlock)
            validator: IntValidator { bottom: 1 }
        }
        LogosInfoButton {
            title: qsTr("Parallel ticket searches per block")
            dialogContentItem: InfoSections { info: InfoContent.powTicketsPerBlock }
        }
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: Theme.spacing.small
        LogosText {
            id: claimTickLabel
            text: qsTr("Claim attempt period (seconds)")
            font.pixelSize: Theme.typography.secondaryText
            color: Theme.palette.textSecondary
        }
        Item { Layout.fillWidth: true }
        LogosTextField {
            id: claimTickField
            objectName: "powClaimTickField"
            Layout.preferredWidth: 90
            Accessible.labelledBy: claimTickLabel
            Accessible.name: claimTickLabel.text
            Component.onCompleted: text = String(root.claimTickSeconds)
            validator: IntValidator { bottom: 1 }
        }
        LogosInfoButton {
            title: qsTr("Claim attempt period")
            dialogContentItem: InfoSections { info: InfoContent.powClaimPeriod }
        }
    }

    LogosText {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        Layout.topMargin: -Theme.spacing.small
        objectName: "powMiningFieldError"
        visible: !d.miningSettingsValid()
        text: qsTr("Search threads, ticket searches per block and the claim period must each be "
                   + "a whole number of at least 1.")
        font.pixelSize: Theme.typography.secondaryText
        color: Theme.palette.error
        wrapMode: Text.WordWrap
    }

}
