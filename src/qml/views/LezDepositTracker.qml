import QtQuick
import QtQuick.Layouts
import QtCore

import Logos.Theme
import Logos.Controls

import "../controls"
import "../Units.js" as Units
import "ChainRead.js" as ChainRead

// Follows bridge deposits from "sent" to "credited on LEZ":
//   sent → in an L1 block → final on L1 → credited on LEZ.
// The live LEZ credits a deposit once its L1 block is final (LIB), which can
// take hours (windows.5: measured on the testnet; the LEZ code can mint earlier
// but the live sequencer did not). A deposit is recognised in a block by the
// note it spends (windows.5), because the module's get_block / get_transaction
// answer has no transaction hash.
// Read-only: the local node answers the L1 part. When the backend offers
// lezGetAccountBalance (windows.11+), the public LEZ JSON-RPC answers the
// balance and "credited" is detected on its own; otherwise it is marked by hand.
// The list survives restarts and UI reinstalls.
LogosFrame {
    id: root
    objectName: "lezDepositTracker"

    // { info(cb), block(id, cb), lezAvailable, lezBalance(account, cb) } from BlockchainView.
    property var chain: null
    property string lezChannelId: ""
    property bool nodeRunning: false

    signal copyToClipboard(string text)

    Layout.fillWidth: true
    padding: Theme.spacing.medium
    backgroundColor: Theme.palette.surfaceRecessed
    borderColor: "transparent"
    radius: Theme.spacing.radiusMedium

    Settings {
        id: store
        location: StandardPaths.writableLocation(StandardPaths.AppConfigLocation) + "/blockchain_ui_lez_tracker.ini"
        category: "LezTracker"
        property string entriesJson: "[]"
    }

    ListModel { id: rows }

    function refresh() { d.refresh() }
    readonly property int count: rows.count
    readonly property string statusText: d.status
    function lineAt(i) { var r = rows.get(i); return r ? ("stage=" + r.stage + " " + r.line) : "" }
    function track(tx, amount, account, slot, baseline) {
        d.add({ tx: tx, amount: String(amount), recipient: account, channel: root.lezChannelId.toLowerCase(),
                sentMs: Date.now(), sentSlot: -1, inclSlot: slot, baseline: baseline, balance: -1,
                credited: false, creditedMs: 0, note: "", noteId: "", scanFloor: -1, known: false, dropped: false })
    }
    // Deposits sent from here that no block holds yet. Another deposit started now
    // could spend the same fee note and be refused as a double spend.
    property int pendingCount: 0
    readonly property string pendingText: qsTr("A deposit sent earlier is not in a block yet (it may use the same fee note). Wait until the tracker shows it in a block, then bridge again. If it is gone from the node, press Forget on it.")

    readonly property bool lezAuto: !!(root.chain && root.chain.lezAvailable)

    function trackSent(tx, amount, recipient, channelId, sentSlot) {
        d.add({ tx: String(tx), amount: String(amount), recipient: String(recipient || ""),
                channel: String(channelId || "").toLowerCase(), sentMs: Date.now(), sentSlot: sentSlot,
                inclSlot: -1, baseline: -1, balance: -1, credited: false, creditedMs: 0, note: "",
                noteId: "", scanFloor: -1, known: false, dropped: false })
    }

    // Called by the bridge view when a deposit was accepted by the node.
    // `noteId` is the deposit's first input note (what a block is searched for).
    function addSent(tx, amountLepta, recipient, channelId, noteId) {
        if (!root.chain) return
        root.chain.info(function(ok, v) {
            var inf = ok ? ChainRead.parseInfo(v) : null
            var slot = inf ? inf.slot : -1
            var e = { tx: String(tx), amount: String(amountLepta), recipient: String(recipient || ""),
                      channel: String(channelId || "").toLowerCase(), sentMs: Date.now(), sentSlot: slot,
                      inclSlot: -1, baseline: -1, balance: -1, credited: false, creditedMs: 0, note: "",
                      noteId: String(noteId || "").toLowerCase(), scanFloor: -1, known: true, dropped: false }
            // The balance before the credit, read now, before the deposit is
            // even in an L1 block (LEZ cannot credit it earlier than that).
            if (root.lezAuto && d.isLez(e)) {
                root.chain.lezBalance(e.recipient, function(ok2, bal) {
                    if (ok2 && /^[0-9]+$/.test(String(bal).trim())) { e.baseline = Number(bal); e.balance = e.baseline }
                    d.add(e)
                })
            } else {
                d.add(e)
            }
        })
    }

    QtObject {
        id: d
        property var entries: []
        property bool busy: false
        property int lib: -1
        property int tip: -1
        property string tipId: ""
        property string status: ""
        property string lezError: ""

        function load() {
            try { entries = JSON.parse(store.entriesJson) || [] } catch (e) { entries = [] }
            sync()
        }
        function save() {
            store.entriesJson = JSON.stringify(entries)
            sync()
        }
        function add(e) {
            for (var i = 0; i < entries.length; ++i)
                if (entries[i].tx === e.tx) return
            var copy = entries.slice()
            copy.unshift(e)
            entries = copy.slice(0, 20)
            save()
            refresh()
        }
        function remove(tx) {
            entries = entries.filter(function(e) { return e.tx !== tx })
            save()
        }
        function isLez(e) {
            return e.recipient.length > 0
                   && (!root.lezChannelId.length || e.channel === root.lezChannelId.toLowerCase() || e.channel === "")
        }
        function stage(e) {
            if (e.credited) return 3
            if (e.inclSlot >= 0 && lib >= e.inclSlot) return 2
            if (e.inclSlot >= 0) return 1
            return 0
        }
        function balanceText(e) {
            if (e.balance < 0) return ""
            return e.baseline >= 0
                   ? qsTr(" LEZ balance %1 (was %2 before the deposit).").arg(String(e.balance)).arg(String(e.baseline))
                   : qsTr(" LEZ balance %1.").arg(String(e.balance))
        }
        function text(e) {
            var s = stage(e)
            if (s === 3)
                return e.autoCredited
                       ? qsTr("Credited on LEZ: the balance went from %1 to %2.").arg(String(e.baseline)).arg(String(e.balance))
                       : qsTr("Marked as credited on LEZ.")
            if (s === 2)
                return isLez(e)
                       ? (root.lezAuto
                          ? qsTr("Final on L1: LIB passed slot %1. LEZ credits it in its next blocks.").arg(String(e.inclSlot))
                            + balanceText(e)
                            + (e.baseline < 0 ? qsTr(" The balance before the deposit is unknown, so mark it yourself once it has arrived.") : "")
                          : qsTr("Final on L1: LIB passed slot %1. LEZ can credit it now. This build cannot read LEZ, so check the balance in a LEZ wallet and mark it here.")
                             .arg(String(e.inclSlot)))
                       : qsTr("Final on L1: LIB passed slot %1. The deposit sits in channel %2.")
                             .arg(String(e.inclSlot)).arg(e.channel.slice(0, 8) + "…")
            if (s === 1) {
                var left = lib >= 0 ? e.inclSlot - lib : -1
                var lezWait = isLez(e) ? qsTr(" LEZ credits it once the L1 block is final (LIB passes the slot).") : ""
                return left >= 0
                       ? qsTr("In an L1 block at slot %1.").arg(String(e.inclSlot)) + lezWait
                         + qsTr(" L1 finality: LIB is at slot %1, about %2 slots (≈%3 h) to go.")
                             .arg(String(lib)).arg(String(left)).arg((left / 3600).toFixed(1))
                       : qsTr("In an L1 block at slot %1.").arg(String(e.inclSlot)) + lezWait
            }
            if (e.dropped)
                return qsTr("The node no longer knows this transaction: it was dropped (for example its fee note was already spent by another transaction). Nothing was deposited. Press Forget, then bridge again.")
            if (e.known)
                return qsTr("Sent. The node holds it and is waiting for a block to include it…")
            if (e.note.length) return e.note
            return qsTr("Sent. Waiting for it to appear in an L1 block…")
        }
        function pending(e) {
            // Sent from here, not in a block, not dropped, not older than 3 hours
            // (older ones are shown but no longer hold up a new deposit).
            return !e.credited && !e.dropped && !(e.inclSlot >= 0) && e.sentSlot !== undefined
                   && (Date.now() - Number(e.sentMs || 0)) < 3 * 3600 * 1000
        }
        function sync() {
            var pc = 0
            for (var j = 0; j < entries.length; ++j) if (pending(entries[j])) ++pc
            root.pendingCount = pc
            rows.clear()
            for (var i = 0; i < entries.length; ++i) {
                var e = entries[i]
                rows.append({ tx: e.tx, amount: e.amount, recipient: e.recipient,
                              stage: stage(e), line: text(e) })
            }
        }

        function markCredited(tx) {
            for (var i = 0; i < entries.length; ++i)
                if (entries[i].tx === tx) { entries[i].credited = true; entries[i].creditedMs = Date.now() }
            save()
        }

        // One refresh walks every entry in turn; every call is a read.
        function refresh() {
            if (busy || !entries.length || !root.chain) return
            busy = true
            status = qsTr("Checking…")
            root.chain.info(function(ok, v) {
                var inf = ok ? ChainRead.parseInfo(v) : null
                if (inf) { lib = inf.lib_slot; tip = inf.slot; tipId = inf.tip }
                step(0)
            })
        }
        function step(i) {
            if (i >= entries.length) {
                busy = false
                status = lib >= 0
                         ? qsTr("Checked %1. LIB slot %2, tip slot %3.")
                               .arg(new Date().toLocaleTimeString(Qt.locale(), Locale.ShortFormat)).arg(String(lib)).arg(String(tip))
                           + (lezError.length ? qsTr(" LEZ RPC: %1").arg(lezError) : "")
                         : qsTr("Could not read the chain state from the node.")
                save()
                return
            }
            var e = entries[i]
            if (e.credited) { step(i + 1); return }
            findInclusion(e, function() { checkLez(e, function() { step(i + 1) }) })
        }
        // The LEZ side, through the backend (the QML sandbox has no network).
        // Credited once the balance has grown by at least the deposit.
        function checkLez(e, next) {
            if (!root.lezAuto || !isLez(e)) { next(); return }
            root.chain.lezBalance(e.recipient, function(ok, bal) {
                var v = ok && /^[0-9]+$/.test(String(bal).trim()) ? Number(bal) : -1
                if (v < 0) { lezError = ok ? qsTr("unexpected answer") : String(bal); next(); return }
                lezError = ""
                e.balance = v
                // Before the L1 block nothing can have been credited yet, so
                // only that reading is a fair "before" (LEZ 0.4 may credit
                // right after inclusion, long before finality).
                if (e.baseline < 0 && stage(e) < 1) e.baseline = v
                if (e.baseline >= 0 && v >= e.baseline + Number(e.amount)) {
                    e.credited = true
                    e.autoCredited = true
                    e.creditedMs = Date.now()
                }
                next()
            })
        }
        // Ask the node for the transaction once: its first input note is what
        // blocks are searched for, and "known" says it is still in the mempool or
        // already on chain.
        function resolveTx(e, next) {
            if (!root.chain || typeof root.chain.tx !== "function") { next(); return }
            root.chain.tx(e.tx, function(ok, v) {
                // Only the node's explicit "No transaction found" counts as gone;
                // any other failure (node busy, restarting) leaves the state as it was.
                if (ok) e.known = true
                else if (String(v).indexOf("No transaction found") >= 0) e.known = false
                if (ok && !(e.noteId && e.noteId.length)) {
                    var n = ChainRead.firstDepositNote(v)
                    if (n.length) e.noteId = n
                }
                next()
            })
        }
        function findInclusion(e, next) {
            if (e.inclSlot >= 0 || !tipId.length) { next(); return }
            resolveTx(e, function() { scanBlocks(e, next) })
        }
        // Walk back from the tip (at most 900 blocks, only the part not scanned
        // before) looking for a deposit op that spends the deposit's note.
        function scanBlocks(e, next) {
            if (!e.noteId || !e.noteId.length) {
                if (!e.known && (Date.now() - Number(e.sentMs || 0)) > 10 * 60 * 1000 && !(e.inclSlot >= 0))
                    e.dropped = true
                next(); return
            }
            // 40 slots of overlap so a block that arrives on a fork after a short reorg is still seen.
            var floor = (e.scanFloor !== undefined && e.scanFloor >= 0) ? Math.max(0, e.scanFloor - 40)
                      : (e.sentSlot >= 0 ? Math.max(0, e.sentSlot - 30) : -1)
            var tipSlotNow = tip
            ChainRead.walkBack(root.chain, tipId, 900, floor, function(b) {
                if (ChainRead.blockHasDepositOf(b, e.noteId, e.channel)) {
                    e.inclSlot = Number(b.header.slot)
                    e.note = ""
                    e.dropped = false
                    return true
                }
                return false
            }, function(ok) {
                if (ok && e.inclSlot < 0) {
                    e.scanFloor = tipSlotNow
                    // Not in any block, not in the node's mempool, and old enough
                    // that it would have been seen by now: dropped.
                    if (!e.known && (Date.now() - Number(e.sentMs || 0)) > 10 * 60 * 1000)
                        e.dropped = true
                    else if (e.known)
                        e.dropped = false
                }
                next()
            })
        }
    }

    Component.onCompleted: d.load()

    Timer {
        interval: 120000
        repeat: true
        running: root.visible && root.nodeRunning && d.entries.length > 0
        triggeredOnStart: true
        onTriggered: d.refresh()
    }

    contentItem: ColumnLayout {
        spacing: Theme.spacing.small

        RowLayout {
            Layout.fillWidth: true
            LogosText {
                text: qsTr("Deposit tracker")
                font.weight: Theme.typography.weightMedium
            }
            Item { Layout.fillWidth: true }
            LogosButton {
                objectName: "lezTrackerRefresh"
                text: qsTr("Refresh")
                Accessible.name: text
                enabled: root.nodeRunning && !d.busy && d.entries.length > 0
                onClicked: d.refresh()
            }
        }
        LogosText {
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            text: root.lezAuto
                  ? qsTr("Each deposit goes: sent → in an L1 block → final on L1 → credited on LEZ. The live LEZ credits a deposit only after its L1 block is final, which can take hours. Checked every 2 minutes while this page is open; reads only: L1 through your node, LEZ balances through the public LEZ RPC.")
                  : qsTr("Each deposit goes: sent → in an L1 block → final on L1 → credited on LEZ. Checked every 2 minutes while this page is open; reads only, through your node.")
            font.pixelSize: Theme.typography.secondaryText
            color: Theme.palette.textSecondary
        }
        LogosText {
            objectName: "lezTrackerStatus"
            Layout.fillWidth: true
            visible: d.status.length > 0
            text: d.status
            font.pixelSize: Theme.typography.secondaryText
            color: Theme.palette.textTertiary
            Accessible.name: text
        }
        LogosText {
            visible: rows.count === 0
            text: qsTr("No deposits tracked yet. New bridge deposits are added automatically.")
            font.pixelSize: Theme.typography.secondaryText
            color: Theme.palette.textTertiary
        }

        Repeater {
            model: rows
            delegate: ColumnLayout {
                id: row
                required property string tx
                required property string amount
                required property string recipient
                required property int stage
                required property string line
                Layout.fillWidth: true
                spacing: Theme.spacing.tiny

                RowLayout {
                    Layout.fillWidth: true
                    spacing: Theme.spacing.tiny
                    Repeater {
                        model: [qsTr("Sent"), qsTr("In block"), qsTr("Final"), qsTr("Credited")]
                        delegate: LogosText {
                            required property int index
                            required property string modelData
                            text: (index <= row.stage ? "● " : "○ ") + modelData + (index < 3 ? "  ›" : "")
                            font.pixelSize: Theme.typography.secondaryText
                            color: index <= row.stage ? Theme.palette.success : Theme.palette.textTertiary
                        }
                    }
                    Item { Layout.fillWidth: true }
                    LogosButton {
                        visible: row.stage >= 1 && row.stage < 3 && row.recipient.length > 0
                        text: qsTr("Mark credited")
                        onClicked: d.markCredited(row.tx)
                    }
                    LogosButton {
                        text: qsTr("Forget")
                        onClicked: d.remove(row.tx)
                    }
                }
                LogosText {
                    objectName: "lezTrackerLine"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    text: row.line
                    Accessible.name: text
                }
                LogosText {
                    Layout.fillWidth: true
                    wrapMode: Text.WrapAnywhere
                    visible: row.recipient.length > 0
                    text: qsTr("%1 → %2").arg(Units.format(String(row.amount)) || row.amount).arg(row.recipient)
                    font.pixelSize: Theme.typography.secondaryText
                    color: Theme.palette.textSecondary
                }
                HashRow {
                    label: qsTr("Deposit tx")
                    value: row.tx
                }
            }
        }

        // Track a deposit made earlier (or from another tool).
        LogosText {
            text: qsTr("Track an earlier deposit")
            font.pixelSize: Theme.typography.secondaryText
            color: Theme.palette.textSecondary
        }
        GridLayout {
            Layout.fillWidth: true
            columns: 2
            columnSpacing: Theme.spacing.small
            rowSpacing: Theme.spacing.small
            ColumnLayout {
                Layout.fillWidth: true
                Layout.columnSpan: 2
                spacing: Theme.spacing.tiny
                LogosText {
                    id: trackTxLabel
                    text: qsTr("Deposit tx hash")
                    font.pixelSize: Theme.typography.secondaryText
                    color: Theme.palette.textSecondary
                }
                LogosTextField {
                    id: tTx
                    objectName: "lezTrackTx"
                    Layout.fillWidth: true
                    placeholderText: qsTr("Deposit tx hash (64 hex)")
                    Accessible.labelledBy: trackTxLabel
                    Accessible.name: trackTxLabel.text
                }
            }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: Theme.spacing.tiny
                LogosText {
                    id: trackAmountLabel
                    text: qsTr("Amount (base units)")
                    font.pixelSize: Theme.typography.secondaryText
                    color: Theme.palette.textSecondary
                }
                LogosTextField {
                    id: tAmt
                    objectName: "lezTrackAmount"
                    Layout.fillWidth: true
                    placeholderText: qsTr("Amount in base units")
                    Accessible.labelledBy: trackAmountLabel
                    Accessible.name: trackAmountLabel.text
                }
            }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: Theme.spacing.tiny
                LogosText {
                    id: trackAccountLabel
                    text: qsTr("LEZ account")
                    font.pixelSize: Theme.typography.secondaryText
                    color: Theme.palette.textSecondary
                }
                LogosTextField {
                    id: tAcc
                    objectName: "lezTrackAccount"
                    Layout.fillWidth: true
                    placeholderText: qsTr("LEZ account (base58)")
                    Accessible.labelledBy: trackAccountLabel
                    Accessible.name: trackAccountLabel.text
                }
            }
            ColumnLayout {
                Layout.fillWidth: true
                Layout.columnSpan: root.lezAuto ? 1 : 2
                spacing: Theme.spacing.tiny
                LogosText {
                    id: trackSlotLabel
                    text: qsTr("L1 block slot")
                    font.pixelSize: Theme.typography.secondaryText
                    color: Theme.palette.textSecondary
                }
                LogosTextField {
                    id: tSlot
                    objectName: "lezTrackSlot"
                    Layout.fillWidth: true
                    placeholderText: qsTr("L1 slot of the block (Explorer shows it)")
                    Accessible.labelledBy: trackSlotLabel
                    Accessible.name: trackSlotLabel.text
                }
            }
            ColumnLayout {
                Layout.fillWidth: true
                visible: root.lezAuto
                spacing: Theme.spacing.tiny
                LogosText {
                    id: trackBaselineLabel
                    text: qsTr("LEZ balance before (optional)")
                    font.pixelSize: Theme.typography.secondaryText
                    color: Theme.palette.textSecondary
                }
                LogosTextField {
                    id: tBase
                    objectName: "lezTrackBaseline"
                    Layout.fillWidth: true
                    placeholderText: qsTr("LEZ balance before (optional)")
                    Accessible.labelledBy: trackBaselineLabel
                    Accessible.name: trackBaselineLabel.text
                }
            }
        }
        LogosButton {
            objectName: "lezTrackAdd"
            text: qsTr("Track")
            Accessible.name: text
            enabled: /^[0-9a-fA-F]{64}$/.test(tTx.text.trim()) && /^[0-9]+$/.test(tAmt.text.trim())
                     && /^[1-9A-HJ-NP-Za-km-z]{32,44}$/.test(tAcc.text.trim())
                     && (tSlot.text.trim() === "" || /^[0-9]+$/.test(tSlot.text.trim()))
                     && (tBase.text.trim() === "" || /^[0-9]+$/.test(tBase.text.trim()))
            onClicked: {
                var s = tSlot.text.trim()
                d.add({ tx: tTx.text.trim().toLowerCase(), amount: tAmt.text.trim(), recipient: tAcc.text.trim(),
                        channel: root.lezChannelId.toLowerCase(), sentMs: Date.now(),
                        sentSlot: -1, inclSlot: s.length ? Number(s) : -1,
                        baseline: root.lezAuto && tBase.text.trim().length ? Number(tBase.text.trim()) : -1,
                        balance: -1, credited: false, creditedMs: 0, note: s.length ? "" : qsTr("Slot unknown. Enter the L1 slot to follow finality.") })
                tTx.text = ""; tAmt.text = ""; tSlot.text = ""; tBase.text = ""
            }
        }
    }
}
