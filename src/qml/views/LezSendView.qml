import QtQuick
import QtQuick.Layouts

import Logos.Theme
import Logos.Controls

import "../controls"
import "../Units.js" as Units

// LEZ Send (UI windows.8): from this node's LEZ public account to any LEZ
// public account, as `wallet auth-transfer send --from Public/<own> --to
// Public/<id> --amount N` does it. The backend builds, signs (key from
// lez_account.json, never in QML) and submits; it talks to the LEZ RPC
// directly, so the L1 node does not have to run.
//   1 To      paste the account id; checked on LEZ as you type
//   2 Amount  in LGO; fee and the most you can send shown live
//   3 Review  everything once, a confirm switch, then Sign and send
//   4 Sent    pending -> applied / reverted, with the transaction hash
ColumnLayout {
    id: root
    objectName: "lezSendView"

    // { lezSendAvailable, lezSendPrepare(r, a, k, cb), lezSendSubmit(r, a, k, maxFee, cb),
    //   lezSendStatus(hash, cb) } from BlockchainView.
    property var chain: null
    property bool lezSupported: false
    property var lezAccount: ({ exists: false })
    property string lezBalance: ""

    signal copyToClipboard(string text)
    signal lezRefreshRequested()

    readonly property bool available: !!chain && chain.lezSendAvailable === true
    readonly property bool hasAccount: !!lezAccount && lezAccount.exists === true

    // Amount: LGO text -> base units (1 LGO = 10^9), as everywhere else.
    readonly property var amountParse: Units.parseAmount(amountField.text)

    QtObject {
        id: d
        property int step: 0              // 0 To, 1 Amount, 2 Review, 3 Sent
        // Step 1 check
        property string toState: ""       // "", wait, ok, key, error
        property string toMessage: ""
        property var toInfo: ({})
        property int toSeq: 0
        // Step 2 check
        property string amtState: ""      // "", wait, ok, error
        property string amtMessage: ""
        property var plan: ({})
        property int amtSeq: 0
        property string maxSendable: ""
        // Step 4
        property string sendState: ""     // wait (submitting), pending, ok, reverted, error, dry
        property string sendMessage: ""
        property string txHash: ""
        property string feePaid: ""
        property int polls: 0
    }

    function shortId(id) {
        var s = String(id || "")
        return s.length > 14 ? s.slice(0, 6) + "…" + s.slice(-6) : s
    }
    function reset() {
        recipientField.text = ""
        keyField.text = ""
        amountField.text = ""
        confirmSwitch.checked = false
        d.toState = ""; d.toMessage = ""; d.toInfo = ({})
        d.amtState = ""; d.amtMessage = ""; d.plan = ({})
        d.sendState = ""; d.sendMessage = ""; d.txHash = ""; d.feePaid = ""
        d.step = 0
    }

    // ---- checks (debounced; a stale answer is dropped by its sequence number) ----
    function checkRecipient() {
        var r = recipientField.text.trim()
        d.toInfo = ({})
        if (r.length === 0) { d.toState = ""; d.toMessage = ""; return }
        if (!root.available) return
        d.toState = "wait"; d.toMessage = qsTr("Checking on LEZ…")
        var seq = ++d.toSeq
        root.chain.lezSendPrepare(r, "", keyField.text.trim(), function(ok, v) {
            if (seq !== d.toSeq) return
            if (!ok) { d.toState = "error"; d.toMessage = String(v); return }
            d.toInfo = v
            if (v.error) { d.toState = "error"; d.toMessage = v.error }
            else if (v.needs_key) { d.toState = "key"; d.toMessage = qsTr("New account — never used on LEZ. Paste its initial key below.") }
            else if (v.recipient_exists) { d.toState = "ok"; d.toMessage = qsTr("Account found on LEZ") }
            else if (v.key_source === "l1_deposit") { d.toState = "ok"; d.toMessage = qsTr("New account — its key is known from an earlier bridge deposit") }
            else { d.toState = "ok"; d.toMessage = qsTr("New account — initial key matches") }
        })
    }
    function checkAmount() {
        var lepta = root.amountParse.lepta
        d.plan = ({})
        if (amountField.text.trim().length === 0) { d.amtState = ""; d.amtMessage = ""; return }
        if (root.amountParse.error.length > 0) { d.amtState = "error"; d.amtMessage = qsTr(root.amountParse.error); return }
        if (lepta === "0") { d.amtState = "error"; d.amtMessage = qsTr("Enter more than 0."); return }
        d.amtState = "wait"; d.amtMessage = qsTr("Working out the fee…")
        var seq = ++d.amtSeq
        root.chain.lezSendPrepare(recipientField.text.trim(), lepta, keyField.text.trim(), function(ok, v) {
            if (seq !== d.amtSeq) return
            if (!ok) { d.amtState = "error"; d.amtMessage = String(v); return }
            if (v.max_sendable) d.maxSendable = v.max_sendable
            if (v.error) { d.amtState = v.stage === "wait" ? "wait" : "error"; d.amtMessage = v.error; return }
            if (!v.ready) { d.amtState = "error"; d.amtMessage = qsTr("Not ready to send."); return }
            d.plan = v
            d.amtState = "ok"
            d.amtMessage = qsTr("Fee ≈ %1 · up to %2").arg(Units.format(v.fee)).arg(Units.format(v.max_fee))
        })
    }
    function fetchMax() {
        root.chain.lezSendPrepare(recipientField.text.trim(), "1", keyField.text.trim(), function(ok, v) {
            if (ok && v.max_sendable && v.max_sendable !== "0")
                amountField.text = Units.canonical(v.max_sendable)
            else if (ok && v.error) { d.amtState = "error"; d.amtMessage = v.error }
        })
    }
    function submit() {
        d.step = 3
        d.sendState = "wait"; d.sendMessage = qsTr("Signing and sending…")
        d.txHash = ""; d.feePaid = ""; d.polls = 0
        root.chain.lezSendSubmit(d.plan.recipient, d.plan.amount, keyField.text.trim(), d.plan.max_fee, function(ok, v) {
            if (!ok) { d.sendState = "error"; d.sendMessage = String(v); return }
            d.txHash = v.tx_hash || ""
            if (v.dry_run) { d.sendState = "dry"; d.sendMessage = qsTr("Dry run: signed, NOT sent (LOGOS_LEZ_SEND_DRYRUN=1)."); return }
            d.sendState = "pending"; d.sendMessage = qsTr("Sent — waiting for LEZ to include it…")
            statusTimer.restart()
        })
    }

    Timer { id: toTimer; interval: 600; onTriggered: root.checkRecipient() }
    Timer { id: amtTimer; interval: 500; onTriggered: root.checkAmount() }
    Timer {
        id: statusTimer
        interval: 4000
        repeat: true
        onTriggered: {
            if (d.sendState !== "pending" || d.txHash.length === 0 || d.polls > 90) { stop(); return }
            d.polls++
            root.chain.lezSendStatus(d.txHash, function(ok, v) {
                if (!ok || d.sendState !== "pending") return
                if (v.state === "ok") {
                    d.sendState = "ok"; d.feePaid = v.fee_paid || ""
                    d.sendMessage = qsTr("Done — LEZ applied the transfer.")
                    statusTimer.stop(); root.lezRefreshRequested()
                } else if (v.state === "reverted") {
                    d.sendState = "reverted"; d.feePaid = v.fee_paid || ""
                    d.sendMessage = qsTr("Reverted — nothing moved, the fee was charged.")
                    statusTimer.stop(); root.lezRefreshRequested()
                }
            })
        }
    }

    spacing: Theme.spacing.medium

    // ---- header ----
    RowLayout {
        Layout.fillWidth: true
        spacing: Theme.spacing.small
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 2
            LogosText {
                text: qsTr("Send on LEZ")
                font.pixelSize: Theme.typography.subtitleText
                font.weight: Theme.typography.weightBold
            }
            LogosText {
                Layout.fillWidth: true
                text: qsTr("From your LEZ account to any LEZ public account.")
                color: Theme.palette.textSecondary
                font.pixelSize: Theme.typography.secondaryText
                wrapMode: Text.WordWrap
            }
        }
        LogosBadge {
            objectName: "lezSendBalance"
            visible: root.hasAccount && root.lezBalance.length > 0
            text: qsTr("Balance %1").arg(Units.format(root.lezBalance))
            color: Theme.palette.success
        }
    }

    StatusLine {
        visible: !root.available || !root.hasAccount
        kind: "info"
        text: !root.available ? qsTr("This needs the windows.8 backend.")
                              : qsTr("Create your LEZ account first (Accounts), then bridge LGO to it.")
    }

    StepStrip {
        objectName: "lezSendSteps"
        Layout.fillWidth: true
        visible: root.available && root.hasAccount
        steps: [
            { label: qsTr("To"), state: d.step > 0 ? "done" : (d.toState === "error" ? "error" : (d.toState === "wait" || d.toState === "key") ? "wait" : "current") },
            { label: qsTr("Amount"), state: d.step > 1 ? "done" : d.step < 1 ? "todo" : (d.amtState === "error" ? "error" : d.amtState === "wait" ? "wait" : "current") },
            { label: qsTr("Review"), state: d.step > 2 ? "done" : d.step < 2 ? "todo" : "current" },
            { label: qsTr("Sent"), state: d.step < 3 ? "todo"
                                       : d.sendState === "ok" ? "done"
                                       : (d.sendState === "error" || d.sendState === "reverted") ? "error"
                                       : d.sendState === "dry" ? "current" : "wait" }
        ]
    }

    StackLayout {
        Layout.fillWidth: true
        Layout.fillHeight: true
        visible: root.available && root.hasAccount
        currentIndex: d.step

        // ---- 1 To ----
        ColumnLayout {
            spacing: Theme.spacing.small
            LogosText {
                text: qsTr("Who gets it?")
                font.weight: Theme.typography.weightMedium
            }
            LogosTextField {
                id: recipientField
                objectName: "lezSendRecipient"
                Layout.fillWidth: true
                placeholderText: qsTr("Paste Public/<account id> or just the id (44 characters)")
                Accessible.name: qsTr("Recipient LEZ account")
                onTextChanged: { d.toState = recipientField.text.trim().length ? "wait" : ""; toTimer.restart() }
            }
            StatusLine {
                objectName: "lezSendToStatus"
                kind: d.toState === "ok" ? "ok" : d.toState === "error" ? "error" : d.toState === "key" ? "wait" : "wait"
                text: d.toMessage
                detail: d.toState === "ok" && d.toInfo.recipient ? d.toInfo.recipient : ""
            }
            LogosTextField {
                id: keyField
                objectName: "lezSendKey"
                Layout.fillWidth: true
                visible: d.toState === "key" || keyField.text.length > 0
                placeholderText: qsTr("Initial key: 66 hex, the \"initial key\" line of `wallet account show`")
                Accessible.name: qsTr("Recipient initial key")
                onTextChanged: toTimer.restart()
            }
            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: Theme.spacing.small
                Item { Layout.fillWidth: true }
                LogosButton {
                    objectName: "lezSendNext1"
                    text: qsTr("Next")
                    enabled: d.toState === "ok"
                    onClicked: { d.step = 1; if (amountField.text.length) amtTimer.restart() }
                }
            }
            Item { Layout.fillHeight: true }
        }

        // ---- 2 Amount ----
        ColumnLayout {
            spacing: Theme.spacing.small
            RowLayout {
                Layout.fillWidth: true
                LogosText {
                    text: qsTr("How much? (%1)").arg(Units.SYMBOL)
                    font.weight: Theme.typography.weightMedium
                }
                Item { Layout.fillWidth: true }
                LogosText {
                    text: qsTr("to %1").arg(root.shortId(d.toInfo.recipient))
                    color: Theme.palette.textSecondary
                    font.pixelSize: Theme.typography.secondaryText
                }
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.spacing.small
                LogosTextField {
                    id: amountField
                    objectName: "lezSendAmount"
                    Layout.fillWidth: true
                    placeholderText: qsTr("e.g. 0.01 — balance %1").arg(Units.format(root.lezBalance) || "…")
                    Accessible.name: qsTr("Amount")
                    onTextChanged: { d.amtState = amountField.text.trim().length ? "wait" : ""; amtTimer.restart() }
                }
                LogosButton {
                    objectName: "lezSendMax"
                    text: qsTr("Max")
                    onClicked: root.fetchMax()
                }
            }
            StatusLine {
                objectName: "lezSendAmountStatus"
                kind: d.amtState === "ok" ? "ready" : d.amtState === "error" ? "error" : "wait"
                text: d.amtMessage
                detail: d.amtState === "ok" ? qsTr("You can send up to %1.").arg(Units.format(d.plan.max_sendable)) : ""
            }
            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: Theme.spacing.small
                LogosButton { text: qsTr("Back"); onClicked: d.step = 0 }
                Item { Layout.fillWidth: true }
                LogosButton {
                    objectName: "lezSendNext2"
                    text: qsTr("Review")
                    enabled: d.amtState === "ok" && !!d.plan.ready
                    onClicked: { confirmSwitch.checked = false; d.step = 2 }
                }
            }
            Item { Layout.fillHeight: true }
        }

        // ---- 3 Review ----
        ColumnLayout {
            spacing: Theme.spacing.small
            LogosFrame {
                Layout.fillWidth: true
                padding: Theme.spacing.medium
                backgroundColor: Theme.palette.surfaceRecessed
                borderColor: Theme.colors.getColor(Theme.palette.primary, 0.5)
                radius: Theme.spacing.radiusMedium
                contentItem: GridLayout {
                    columns: 2
                    columnSpacing: Theme.spacing.medium
                    rowSpacing: Theme.spacing.small
                    ReviewKey { text: qsTr("Send") }
                    LogosText {
                        objectName: "lezSendReviewAmount"
                        text: Units.format(d.plan.amount)
                        font.pixelSize: Theme.typography.subtitleText
                        font.weight: Theme.typography.weightBold
                    }
                    ReviewKey { text: qsTr("To") }
                    LogosText {
                        objectName: "lezSendReviewTo"
                        Layout.fillWidth: true
                        text: "Public/" + (d.plan.recipient || "")
                        font.family: Theme.typography.mono
                        wrapMode: Text.WrapAnywhere
                    }
                    ReviewKey { text: qsTr("From") }
                    LogosText {
                        Layout.fillWidth: true
                        text: "Public/" + root.shortId(d.plan.sender)
                        font.family: Theme.typography.mono
                        color: Theme.palette.textSecondary
                    }
                    ReviewKey { text: qsTr("Fee") }
                    LogosText {
                        Layout.fillWidth: true
                        text: qsTr("≈ %1 (at most %2)").arg(Units.format(d.plan.fee)).arg(Units.format(d.plan.max_fee))
                        color: Theme.palette.textSecondary
                        wrapMode: Text.WordWrap
                    }
                    ReviewKey { text: qsTr("Account"); visible: d.plan.recipient_exists === false }
                    LogosText {
                        Layout.fillWidth: true
                        visible: d.plan.recipient_exists === false
                        text: qsTr("New on LEZ — opened by this transfer with its initial key")
                        color: Theme.palette.warning
                        wrapMode: Text.WordWrap
                    }
                }
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.spacing.small
                LogosSwitch {
                    id: confirmSwitch
                    objectName: "lezSendConfirm"
                    checked: false
                    Accessible.name: qsTr("I checked the recipient")
                }
                LogosText {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    text: qsTr("I checked the account id. A transfer cannot be undone.")
                }
            }
            RowLayout {
                Layout.fillWidth: true
                LogosButton { text: qsTr("Back"); onClicked: d.step = 1 }
                Item { Layout.fillWidth: true }
                LogosButton {
                    objectName: "lezSendSubmit"
                    text: qsTr("Sign and send")
                    variant: LogosButton.Variant.Primary
                    enabled: confirmSwitch.checked && !!d.plan.ready
                    onClicked: root.submit()
                }
            }
            Item { Layout.fillHeight: true }
        }

        // ---- 4 Sent ----
        ColumnLayout {
            spacing: Theme.spacing.small
            StatusLine {
                objectName: "lezSendResult"
                kind: d.sendState === "ok" ? "ok"
                    : (d.sendState === "error" || d.sendState === "reverted") ? "error"
                    : d.sendState === "dry" ? "ready" : "wait"
                text: d.sendMessage
                detail: d.feePaid.length ? qsTr("Fee paid: %1").arg(Units.format(d.feePaid)) : ""
            }
            RowLayout {
                Layout.fillWidth: true
                visible: d.txHash.length > 0
                spacing: Theme.spacing.small
                LogosText {
                    text: qsTr("Tx")
                    color: Theme.palette.textSecondary
                    font.pixelSize: Theme.typography.secondaryText
                }
                LogosText {
                    objectName: "lezSendTxHash"
                    Layout.fillWidth: true
                    text: d.txHash
                    font.family: Theme.typography.mono
                    font.pixelSize: Theme.typography.secondaryText
                    wrapMode: Text.WrapAnywhere
                }
                LogosCopyButton { value: d.txHash }
            }
            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: Theme.spacing.small
                LogosButton {
                    visible: d.sendState === "error"
                    text: qsTr("Back to review")
                    onClicked: { confirmSwitch.checked = false; d.step = 2; amtTimer.restart() }
                }
                Item { Layout.fillWidth: true }
                LogosButton {
                    objectName: "lezSendAgain"
                    text: qsTr("New send")
                    enabled: d.sendState !== "wait"
                    onClicked: root.reset()
                }
            }
            Item { Layout.fillHeight: true }
        }
    }

    component ReviewKey: LogosText {
        color: Theme.palette.textTertiary
        font.pixelSize: Theme.typography.secondaryText
        Layout.alignment: Qt.AlignTop
    }
}
