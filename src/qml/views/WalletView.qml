import QtQuick
import QtQuick.Layouts
import QtCore

import Logos.Theme
import Logos.Controls

import "../controls"

// Wallet section: Accounts, Transfer, LEZ Bridge, LEZ Send, Inscribe, and an unfoldable
// "Others" group (Channel Deposit, Channel Withdraw, SDP), folded by default.
RowLayout {
    id: root

    property var accountsModel: null
    property var accountRows: []
    property var accountBalances: ({})
    property bool nodeRunning: false
    // Why the node cannot answer, or empty when it can. Passed down rather
    // than re-derived: "start the node" is wrong advice for a node that is
    // already running and merely catching up.
    property string nodeOffReason: ""
    // A LogosNotice.Severity for the banner above.
    property int nodeOffSeverity: LogosNotice.Info
    // The LEZ channel a deposit can be pre-filled with, or empty when this
    // build carries none.
    property string lezChannelId: ""
    property string nodeDataDir: ""
    // Read-only chain access ({ info(cb), block(id, cb) }) for the tracker and
    // inscription history.
    property var chain: null
    // Built-in LEZ account (windows.13).
    property bool lezSupported: false
    property var lezAccount: ({ exists: false })
    property string lezBalance: ""
    property string lezError: ""
    property bool lezBusy: false
    signal lezCreateRequested()
    signal lezRefreshRequested()
    Component.onCompleted: root.lezRefreshRequested()
    onVisibleChanged: if (visible) root.lezRefreshRequested()

    // ---- Requests out (the host orchestrates these) ----
    signal refreshAccountsRequested()
    signal transferRequested(string fromKeyHex, string toKeyHex, string amount)
    // Gas prices for a fee preview; answered with setGasPrices(target, ...).
    signal gasPricesRequested(string target)
    signal lezNotesRequested(string addressHex)
    signal lezSplitRequested(string fromKeyHex, string amountTokens)
    signal lezDepositRequested(string channelIdHex, var inputNoteIdHexes,
                               string metadataBase58, string changePublicKeyHex,
                               var fundingPublicKeyHexes, string maxTxFeeTokens)
    signal getNotesRequested(string addressHex, string optionalTipHex)
    signal submitRequested(string channelIdHex, var inputNoteIdHexes,
                           string metadataBase58, string changePublicKeyHex,
                           var fundingPublicKeyHexes, string maxTxFee,
                           string optionalTipHex)
    signal inscribeEstimateRequested(string requestJson)
    signal inscribeSubmitRequested(string requestJson)
    signal withdrawEstimateRequested(string requestJson)
    signal withdrawSubmitRequested(string requestJson)
    signal channelKeygenRequested(string keyPath)
    signal channelIdentRequested(string keyPath)
    signal sdpStatusRequested(string kind, string serviceType)
    signal sdpPreviewRequested(string kind, string requestJson)
    signal sdpSubmitRequested(string kind, string requestJson)
    signal copyToClipboard(string text)
    // Wallet accounts (windows.16): new account, display names, receive QR.
    property bool keysBackedUp: true
    signal createAccountRequested(string title)
    signal accountRenameRequested(string address, string label)
    signal qrRequested(string text)
    signal restartNodeRequested()
    signal backupKeysRequested()
    function setCreateAccountResult(success, value) { accountsView.setCreateResult(success, value) }
    function setQr(success, value) { accountsView.setQr(success, value) }
    function clearPendingAccounts() { accountsView.clearPending() }
    function setPendingAccountsInfo(info) { accountsView.pendingInfo = info }

    // ---- Results back in ----
    function setTransferHash(hash) { transferView.setTransferHash(hash) }
    function setTransferError(message) { transferView.setTransferError(message) }
    function setGasPrices(target, success, value) {
        if (target === "lez") lezBridgeView.setGasPrices(success, value)
        else transferView.setGasPrices(success, value)
    }
    function setLezNotes(success, value) { lezBridgeView.setNotes(success, value) }
    function setLezSplitResult(success, value) { lezBridgeView.setSplitResult(success, value) }
    function setLezDepositResult(success, value) { lezBridgeView.setDepositResult(success, value) }
    function setNotes(address, value) { channelDepositView.setNotes(address, value) }
    function setNotesError(address, message) {
        channelDepositView.setNotesError(address, message)
    }
    function setSubmitResult(success, value) {
        channelDepositView.setSubmitResult(success, value)
    }
    function setInscribePreview(success, value) { inscribeView.setPreview(success, value) }
    function setChannelIdent(success, value) {
        // The Inscribe view's silent lookup on open is not the user's Load id in
        // Channel Withdraw; a missing key must not show an error there.
        var auto = inscribeView.autoIdentPending
        inscribeView.setIdent(success, value)
        if (!auto || success)
            withdrawView.setIdent(success, value)
    }
    function setInscribeResult(success, value) { inscribeView.setSubmitResult(success, value) }
    function setWithdrawPreview(success, value) { withdrawView.setPreview(success, value) }
    function setWithdrawResult(success, value) { withdrawView.setSubmitResult(success, value) }
    function setSdpStatus(success, value) { sdpView.setStatus(success, value) }
    function setSdpPreview(success, value) { sdpView.setPreview(success, value) }
    function setSdpResult(success, value) { sdpView.setSubmitResult(success, value) }

    spacing: root.width < 900 ? Theme.spacing.medium : Theme.spacing.large

    // The pages stay in walletStack in their old order; the nav only lists them
    // differently. `stack` is the walletStack index a nav entry opens.
    readonly property var kOtherPages: [3, 5, 6]
    property bool othersOpen: navStore.othersOpen
    readonly property bool onOtherPage: kOtherPages.indexOf(walletStack.currentIndex) >= 0
    readonly property var navSections: {
        var list = [
            // No needsNode: every section states why it cannot answer
            // rather than being unreachable, same as the tabs above.
            { label: qsTr("Accounts"), icon: "", stack: 0 },
            { label: qsTr("Transfer"), icon: "", stack: 1 },
            { label: qsTr("LEZ Bridge"), icon: "", stack: 2 },
            { label: qsTr("LEZ Send"), icon: "", stack: 7 },
            { label: qsTr("Inscribe"), icon: "", stack: 4 },
            { label: qsTr("Others"), icon: "", stack: -1, group: true, open: root.othersOpen }
        ]
        if (root.othersOpen) {
            list.push({ label: qsTr("Channel Deposit"), icon: "", stack: 3, indent: true })
            list.push({ label: qsTr("Channel Withdraw"), icon: "", stack: 5, indent: true })
            list.push({ label: qsTr("SDP"), icon: "", stack: 6, indent: true })
        }
        return list
    }
    // Nav row of the page shown: its own row, or the "Others" row while folded.
    readonly property int navCurrent: {
        var cur = walletStack.currentIndex
        for (var i = 0; i < navSections.length; ++i)
            if (navSections[i].stack === cur) return i
        if (root.onOtherPage)
            for (var j = 0; j < navSections.length; ++j)
                if (navSections[j].group) return j
        return 0
    }
    // Open a page by name (e.g. from a link elsewhere), unfolding its group.
    function showStackPage(i) {
        if (kOtherPages.indexOf(i) >= 0 && !navStore.othersOpen)
            navStore.othersOpen = true
        walletStack.currentIndex = i
    }

    Settings {
        id: navStore
        location: StandardPaths.writableLocation(StandardPaths.AppConfigLocation) + "/blockchain_ui_nav.ini"
        category: "WalletNav"
        property bool othersOpen: false
    }

    SectionNav {
        objectName: "walletNav"
        sections: root.navSections
        nodeRunning: root.nodeRunning
        currentIndex: root.navCurrent
        onSectionActivated: (index) => {
            var sec = root.navSections[index]
            if (sec.group) navStore.othersOpen = !navStore.othersOpen
            else walletStack.currentIndex = sec.stack
        }
    }

    LogosFrame {
        Layout.fillWidth: true
        Layout.fillHeight: true
        padding: root.width < 900 ? Theme.spacing.medium : Theme.spacing.large
        backgroundColor: Theme.palette.surfaceRaised
        borderColor: "transparent"
        radius: Theme.spacing.radiusLarge

        contentItem: StackLayout {
            id: walletStack

            AccountsView {
                id: accountsView
                nodeOffSeverity: root.nodeOffSeverity
                nodeOffReason: root.nodeOffReason
                accountsModel: root.accountsModel
                lezSupported: root.lezSupported
                lezAccount: root.lezAccount
                lezBalance: root.lezBalance
                lezError: root.lezError
                lezBusy: root.lezBusy
                onLezCreateRequested: root.lezCreateRequested()
                onLezRefreshRequested: root.lezRefreshRequested()
                onRefreshAccountsRequested: root.refreshAccountsRequested()
                onCopyToClipboard: (text) => root.copyToClipboard(text)
                nodeRunning: root.nodeRunning
                keysBackedUp: root.keysBackedUp
                onCreateAccountRequested: (title) => root.createAccountRequested(title)
                onRenameRequested: (address, label) => root.accountRenameRequested(address, label)
                onQrRequested: (text) => root.qrRequested(text)
                onRestartNodeRequested: root.restartNodeRequested()
                onBackupKeysRequested: root.backupKeysRequested()
            }

            TransferView {
                id: transferView
                objectName: "transferView"
                nodeOffSeverity: root.nodeOffSeverity
                nodeRunning: root.nodeRunning
                nodeOffReason: root.nodeOffReason
                accountRows: root.accountRows
                accountBalances: root.accountBalances
                onTransferRequested: (fromKeyHex, toKeyHex, amount) =>
                    root.transferRequested(fromKeyHex, toKeyHex, amount)
                onGasPricesRequested: root.gasPricesRequested("transfer")
                onCopyToClipboard: (text) => root.copyToClipboard(text)
            }

            LezBridgeView {
                id: lezBridgeView
                nodeOffSeverity: root.nodeOffSeverity
                nodeOffReason: root.nodeOffReason
                accountRows: root.accountRows
                nodeRunning: root.nodeRunning
                lezChannelId: root.lezChannelId
                chain: root.chain
                lezSupported: root.lezSupported
                lezAccount: root.lezAccount
                lezBalance: root.lezBalance
                lezError: root.lezError
                lezBusy: root.lezBusy
                onLezCreateRequested: root.lezCreateRequested()
                onLezRefreshRequested: root.lezRefreshRequested()
                onNotesRequested: (addressHex) => root.lezNotesRequested(addressHex)
                onGasPricesRequested: root.gasPricesRequested("lez")
                onSplitRequested: (fromKeyHex, amountTokens) =>
                    root.lezSplitRequested(fromKeyHex, amountTokens)
                onDepositRequested: (channelIdHex, inputNoteIdHexes, metadataBase58,
                                     changePublicKeyHex, fundingPublicKeyHexes, maxTxFeeTokens) =>
                    root.lezDepositRequested(channelIdHex, inputNoteIdHexes, metadataBase58,
                                             changePublicKeyHex, fundingPublicKeyHexes, maxTxFeeTokens)
                onCopyToClipboard: (text) => root.copyToClipboard(text)
            }

            ChannelDepositView {
                id: channelDepositView
                objectName: "channelDepositView"
                nodeOffSeverity: root.nodeOffSeverity
                nodeOffReason: root.nodeOffReason
                accountRows: root.accountRows
                accountBalances: root.accountBalances
                nodeRunning: root.nodeRunning
                lezChannelId: root.lezChannelId
                onGetNotesRequested: (addressHex, optionalTipHex) =>
                    root.getNotesRequested(addressHex, optionalTipHex)
                onSubmitRequested: (channelIdHex, inputNoteIdHexes, metadataBase58,
                                    changePublicKeyHex, fundingPublicKeyHexes,
                                    maxTxFee, optionalTipHex) =>
                    root.submitRequested(channelIdHex, inputNoteIdHexes, metadataBase58,
                                         changePublicKeyHex, fundingPublicKeyHexes,
                                         maxTxFee, optionalTipHex)
                onCopyToClipboard: (text) => root.copyToClipboard(text)
            }

            InscribeView {
                id: inscribeView
                nodeOffSeverity: root.nodeOffSeverity
                nodeOffReason: root.nodeOffReason
                accountRows: root.accountRows
                nodeRunning: root.nodeRunning
                nodeDataDir: root.nodeDataDir
                chain: root.chain
                onEstimateRequested: (requestJson) => root.inscribeEstimateRequested(requestJson)
                onSubmitRequested: (requestJson) => root.inscribeSubmitRequested(requestJson)
                onKeygenRequested: (keyPath) => root.channelKeygenRequested(keyPath)
                onIdentRequested: (keyPath) => root.channelIdentRequested(keyPath)
                onCopyToClipboard: (text) => root.copyToClipboard(text)
            }

            ChannelWithdrawView {
                id: withdrawView
                nodeOffSeverity: root.nodeOffSeverity
                nodeOffReason: root.nodeOffReason
                accountRows: root.accountRows
                nodeRunning: root.nodeRunning
                nodeDataDir: root.nodeDataDir
                onEstimateRequested: (requestJson) => root.withdrawEstimateRequested(requestJson)
                onSubmitRequested: (requestJson) => root.withdrawSubmitRequested(requestJson)
                onIdentRequested: (keyPath) => root.channelIdentRequested(keyPath)
                onCopyToClipboard: (text) => root.copyToClipboard(text)
            }

            SdpView {
                id: sdpView
                nodeOffSeverity: root.nodeOffSeverity
                nodeOffReason: root.nodeOffReason
                nodeRunning: root.nodeRunning
                onStatusRequested: (kind, serviceType) => root.sdpStatusRequested(kind, serviceType)
                onPreviewRequested: (kind, requestJson) => root.sdpPreviewRequested(kind, requestJson)
                onSubmitRequested: (kind, requestJson) => root.sdpSubmitRequested(kind, requestJson)
                onCopyToClipboard: (text) => root.copyToClipboard(text)
            }

            // index 7 (UI windows.8)
            LezSendView {
                id: lezSendView
                chain: root.chain
                lezSupported: root.lezSupported
                lezAccount: root.lezAccount
                lezBalance: root.lezBalance
                onCopyToClipboard: (text) => root.copyToClipboard(text)
                onLezRefreshRequested: root.lezRefreshRequested()
            }
        }
    }
}
