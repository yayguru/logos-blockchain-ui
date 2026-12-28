import QtQuick
import QtQuick.Layouts

import Logos.Theme
import Logos.Controls

import "../controls"
import "../Units.js" as Units
import "../WalletTools.js" as WalletTools

ColumnLayout {
    id: root

    Layout.fillWidth: true
    Layout.fillHeight: true

    property var accountRows: []
    onAccountRowsChanged: {
        if (accountRows && accountRows.length > 0 && fundingCombo.currentIndex < 0)
            fundingCombo.currentIndex = 0
    }
    property bool nodeRunning: false
    property string nodeOffReason: ""
    property int nodeOffSeverity: LogosNotice.Info
    property string nodeDataDir: ""

    signal estimateRequested(string requestJson)
    signal submitRequested(string requestJson)
    signal identRequested(string keyPath)
    signal copyToClipboard(string text)

    function setPreview(success, text) {
        d.pending = false
        d.previewOk = success
        d.previewText = text
        d.txHash = ""
        if (success) {
            try {
                var o = JSON.parse(text)
                d.estimatedFee = o.estimated_fee ? String(o.estimated_fee) : ""
                if (o.channel_id)
                    channelIdField.text = o.channel_id
            } catch (e) { d.estimatedFee = "" }
        }
    }
    function setIdent(success, text) {
        d.pending = false
        if (!success) { d.previewOk = false; d.previewText = text; return }
        try {
            var o = JSON.parse(text)
            if (o.channel_id)
                channelIdField.text = o.channel_id
        } catch (e) { d.previewText = text }
    }
    function setSubmitResult(success, text) {
        // Fee moved above the cap between Estimate and Confirm: nothing was
        // signed or sent, so retry once with a higher cap (automatic cap only).
        if (!success && !d.userCap().set && !d.retried) {
            var rc = WalletTools.retryFeeCap(text, d.estimatedFee)
            if (rc > 0) {
                d.retried = true
                d.pending = true
                d.previewOk = true
                d.previewText = qsTr("The fee moved up a little; sending again with a higher limit.")
                root.submitRequested(d.buildRequest(false, rc))
                return
            }
        }
        d.pending = false
        d.previewOk = success
        d.previewText = text
        if (success) {
            try { var o = JSON.parse(text); d.txHash = o.tx_hash || text } catch (e) { d.txHash = text }
        }
    }

    spacing: Theme.spacing.large

    QtObject {
        id: d
        property bool pending: false
        property bool previewOk: false
        property string previewText: ""
        property string estimatedFee: ""
        property bool retried: false
        property string txHash: ""

        function fundingKey() {
            var v = fundingCombo.currentValue
            if (v && String(v).length)
                return String(v)
            var i = fundingCombo.currentIndex
            if (i >= 0 && i < root.accountRows.length)
                return String(root.accountRows[i].address || "")
            return ""
        }
        function defaultKeyPath() {
            if (keyPathField.text.trim().length)
                return keyPathField.text.trim()
            if (root.nodeDataDir && root.nodeDataDir.length)
                return root.nodeDataDir + "/inscribe_key.json"
            return ""
        }
        function noteIds() {
            var raw = notesArea.text.split(/\s+/)
            var out = []
            for (var i = 0; i < raw.length; ++i) {
                var s = raw[i].trim()
                if (s.length)
                    out.push(s)
            }
            return out
        }
        function userCap() {
            var t = maxFeeField.text.trim()
            if (!t.length)
                return { set: false, error: "", lepta: "" }
            var pa = Units.parseAmount(t)
            if (pa.error.length)
                return { set: true, error: pa.error, lepta: "" }
            if (pa.lepta.length > 15)
                return { set: true, error: qsTr("Max fee is too large."), lepta: "" }
            if (estimatedFee.length && Units.compareLepta(pa.lepta, estimatedFee) < 0)
                return { set: true, error: qsTr("Max fee is below the estimate (%1). Raise it or clear the field.").arg(Units.format(estimatedFee)), lepta: "" }
            return { set: true, error: "", lepta: pa.lepta }
        }
        function activeCap() {
            var u = userCap()
            if (u.set)
                return u.lepta.length ? Number(u.lepta) : 0
            return WalletTools.autoFeeCap(estimatedFee)
        }
        function buildRequest(dry, capOverride) {
            var req = {
                dry_run: !!dry,
                channel_key_path: defaultKeyPath(),
                channel_id: channelIdField.text.trim(),
                input_note_ids: noteIds(),
                funding_public_key: fundingKey(),
                priority_fee_percent: 12
            }
            if (!dry) {
                var cap = capOverride > 0 ? capOverride : activeCap()
                if (cap > 0)
                    req.max_tx_fee = cap
            }
            return JSON.stringify(req)
        }
        function validForPreview() {
            if (!defaultKeyPath().length)
                return qsTr("Choose the channel key file that is accredited on this channel.")
            if (!noteIds().length)
                return qsTr("Enter at least one 64-character note id to release from the channel.")
            if (!fundingKey().length)
                return qsTr("Select a funding account for the fee.")
            return ""
        }
    }

    NodeOffNotice { reason: root.nodeOffReason; reasonSeverity: root.nodeOffSeverity }

    LogosScrollView {
        id: withdrawScroll
        Layout.fillWidth: true
        Layout.fillHeight: true
        clip: true

        ColumnLayout {
            width: withdrawScroll.availableWidth
            spacing: Theme.spacing.large


            LogosText {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: Theme.palette.textSecondary
                Accessible.name: text
                text: qsTr("Channel Withdraw takes notes back out of a channel (see Channel Deposit). Each note returns, at its full value, to the wallet that deposited it. Only the holder of the channel's key can sign this: for your own channel that is your channel key file (inscribe_key.json); a channel run by an app, such as LEZ, releases notes from its side. You will see the fee first; nothing is sent until you confirm.")
            }

            LogosText { id: keyPathLabel; text: qsTr("Channel key file"); color: Theme.palette.text }
            RowLayout {
                Layout.fillWidth: true
                LogosTextField {
                    id: keyPathField
                    Layout.fillWidth: true
                    placeholderText: qsTr("Path to the channel key")
                    Accessible.labelledBy: keyPathLabel
                    Accessible.name: keyPathLabel.text
                }
                LogosButton {
                    text: qsTr("Load id")
                    enabled: !d.pending && d.defaultKeyPath().length
                    onClicked: { d.pending = true; root.identRequested(d.defaultKeyPath()) }
                }
            }

            LogosText { id: channelIdLabel; text: qsTr("Channel id"); color: Theme.palette.text }
            LogosTextField {
                id: channelIdField
                Layout.fillWidth: true
                placeholderText: "64 hex characters"
                Accessible.labelledBy: channelIdLabel
                Accessible.name: channelIdLabel.text
            }

            LogosText { id: notesAreaLabel; text: qsTr("Note ids to withdraw (one 64-character hex id per line)"); color: Theme.palette.text }
            LogosTextArea {
                id: notesArea
                Layout.fillWidth: true
                Layout.preferredHeight: 120
                wrapMode: TextEdit.Wrap
                Accessible.labelledBy: notesAreaLabel
                Accessible.name: notesAreaLabel.text
            }

            LogosText { id: fundingComboLabel; text: qsTr("Fee paid from"); color: Theme.palette.text }
            LogosComboBox {
                id: fundingCombo
                Layout.fillWidth: true
                implicitHeight: 40
                model: root.accountRows
                textRole: "label"
                valueRole: "address"
                Accessible.labelledBy: fundingComboLabel
                Accessible.name: fundingComboLabel.text
                onModelChanged: {
                    if (count > 0 && currentIndex < 0)
                        currentIndex = 0
                }
            }

            LogosText { id: maxFeeLabel; text: qsTr("Max fee (optional)"); color: Theme.palette.text }
            LogosTextField {
                id: maxFeeField
                Layout.fillWidth: true
                placeholderText: qsTr("Automatic: twice the estimate. Or type a limit in %1, e.g. 0.00001").arg(Units.SYMBOL)
                Accessible.labelledBy: maxFeeLabel
                Accessible.name: maxFeeLabel.text
            }
            LogosText {
                visible: maxFeeField.text.trim().length > 0
                readonly property var cap: d.userCap()
                text: cap.error.length ? cap.error : qsTr("The fee will not go above %1.").arg(Units.format(cap.lepta))
                color: cap.error.length ? Theme.palette.error : Theme.palette.textSecondary
                wrapMode: Text.WordWrap
                Layout.fillWidth: true
            }

            RowLayout {
                LogosButton {
                    text: qsTr("Estimate fee")
                    enabled: !d.pending && root.nodeRunning
                    onClicked: {
                        var err = d.validForPreview()
                        if (err.length) { d.previewOk = false; d.previewText = err; return }
                        d.pending = true; d.estimatedFee = ""; d.txHash = ""; d.retried = false
                        root.estimateRequested(d.buildRequest(true))
                    }
                }
                LogosButton {
                    text: qsTr("Confirm and send")
                    enabled: !d.pending && root.nodeRunning && d.estimatedFee.length > 0 && confirmBox.checked
                             && d.userCap().error.length === 0
                    onClicked: { d.retried = false; d.pending = true; root.submitRequested(d.buildRequest(false)) }
                }
            }

            RowLayout {
                visible: d.estimatedFee.length > 0
                LogosSwitch {
                    id: confirmBox
                    checked: false
                    Accessible.labelledBy: confirmBoxLabel
                    Accessible.name: confirmBoxLabel.text
                }
                LogosText {
                    id: confirmBoxLabel
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    text: qsTr("I confirm withdrawing these notes and paying about %1.").arg(Units.format(String(d.estimatedFee)) || d.estimatedFee)
                }
            }

            LogosText {
                visible: d.estimatedFee.length > 0
                readonly property real capNum: d.activeCap()
                text: (capNum > 0
                       ? qsTr("Fee ≈ %1 (incl. 12% priority); it will not go above %2. Nothing sent yet.")
                             .arg(Units.format(String(d.estimatedFee)) || d.estimatedFee).arg(Units.format(String(capNum)))
                       : qsTr("Fee ≈ %1 (incl. 12% priority). Nothing sent yet.").arg(Units.format(String(d.estimatedFee)) || d.estimatedFee))
                wrapMode: Text.WordWrap
                Layout.fillWidth: true
            }

            HashRow {
                visible: d.txHash.length > 0
                label: qsTr("Transaction")
                value: d.txHash
                onCopyRequested: function(text) { root.copyToClipboard(text) }
            }

            LogosText {
                visible: d.previewText.length > 0 && d.txHash.length === 0
                text: d.previewText
                color: d.previewOk ? Theme.palette.textSecondary : Theme.palette.error
                wrapMode: Text.WrapAnywhere
                Layout.fillWidth: true
            }
        }
    }
}
