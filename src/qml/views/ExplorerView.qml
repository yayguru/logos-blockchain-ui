import QtQuick
import QtQuick.Layouts

import Logos.Theme
import Logos.Controls

import "../controls"
import "infoContent.js" as InfoContent

// The whole Explorer section: a lookup over the chain, and the table of blocks
// this node has seen.
//
// The search card is always on top. Below it the block table is the resting
// state — a lookup stands it down and shows the result in its place until the
// search is cleared (the ✕ in the field).
//
// The user pastes a block header id or a transaction hash; the lookup is
// auto-detected (block first, then tx — both are hex hashes and can't be told
// apart by shape) and the matching entity is rendered with every field copyable.
//
// Orchestration lives in BlockchainView: `searchRequested` triggers a
// get_block; on a miss it falls back to get_transaction. Results flow back
// through setBlockResult / setTransactionResult / setNotFound / setError.
ColumnLayout {
    id: root

    signal searchRequested(string id)
    signal copyToClipboard(string text)

    property bool nodeRunning: false
    // Why the node cannot answer, or empty when it can, plus its severity.
    property string nodeOffReason: ""
    property int nodeOffSeverity: LogosNotice.Info

    // ---- Block table ----
    required property var blockModel
    property bool nodeReportedState: false

    // ---- Result state (driven by BlockchainView) ----
    //   kind: "" (none) | "block" | "transaction" | "notfound" | "error"
    property string kind: ""
    property string queriedId: ""
    property string rawJson: ""
    property string errorText: ""
    property bool busy: false

    // Block context for a transaction resolved from a loaded block (empty when
    // the tx came from the node's mempool lookup).
    property string txSlot: ""
    property string txBlockId: ""

    readonly property string resultSlot: kind === "block"
        ? (block && block.slot ? block.slot : "")
        : kind === "transaction" ? txSlot : ""
    readonly property bool filteredToRow: resultSlot.length > 0
                                          && blocksView.matchCount > 0
    readonly property bool showingResult: (kind === "block" || kind === "transaction")
                                          && !filteredToRow
    readonly property bool hasResult: showingResult
                                      || kind === "notfound" || kind === "error"

    // Parsed block fields (populated when kind === "block").
    property var block: null

    function _reset() {
        root.busy = false
        root.kind = ""
        root.rawJson = ""
        root.errorText = ""
        root.block = null
        root.txSlot = ""
        root.txBlockId = ""
    }

    // Called by BlockchainView when a get_block succeeds. `value` is the JSON
    // string returned by the module (tolerant of a few nesting shapes, mirroring
    // BlockModel::appendRaw).
    function setBlockResult(id, value) {
        root.busy = false
        root._reset()
        root.queriedId = id
        root.kind = "block"
        root.rawJson = value
        root.block = parseBlock(value)
    }

    // `slot` / `blockId` are optional — supplied when the tx was resolved from
    // a loaded block, omitted for a pending mempool tx.
    function setTransactionResult(id, value, slot, blockId) {
        root.busy = false
        root._reset()
        root.queriedId = id
        root.kind = "transaction"
        root.rawJson = value
        root.txSlot = slot !== undefined && slot !== null ? String(slot) : ""
        root.txBlockId = blockId !== undefined && blockId !== null ? String(blockId) : ""
    }

    function setNotFound(id) {
        root.busy = false
        root._reset()
        root.queriedId = id
        root.kind = "notfound"
    }

    function setError(id, message) {
        root.busy = false
        root._reset()
        root.queriedId = id
        root.kind = "error"
        root.errorText = message
    }

    // Tolerant block parser mirroring BlockModel::appendRaw:
    //   { "block": "<stringified block>" } | { "block": {...} } | { "header": ... }
    // Returns a normalised object { header, slot, version, parentBlock, blockRoot,
    // signature, proof, entropy, leaderKey, voucherCm, transactions:[jsonStr] } or null.
    function parseBlock(s) {
        var obj = null
        try { obj = JSON.parse(s) } catch (e) { return null }
        if (!obj || typeof obj !== "object") return null

        var b = null
        if (obj.block !== undefined) {
            if (typeof obj.block === "string") {
                try { b = JSON.parse(obj.block) } catch (e) { b = null }
            } else if (typeof obj.block === "object") {
                b = obj.block
            }
        } else if (obj.header !== undefined) {
            b = obj
        }
        if (!b || typeof b !== "object") return null

        var header = b.header || {}
        var pol = header.proof_of_leadership || {}
        var txs = []
        var arr = b.transactions || []
        for (var i = 0; i < arr.length; ++i) {
            try { txs.push(JSON.stringify(arr[i])) }
            catch (e) { txs.push(String(arr[i])) }
        }
        return {
            slot: header.slot !== undefined ? String(header.slot) : "",
            version: header.version !== undefined ? String(header.version) : "",
            parentBlock: header.parent_block || "",
            blockRoot: header.body_root || header.block_root || "",
            signature: b.signature || "",
            proof: pol.proof || "",
            entropy: pol.entropy_contribution || "",
            leaderKey: pol.leader_key || "",
            voucherCm: pol.voucher_cm || "",
            transactions: txs
        }
    }

    function pretty(s) {
        try { return JSON.stringify(JSON.parse(s), null, 2) } catch (e) { return s }
    }

    // The id currently in flight — `queriedId` isn't set until a result lands,
    // so a lookup that never answers would have nothing to report against.
    property string _pendingId: ""

    function searchFor(id) {
        idField.text = id || ""
        root.doSearch()
    }

    function doSearch() {
        var id = idField.text.trim()
        if (id.length === 0) return
        if (!root.nodeRunning) {
            root.setError(id, qsTr("Start the node to look up blocks and transactions."))
            return
        }
        root._pendingId = id
        root.busy = true
        root.searchRequested(id)
    }

    Timer {
        running: root.busy
        interval: 8000
        onTriggered: root.setError(
            root._pendingId,
            qsTr("The node didn't answer within 8 seconds. It may be busy catching up — try again in a moment."))
    }

    spacing: Theme.spacing.large

    NodeOffNotice {
        reason: root.nodeOffReason
        reasonSeverity: root.nodeOffSeverity
    }

    // ---- Search ----
    LogosText {
        id: searchFieldLabel
        text: qsTr("Search blocks or transactions")
        font.pixelSize: Theme.typography.secondaryText
        color: Theme.palette.textSecondary
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: Theme.spacing.small

        Shortcut {
            id: searchShortcut
            sequence: "Ctrl+K"
            context: Qt.WindowShortcut
            enabled: root.visible
            onActivated: {
                idField.textInput.forceActiveFocus()
                idField.textInput.selectAll()
            }
        }

        LogosSearchBar {
            id: idField
            Layout.fillWidth: true
            placeholderText: qsTr("Search a block id or transaction hash")
            shortcutHint: searchShortcut.nativeText
            Accessible.labelledBy: searchFieldLabel
            Accessible.name: searchFieldLabel.text
            onSubmitted: root.doSearch()
            onTextChanged: if (text.length === 0) root._reset()
        }

        LogosInfoButton {
            Layout.alignment: Qt.AlignVCenter
            title: qsTr("Explorer")
            dialogContentItem: InfoSections { info: InfoContent.explorer }
        }
    }

    // ---- Status line (searching / not found / error) ----
    LogosText {
        Layout.fillWidth: true
        visible: root.busy || root.filteredToRow
                 || root.kind === "notfound" || root.kind === "error"
        text: root.busy
            ? qsTr("Searching…")
            : root.filteredToRow
              ? qsTr("Showing slot %1.").arg(root.resultSlot)
              : root.kind === "notfound"
              ? qsTr("Nothing found for “%1”.\nThis searches blocks and transactions only.").arg(root.queriedId)
              : root.errorText
        color: (root.busy || root.filteredToRow || root.kind === "notfound")
               ? Theme.palette.textSecondary : Theme.palette.error
        font.pixelSize: Theme.typography.secondaryText
        wrapMode: Text.WordWrap
    }

    // ---- Result area ----
    LogosScrollView {
        id: resultScroll
        Layout.fillWidth: true
        Layout.fillHeight: true
        visible: root.showingResult

        ColumnLayout {
            width: resultScroll.availableWidth
            spacing: Theme.spacing.large

            // ---- Block result ----
            LogosFrame {
                Layout.fillWidth: true
                visible: root.kind === "block"
                padding: Theme.spacing.large
                backgroundColor: Theme.palette.backgroundTertiary
                radius: Theme.spacing.radiusLarge
                contentItem: ColumnLayout {
                    id: blockCol
                    spacing: Theme.spacing.small

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: Theme.spacing.small
                        LogosText {
                            text: qsTr("Block")
                            font.pixelSize: Theme.typography.secondaryText
                            font.bold: true
                        }
                        // slot / version badges
                        LogosText {
                            visible: root.block && root.block.slot.length > 0
                            text: qsTr("slot %1").arg(root.block ? root.block.slot : "")
                            font.pixelSize: Theme.typography.secondaryText
                            color: Theme.palette.textSecondary
                        }
                        LogosBadge {
                            visible: root.block && root.block.version.length > 0
                            text: root.block ? root.block.version : ""
                            backgroundColor: Theme.palette.backgroundSecondary
                            borderColor: Theme.palette.border
                            labelItem.color: Theme.palette.textSecondary
                            labelItem.font.pixelSize: Theme.typography.secondaryText
                        }
                        Item { Layout.fillWidth: true }
                        LogosCopyButton {
                            id: copyBlockJson
                            value: root.pretty(root.rawJson)
                            // Not the attached QQC2 ToolTip: that renders Qt's
                            // default styling and collides with this button's
                            // own "Copied" LogosToolTip.
                            LogosToolTip {
                                text: qsTr("Copy raw block JSON")
                                placement: LogosToolTip.Placement.Top
                                visible: copyBlockJson.hovered && !copyBlockJson.recentlyCopied
                            }
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 1
                        color: Theme.palette.borderSecondary
                    }

                    HashRow {
                        label: qsTr("Block id"); value: root.queriedId
                        onCopyRequested: (t) => root.copyToClipboard(t)
                    }
                    HashRow {
                        label: qsTr("Parent block"); value: root.block ? root.block.parentBlock : ""
                        onCopyRequested: (t) => root.copyToClipboard(t)
                    }
                    HashRow {
                        label: qsTr("Body root"); value: root.block ? root.block.blockRoot : ""
                        onCopyRequested: (t) => root.copyToClipboard(t)
                    }
                    HashRow {
                        label: qsTr("Signature"); value: root.block ? root.block.signature : ""
                        onCopyRequested: (t) => root.copyToClipboard(t)
                    }

                    LogosText {
                        text: qsTr("Proof of leadership")
                        font.pixelSize: Theme.typography.secondaryText
                        font.bold: true
                        Layout.topMargin: Theme.spacing.small
                    }
                    HashRow {
                        label: qsTr("Leader key"); value: root.block ? root.block.leaderKey : ""
                        onCopyRequested: (t) => root.copyToClipboard(t)
                    }
                    HashRow {
                        label: qsTr("Entropy"); value: root.block ? root.block.entropy : ""
                        onCopyRequested: (t) => root.copyToClipboard(t)
                    }
                    HashRow {
                        label: qsTr("Proof"); value: root.block ? root.block.proof : ""
                        onCopyRequested: (t) => root.copyToClipboard(t)
                    }
                    HashRow {
                        label: qsTr("Voucher cm"); value: root.block ? root.block.voucherCm : ""
                        onCopyRequested: (t) => root.copyToClipboard(t)
                    }

                    LogosText {
                        text: qsTr("Transactions (%1)").arg(root.block ? root.block.transactions.length : 0)
                        font.pixelSize: Theme.typography.secondaryText
                        font.bold: true
                        Layout.topMargin: Theme.spacing.small
                    }
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: Theme.spacing.small

                        Repeater {
                            model: root.block ? root.block.transactions : []
                            delegate: TransactionDelegate {
                                required property int index
                                required property string modelData
                                Layout.fillWidth: true
                                idx: index
                                json: modelData
                                onCopyToClipboard: (t) => root.copyToClipboard(t)
                            }
                        }
                        LogosText {
                            visible: root.block && root.block.transactions.length === 0
                            text: qsTr("No transactions in this block.")
                            color: Theme.palette.textSecondary
                            font.pixelSize: Theme.typography.secondaryText
                        }
                    }
                }
            }

            // ---- Transaction result ----
            LogosFrame {
                Layout.fillWidth: true
                visible: root.kind === "transaction"
                padding: Theme.spacing.large
                backgroundColor: Theme.palette.backgroundTertiary
                radius: Theme.spacing.radiusLarge

                contentItem: ColumnLayout {
                    id: txCol
                    spacing: Theme.spacing.small

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: Theme.spacing.small
                        LogosText {
                            text: qsTr("Transaction")
                            font.pixelSize: Theme.typography.secondaryText
                            font.bold: true
                        }
                        LogosText {
                            visible: root.txSlot.length > 0
                            text: qsTr("in block · slot %1").arg(root.txSlot)
                            font.pixelSize: Theme.typography.secondaryText
                            color: Theme.palette.textSecondary
                        }
                        Item { Layout.fillWidth: true }
                        LogosCopyButton {
                            id: copyTxJson
                            value: root.pretty(root.rawJson)
                            LogosToolTip {
                                text: qsTr("Copy raw transaction JSON")
                                placement: LogosToolTip.Placement.Top
                                visible: copyTxJson.hovered && !copyTxJson.recentlyCopied
                            }
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 1
                        color: Theme.palette.borderSecondary
                    }

                    HashRow {
                        label: qsTr("Transaction id"); value: root.queriedId
                        onCopyRequested: (t) => root.copyToClipboard(t)
                    }
                    HashRow {
                        visible: root.txBlockId.length > 0
                        label: qsTr("Block id"); value: root.txBlockId
                        onCopyRequested: (t) => root.copyToClipboard(t)
                    }

                    TransactionDelegate {
                        Layout.fillWidth: true
                        idx: 0
                        json: root.rawJson
                        open: true
                        onCopyToClipboard: (t) => root.copyToClipboard(t)
                    }
                }
            }
        }
    }

    // ---- Block table: the resting state, stood down by a lookup ----
    BlocksView {
        id: blocksView
        Layout.fillWidth: true
        Layout.fillHeight: true
        visible: !root.showingResult
        filterSlot: root.resultSlot

        blockModel: root.blockModel
        emptyText: !root.nodeRunning
                   ? qsTr("Start the node to see blocks arrive.")
                   : !root.nodeReportedState
                     ? qsTr("Waiting for the node to report its state...")
                     : qsTr("Waiting for the next block. Only blocks produced from now on are listed.")

        onCopyToClipboard: (text) => root.copyToClipboard(text)
    }
}
