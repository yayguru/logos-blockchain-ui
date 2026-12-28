pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts

import Logos.Theme
import Logos.Controls

import "../controls"
import "../Units.js" as Units
import "infoContent.js" as InfoContent

// The accounts auto-claim pays into, and the only thing that turns auto-claim
// on: the node arms it at startup precisely when pow.auto_claim.targets is
// non-empty.
ColumnLayout {
    id: root

    // Rows { address, roles, roleLabel, name, label } from the config's wallet keys.
    property var accounts: []
    property var initialTargets: []
    // Lepta by lowercase address without 0x.
    property var balances: ({})
    property string defaultThreshold: "100000000"
    property bool busy: false
    // Prefix of the add row's objectNames, so two editors on screen stay apart.
    property string handlePrefix: "pow"

    // Non-empty is exactly "auto-claim is on", which is why the step gates on it.
    readonly property int targetCount: targetsModel.count
    // The node would pay none of them and turn auto-claim straight back off.
    readonly property bool everyTargetMet: {
        if (targetsModel.count === 0)
            return false
        for (let i = 0; i < targetsModel.count; ++i) {
            const row = targetsModel.get(i)
            if (!d.met(d.balanceOf(row.publicKey), row.threshold))
                return false
        }
        return true
    }

    // The list as powConfigure takes it.
    function targets() {
        var out = []
        for (var i = 0; i < targetsModel.count; ++i) {
            out.push({
                public_key: targetsModel.get(i).publicKey,
                threshold: targetsModel.get(i).threshold
            })
        }
        return out
    }

    // Back to initialTargets, dropping any edits.
    function reset() {
        d.pendingAccount = ""
        noCapSwitch.checked = false
        thresholdField.text = Units.formatPlain(root.defaultThreshold)
        d.seed()
    }

    Component.onCompleted: {
        d.seeded = true
        d.seed()
    }
    onInitialTargetsChanged: if (d.seeded) d.seed()
    onAccountsChanged: if (d.seeded) d.refreshNames()

    spacing: Theme.spacing.small

    QtObject {
        id: d

        readonly property string noCapThreshold: "18446744073709551615"

        // The account picked in the add row, until Add.
        property string pendingAccount: ""

        readonly property int accountColumnWidth: 260

        // `initialTargets` is bound from the parent, so its change signal fires
        // DURING creation — before the ListModel below is built — and seeding
        // then reaches an object that is not there yet.
        property bool seeded: false

        // The add row's threshold, typed in tokens, as lepta; "" while it isn't one.
        readonly property string typedThreshold:
            Units.toLepta(Units.normalizeInput(thresholdField.text))
        // Above 0, which every balance already holds, and no more than the node
        // takes.
        readonly property bool typedThresholdValid:
            Units.compareLepta(d.typedThreshold, "0") > 0
            && Units.compareLepta(d.typedThreshold, d.noCapThreshold) <= 0

        function thresholdLabel(value) {
            return value === d.noCapThreshold ? qsTr("No cap")
                                              : qsTr("to %1").arg(Units.format(value))
        }

        function key(hex) {
            const k = String(hex || "").trim().toLowerCase()
            return k.startsWith("0x") ? k.slice(2) : k
        }

        function nameFor(publicKey) {
            for (var i = 0; i < root.accounts.length; ++i) {
                if (root.accounts[i] && d.key(root.accounts[i].address) === d.key(publicKey))
                    return root.accounts[i].name || root.accounts[i].roleLabel || ""
            }
            return ""
        }

        function balanceOf(publicKey) {
            return root.balances[d.key(publicKey)] || ""
        }

        // Auto-claim stops paying an account once it holds the threshold.
        function met(balance, threshold) {
            return /^[0-9]+$/.test(balance) && Units.compareLepta(balance, threshold) >= 0
        }

        function refreshNames() {
            for (var i = 0; i < targetsModel.count; ++i)
                targetsModel.setProperty(i, "name", d.nameFor(targetsModel.get(i).publicKey))
        }

        function seed() {
            targetsModel.clear()
            for (var i = 0; i < root.initialTargets.length; ++i) {
                const t = root.initialTargets[i]
                if (!t || !t.public_key)
                    continue
                targetsModel.append({
                    publicKey: t.public_key,
                    name: d.nameFor(t.public_key),
                    threshold: String(t.threshold)
                })
            }
        }

        function alreadyAdded(key) {
            for (var i = 0; i < targetsModel.count; ++i) {
                if (d.key(targetsModel.get(i).publicKey) === d.key(key))
                    return true
            }
            return false
        }

        function addTarget() {
            const key = d.pendingAccount
            const capped = !noCapSwitch.checked
            if (key === "" || alreadyAdded(key) || (capped && !d.typedThresholdValid))
                return
            targetsModel.append({
                publicKey: key,
                name: d.nameFor(key),
                threshold: capped ? d.typedThreshold : d.noCapThreshold
            })
            d.pendingAccount = ""
            thresholdField.text = Units.formatPlain(root.defaultThreshold)
        }
    }

    ListModel { id: targetsModel }

    RowLayout {
        Layout.fillWidth: true
        spacing: Theme.spacing.small

        LogosText {
            text: qsTr("Pays into")
            color: Theme.palette.text
            font.pixelSize: Theme.typography.secondaryText
            font.weight: Theme.typography.weightMedium
        }

        Item { Layout.fillWidth: true }

        LogosInfoButton {
            title: qsTr("Auto-claim targets")
            dialogContentItem: InfoSections { info: InfoContent.powAutoClaimTargets }
        }
    }

    LogosText {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        text: qsTr("Threshold is the balance an account should reach — not an amount to pay. "
                   + "Once an account is at or above it, the node stops paying that one.")
        color: Theme.palette.textSecondary
        font.pixelSize: Theme.typography.secondaryText
        wrapMode: Text.WordWrap
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: Theme.spacing.small

        AccountComboBox {
            id: accountCombo
            objectName: root.handlePrefix + "AccountCombo"
            Layout.preferredWidth: d.accountColumnWidth
            accessibleLabel: qsTr("Auto-claim target account")
            placeholderText: qsTr("Account…")
            model: root.accounts
            address: d.pendingAccount
            onPicked: function(address) { d.pendingAccount = address }
        }

        LogosText {
            id: noCapLabel
            text: qsTr("No cap")
            color: Theme.palette.textSecondary
            font.pixelSize: Theme.typography.secondaryText
        }

        LogosSwitch {
            id: noCapSwitch
            objectName: root.handlePrefix + "NoCapSwitch"
            checked: false
            Accessible.labelledBy: noCapLabel
            Accessible.name: noCapLabel.text
        }

        LogosTextField {
            id: thresholdField
            objectName: root.handlePrefix + "ThresholdField"
            Layout.fillWidth: true
            visible: !noCapSwitch.checked
            text: Units.formatPlain(root.defaultThreshold)
            placeholderText: qsTr("Target balance (%1)").arg(Units.SYMBOL)
            Accessible.name: qsTr("Target balance (%1)").arg(Units.SYMBOL)
            validator: RegularExpressionValidator {
                regularExpression: Units.inputRegExp(Qt.locale())
            }
        }

        Item {
            Layout.fillWidth: true
            visible: noCapSwitch.checked
        }

        LogosButton {
            objectName: root.handlePrefix + "AddTargetButton"
            text: qsTr("Add")
            enabled: !root.busy
                     && d.pendingAccount.length > 0
                     && (noCapSwitch.checked || d.typedThresholdValid)
                     && !d.alreadyAdded(d.pendingAccount)
            onClicked: d.addTarget()
        }
    }

    Repeater {
        model: targetsModel

        ColumnLayout {
            id: targetRow

            required property int index
            required property string publicKey
            required property string name
            required property string threshold

            readonly property string balance: d.balanceOf(targetRow.publicKey)
            readonly property bool met: d.met(targetRow.balance, targetRow.threshold)

            Layout.fillWidth: true
            spacing: Theme.spacing.tiny

            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.spacing.small

                RowLayout {
                    Layout.preferredWidth: d.accountColumnWidth
                    Layout.maximumWidth: d.accountColumnWidth
                    spacing: Theme.spacing.small

                    LogosText {
                        objectName: root.handlePrefix + "TargetName"
                        visible: targetRow.name.length > 0
                        text: targetRow.name
                        color: Theme.palette.textSecondary
                        font.pixelSize: Theme.typography.secondaryText
                    }

                    LogosText {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        text: targetRow.publicKey
                        color: Theme.palette.textSecondary
                        font.family: Theme.typography.mono
                        font.pixelSize: Theme.typography.secondaryText
                        elide: Text.ElideMiddle
                    }
                }

                LogosText {
                    text: d.thresholdLabel(targetRow.threshold)
                    color: Theme.palette.textSecondary
                    font.pixelSize: Theme.typography.secondaryText
                }

                Item { Layout.fillWidth: true }

                LogosButton {
                    text: qsTr("Remove")
                    enabled: !root.busy
                    onClicked: targetsModel.remove(targetRow.index)
                }
            }

            LogosText {
                Layout.fillWidth: true
                visible: targetRow.balance.length > 0
                wrapMode: Text.WordWrap
                text: targetRow.met
                      ? qsTr("Already holds %1: auto-claim won't pay this one.")
                            .arg(Units.format(targetRow.balance))
                      : qsTr("Holds %1").arg(Units.format(targetRow.balance))
                color: targetRow.met ? Theme.palette.warning : Theme.palette.textTertiary
                font.pixelSize: Theme.typography.secondaryText
            }
        }
    }
}
