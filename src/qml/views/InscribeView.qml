import QtQuick
import QtQuick.Layouts
import QtQuick.Dialogs

import Logos.Theme
import Logos.Controls

import "../controls"
import "../Units.js" as Units
import "../WalletTools.js" as WalletTools

// Inscribe: fee preview first, submit only after an explicit confirm.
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
    property var chain: null
    readonly property bool autoIdentPending: d.autoIdent

    signal estimateRequested(string requestJson)
    signal submitRequested(string requestJson)
    signal keygenRequested(string keyPath)
    signal identRequested(string keyPath)
    signal copyToClipboard(string text)

    function setPreview(success, text) {
        d.pending = false
        d.previewOk = success
        d.previewText = text
        d.txHash = ""
        if (success)
            d.parsePreview(text)
    }
    function setIdent(success, text) {
        d.pending = false
        var quiet = d.autoIdent
        d.autoIdent = false
        if (!success) {
            // The automatic lookup on open stays silent when there is no key yet.
            if (quiet)
                return
            d.previewOk = false
            d.previewText = text
            return
        }
        try {
            var o = JSON.parse(text)
            if (o.channel_id)
                channelIdField.text = o.channel_id
            if (o.signer)
                d.signer = o.signer
        } catch (e) {
            d.previewOk = false
            d.previewText = text
        }
    }
    function setSubmitResult(success, text) {
        // The fee moved above the cap between Estimate and Confirm. Nothing was
        // signed or sent, so one automatic retry with a higher cap is safe, but
        // only when the user did not set their own cap.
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
            try {
                var o = JSON.parse(text)
                d.txHash = o.tx_hash || text
            } catch (e) {
                d.txHash = text
            }
            // A sent preview is spent: Confirm must not send the same
            // inscription again. A new Estimate re-arms it.
            d.estimatedFee = ""
            confirmBox.checked = false
        }
    }

    spacing: Theme.spacing.large

    onNodeRunningChanged: d.tryAutoIdent()
    onNodeDataDirChanged: d.tryAutoIdent()
    Component.onCompleted: d.tryAutoIdent()
    Component.onDestruction: d.clearImageSelection()

    QtObject {
        id: d
        property bool pending: false
        property bool previewOk: false
        property string previewText: ""
        property string estimatedFee: ""
        property bool retried: false
        property string signer: ""
        property string txHash: ""
        property int mode: 0 // 0 text, 1 file, 2 image
        onModeChanged: {
            if (mode !== 2)
                clearImageSelection()
        }
        // Image mode: opaque handle and display filename from backend-mediated selection.
        property string imageHandle: ""
        property string imageDisplayName: ""
        property string imageKind: ""
        property real imageSize: -1
        property string imageError: ""
        property string imageDataUrl: ""
        property int imageWidth: 0
        property int imageHeight: 0
        readonly property int imageMaxBytes: 512 * 1024
        function clearImageSelection() {
            if (imageHandle.length && root.chain && typeof root.chain.releaseFileHandle === "function")
                root.chain.releaseFileHandle(imageHandle)
            imageHandle = ""
            imageDisplayName = ""
            imageKind = ""
            imageSize = -1
            imageError = ""
            imageDataUrl = ""
            imageWidth = 0
            imageHeight = 0
            estimatedFee = ""
        }
        function chooseImage() {
            if (!root.chain || !root.chain.inspectAvailable) {
                imageError = qsTr("This backend cannot check image files; update the app.")
                return
            }
            if (root.chain.pickImageAvailable) {
                root.chain.pickImageFile(function(ok, v) {
                    if (!ok) {
                        imageError = String(v)
                        return
                    }
                    if (v && v.cancelled)
                        return
                    if (v && v.unavailable) {
                        imageDialog.open()
                        return
                    }
                    if (v && v.handle)
                        inspectImageHandle(String(v.handle), String(v.name || ""))
                    else
                        imageError = qsTr("Could not select the image file.")
                })
                return
            }
            imageDialog.open()
        }
        function registerFallbackImage(selectedUrl) {
            if (!root.chain || !root.chain.registerImageAvailable) {
                imageError = qsTr("This backend cannot check image files; update the app.")
                return
            }
            root.chain.registerImageFile(selectedUrl, function(ok, v) {
                if (!ok) {
                    clearImageSelection()
                    imageError = String(v)
                    return
                }
                if (v && v.handle)
                    inspectImageHandle(String(v.handle), String(v.name || ""))
                else
                    imageError = qsTr("File is not an approved local image.")
            })
        }
        function inspectImageHandle(handle, displayName) {
            if (imageHandle.length && imageHandle !== handle && root.chain
                    && typeof root.chain.releaseFileHandle === "function") {
                root.chain.releaseFileHandle(imageHandle)
            }
            imageHandle = handle
            imageDisplayName = displayName
            imageKind = ""
            imageSize = -1
            imageError = ""
            imageDataUrl = ""
            imageWidth = 0
            imageHeight = 0
            estimatedFee = ""
            if (!root.chain || !root.chain.inspectAvailable) {
                imageError = qsTr("This backend cannot check image files; update the app.")
                return
            }
            root.chain.inspectFile(handle, function(ok, v) {
                if (!ok) {
                    clearImageSelection()
                    imageError = String(v)
                    return
                }
                if (v.name)
                    imageDisplayName = String(v.name)
                imageKind = String(v.kind || "")
                imageSize = Number(v.size || 0)
                imageDataUrl = String(v.previewUrl || "")
                imageWidth = Number(v.width || 0)
                imageHeight = Number(v.height || 0)
                if (["png", "jpeg", "gif", "webp"].indexOf(imageKind) < 0)
                    imageError = qsTr("Not a PNG, JPEG, GIF or WebP image.")
                else if (imageSize > imageMaxBytes)
                    imageError = qsTr("The image is %1 KB; the limit is %2 KB. Make it smaller (fees grow with size).")
                                     .arg(Math.ceil(imageSize / 1024)).arg(imageMaxBytes / 1024)
                else if (imageSize <= 0)
                    imageError = qsTr("The image file is empty.")
            })
        }
        property bool autoIdent: false
        property bool autoIdentDone: false

        // Fill the channel id from the default key once, so the history below
        // has something to show without a click. Read-only.
        function tryAutoIdent() {
            if (autoIdentDone || !root.nodeRunning || channelIdField.text.trim().length)
                return
            var p = defaultKeyPath()
            if (!p.length)
                return
            autoIdentDone = true
            autoIdent = true
            root.identRequested(p)
        }

        function parsePreview(text) {
            try {
                var o = JSON.parse(text)
                estimatedFee = o.estimated_fee ? String(o.estimated_fee) : ""
                if (o.channel_id)
                    channelIdField.text = o.channel_id
                if (o.signer)
                    signer = o.signer
            } catch (e) {
                estimatedFee = ""
            }
        }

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

        // The user's own fee cap: { set, error, lepta }. Empty field = automatic.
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
                funding_public_key: fundingKey(),
                priority_fee_percent: 12
            }
            if (!dry) {
                var cap = capOverride > 0 ? capOverride : activeCap()
                if (cap > 0)
                    req.max_tx_fee = cap
            }
            var cid = channelIdField.text.trim()
            if (cid.length)
                req.channel_id = cid
            var parent = parentField.text.trim()
            if (parent.length)
                req.parent_msg_id = parent
            if (d.mode === 1) {
                req.payload_path = filePathField.text.trim()
            } else if (d.mode === 2) {
                req.payload_handle = d.imageHandle
            } else {
                var utf8 = unescape(encodeURIComponent(textArea.text))
                var hex = ""
                for (var i = 0; i < utf8.length; ++i)
                    hex += ("0" + utf8.charCodeAt(i).toString(16)).slice(-2)
                req.payload_hex = hex
            }
            return JSON.stringify(req)
        }

        function validForPreview() {
            if (!defaultKeyPath().length)
                return qsTr("Choose or generate a channel key file first.")
            if (d.mode === 1 && !filePathField.text.trim().length)
                return qsTr("Choose a file to inscribe.")
            if (d.mode === 2 && !d.imageHandle.length)
                return qsTr("Choose an image to inscribe.")
            if (d.mode === 2 && (d.imageError.length || d.imageSize < 0))
                return d.imageError.length ? d.imageError : qsTr("Checking the image…")
            if (d.mode === 0 && !textArea.text.trim().length)
                return qsTr("Type some text to inscribe.")
            if (!fundingKey().length)
                return qsTr("Select a funding account for the fee.")
            return ""
        }
    }

    NodeOffNotice {
        reason: root.nodeOffReason
        reasonSeverity: root.nodeOffSeverity
    }

    LogosScrollView {
        id: inscribeScroll
        Layout.fillWidth: true
        Layout.fillHeight: true
        clip: true

        ColumnLayout {
            width: inscribeScroll.availableWidth
            spacing: Theme.spacing.large


            LogosText {
                Accessible.name: text
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                text: qsTr("An inscription is public and permanent. You will see the fee first; nothing is sent until you confirm.")
                color: Theme.palette.textSecondary
            }

            LogosText { text: qsTr("Channel key file"); color: Theme.palette.text }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.spacing.small
                LogosTextField {
                    id: keyPathField
                    Layout.fillWidth: true
                    placeholderText: qsTr("Path to inscribe_key.json")
                }
                LogosButton {
                    text: qsTr("Generate")
                    enabled: !d.pending
                    onClicked: {
                        var path = d.defaultKeyPath()
                        if (!path.length)
                            return
                        keyPathField.text = path
                        d.pending = true
                        root.keygenRequested(path)
                    }
                }
                LogosButton {
                    text: qsTr("Load id")
                    enabled: !d.pending && d.defaultKeyPath().length
                    onClicked: {
                        d.pending = true
                        root.identRequested(d.defaultKeyPath())
                    }
                }
            }

            LogosText { text: qsTr("Channel id (optional; default is LXM1 of the channel key)"); color: Theme.palette.text }
            LogosTextField {
                id: channelIdField
                Layout.fillWidth: true
                placeholderText: "64 hex characters"
            }

            LogosText { text: qsTr("Parent message id (optional; default is the channel tip or root)"); color: Theme.palette.text }
            LogosTextField {
                id: parentField
                Layout.fillWidth: true
                placeholderText: "64 hex characters"
            }

            RowLayout {
                LogosButton {
                    text: qsTr("Text")
                    variant: d.mode === 0 ? LogosButton.Variant.Primary : LogosButton.Variant.Secondary
                    onClicked: d.mode = 0
                }
                LogosButton {
                    text: qsTr("File")
                    variant: d.mode === 1 ? LogosButton.Variant.Primary : LogosButton.Variant.Secondary
                    onClicked: d.mode = 1
                }
                LogosButton {
                    objectName: "inscribeImageModeButton"
                    text: qsTr("Image")
                    variant: d.mode === 2 ? LogosButton.Variant.Primary : LogosButton.Variant.Secondary
                    onClicked: { d.mode = 2; d.estimatedFee = "" }
                }
            }

            LogosTextArea {
                id: textArea
                Layout.fillWidth: true
                Layout.preferredHeight: 140
                visible: d.mode === 0
                placeholderText: qsTr("Text to write on-chain")
                wrapMode: TextEdit.Wrap
            }

            RowLayout {
                Layout.fillWidth: true
                visible: d.mode === 1
                LogosTextField {
                    id: filePathField
                    Layout.fillWidth: true
                    placeholderText: qsTr("File to inscribe")
                    readOnly: true
                }
                LogosButton {
                    text: qsTr("Browse")
                    onClicked: fileDialog.open()
                }
            }

            // ---- Image mode ----
            ColumnLayout {
                Layout.fillWidth: true
                visible: d.mode === 2
                spacing: Theme.spacing.small
                RowLayout {
                    Layout.fillWidth: true
                    LogosTextField {
                        objectName: "imagePathField"
                        Layout.fillWidth: true
                        placeholderText: qsTr("PNG, JPEG, GIF or WebP, up to %1 KB").arg(d.imageMaxBytes / 1024)
                        readOnly: true
                        text: d.imageDisplayName
                    }
                    LogosButton {
                        objectName: "imageBrowseButton"
                        text: qsTr("Choose image")
                        onClicked: d.chooseImage()
                    }
                }
                Image {
                    id: imagePreview
                    objectName: "imagePreview"
                    visible: d.imageHandle.length > 0 && d.imageError.length === 0 && status !== Image.Error
                    Layout.preferredHeight: visible ? Math.min(220, Math.max(48, implicitHeight)) : 0
                    Layout.preferredWidth: visible ? Math.min(360, implicitWidth) : 0
                    fillMode: Image.PreserveAspectFit
                    asynchronous: true
                    cache: false
                    sourceSize.width: 720
                    // Only the cached copy inside the plugin folder: Basecamp's
                    // sandbox blocks file:// anywhere else, and data: URLs.
                    source: d.imageDataUrl
                }
                LogosText {
                    Accessible.name: text
                    visible: d.imageHandle.length > 0 && d.imageError.length === 0 && d.imageSize >= 0
                    text: qsTr("%1 · %2 KB%3").arg(d.imageKind.toUpperCase()).arg((d.imageSize / 1024).toFixed(1))
                              .arg(imagePreview.status === Image.Ready
                                   ? (d.imageWidth > 0 ? qsTr(" · %1×%2 px").arg(d.imageWidth).arg(d.imageHeight) : "")
                                   : (imagePreview.status === Image.Error ? qsTr(" · no preview for this format here") : ""))
                    font.pixelSize: Theme.typography.secondaryText
                    color: Theme.palette.textSecondary
                }
                LogosText {
                    Accessible.name: text
                    objectName: "imageErrorText"
                    Layout.fillWidth: true
                    visible: d.imageError.length > 0
                    wrapMode: Text.WordWrap
                    text: d.imageError
                    color: Theme.palette.error
                    font.pixelSize: Theme.typography.secondaryText
                }
                LogosText {
                    Accessible.name: text
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    text: qsTr("The image's raw bytes go on chain as they are (metadata included), and anyone can read them back. Fees grow with size.")
                    color: Theme.palette.textTertiary
                    font.pixelSize: Theme.typography.secondaryText
                }
            }

            FileDialog {
                id: imageDialog
                title: qsTr("Select an image to inscribe")
                fileMode: FileDialog.OpenFile
                nameFilters: [qsTr("Images (*.png *.jpg *.jpeg *.gif *.webp)")]
                onAccepted: d.registerFallbackImage(selectedFile.toString())
            }

            FileDialog {
                id: fileDialog
                title: qsTr("Select a file to inscribe")
                fileMode: FileDialog.OpenFile
                onAccepted: {
                    var u = selectedFile.toString()
                    if (u.indexOf("file://") === 0)
                        u = u.substring(7)
                    // Windows file:///C:/...
                    if (u.indexOf("/") === 0 && u.length > 2 && u[2] === ":")
                        u = u.substring(1)
                    filePathField.text = decodeURIComponent(u)
                }
            }

            LogosText { text: qsTr("Fee paid from"); color: Theme.palette.text }
            LogosComboBox {
                id: fundingCombo
                Layout.fillWidth: true
                implicitHeight: 40
                // Use the published accountRows list (address/label), not a freshly
                // allocated string array. Rebuilding a string model on every
                // accountRows publish (balance refresh) resets currentIndex to -1,
                // so Estimate thought no funding account was selected and never
                // called the module.
                model: root.accountRows
                textRole: "label"
                valueRole: "address"
                onModelChanged: {
                    if (count > 0 && currentIndex < 0)
                        currentIndex = 0
                }
            }

            LogosText { text: qsTr("Max fee (optional)"); color: Theme.palette.text }
            LogosTextField {
                id: maxFeeField
                Layout.fillWidth: true
                placeholderText: qsTr("Automatic: twice the estimate. Or type a limit in %1, e.g. 0.00001").arg(Units.SYMBOL)
            }
            LogosText {
                visible: maxFeeField.text.trim().length > 0
                readonly property var cap: d.userCap()
                text: cap.error.length ? cap.error : qsTr("The fee will not go above %1.").arg(Units.format(cap.lepta))
                color: cap.error.length ? Theme.palette.error : Theme.palette.textSecondary
                wrapMode: Text.WordWrap
                Layout.fillWidth: true
                Accessible.name: text
            }

            RowLayout {
                LogosButton {
                    text: qsTr("Estimate fee")
                    enabled: !d.pending && root.nodeRunning
                    onClicked: {
                        var err = d.validForPreview()
                        if (err.length) {
                            d.previewOk = false
                            d.previewText = err
                            return
                        }
                        d.pending = true
                        d.estimatedFee = ""
                        d.txHash = ""
                        d.retried = false
                        root.estimateRequested(d.buildRequest(true))
                    }
                }
                LogosButton {
                    text: qsTr("Confirm and send")
                    enabled: !d.pending && root.nodeRunning && d.estimatedFee.length > 0 && confirmBox.checked
                             && d.userCap().error.length === 0
                    onClicked: {
                        d.retried = false
                        d.pending = true
                        root.submitRequested(d.buildRequest(false))
                    }
                }
            }

            RowLayout {
                visible: d.estimatedFee.length > 0
                spacing: Theme.spacing.small
                LogosSwitch { id: confirmBox; checked: false }
                LogosText {
                    Accessible.name: text
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    text: qsTr("I understand this is public, permanent, and costs about %1.").arg(Units.format(String(d.estimatedFee)) || d.estimatedFee)
                }
            }

            LogosText {
                visible: d.estimatedFee.length > 0
                readonly property real capNum: d.activeCap()
                text: (capNum > 0
                       ? qsTr("Fee ≈ %1 (incl. 12% priority); it will not go above %2. Nothing sent yet.")
                             .arg(Units.format(String(d.estimatedFee)) || d.estimatedFee).arg(Units.format(String(capNum)))
                       : qsTr("Fee ≈ %1 (incl. 12% priority). Nothing sent yet.").arg(Units.format(String(d.estimatedFee)) || d.estimatedFee))
                color: Theme.palette.text
                wrapMode: Text.WordWrap
                Layout.fillWidth: true
                Accessible.name: text
            }

            HashRow {
                visible: d.txHash.length > 0
                label: qsTr("Transaction")
                value: d.txHash
                onCopyRequested: root.copyToClipboard(d.txHash)
            }

            LogosText {
                visible: d.previewText.length > 0 && d.txHash.length === 0
                text: d.previewText
                color: d.previewOk ? Theme.palette.textSecondary : Theme.palette.error
                wrapMode: Text.WrapAnywhere
                Layout.fillWidth: true
                Accessible.name: text
            }

            InscriptionHistory {
                channelId: channelIdField.text
                nodeRunning: root.nodeRunning
                chain: root.chain
                onCopyToClipboard: (text) => root.copyToClipboard(text)
            }

        }
    }
}
