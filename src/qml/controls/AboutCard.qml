import QtQuick
import QtQuick.Layouts

import Logos.Theme
import Logos.Controls

// Settings › About: which build this is and which module it needs.
LogosFrame {
    id: root
    objectName: "aboutCard"

    property var info: ({})
    // The UI backend (for the one-click update); null in previews.
    property var backend: null
    readonly property var upd: (backend && backend.updateState) ? backend.updateState : ({})
    readonly property string updStatus: upd.status || "idle"

    function checkUpdate() {
        if (!backend || typeof backend.checkForUpdate !== "function") return
        logos.watch(backend.checkForUpdate(), function(r) {}, function(e) {})
    }
    function runUpdate() {
        if (!backend || typeof backend.startUpdate !== "function") return
        logos.watch(backend.startUpdate(),
            function(r) { if (!r.success) root.updateError = String(r.error || "") },
            function(e) { root.updateError = String(e) })
    }
    property string updateError: ""

    padding: Theme.spacing.medium
    backgroundColor: Theme.palette.surfaceRecessed
    borderColor: "transparent"
    radius: Theme.spacing.radiusMedium

    component Row2: RowLayout {
        property string k: ""
        property string v: ""
        Layout.fillWidth: true
        visible: v.length > 0
        LogosText {
            Layout.preferredWidth: 130
            text: parent.k
            color: Theme.palette.textSecondary
            font.pixelSize: Theme.typography.secondaryText
        }
        LogosText {
            Layout.fillWidth: true
            text: parent.v
            elide: Text.ElideMiddle
            font.pixelSize: Theme.typography.secondaryText
        }
    }

    contentItem: ColumnLayout {
        spacing: Theme.spacing.tiny
        RowLayout {
            Layout.fillWidth: true
            LogosText {
                text: qsTr("About")
                font.weight: Theme.typography.weightBold
            }
            LogosBadge { text: root.info.build || qsTr("Unofficial Windows build") }
            Item { Layout.fillWidth: true }
        }
        Row2 { k: qsTr("Blockchain UI"); v: root.info.ui_version || "" }
        Row2 { k: qsTr("Needs module"); v: root.info.module_min ? qsTr("%1 or newer").arg(root.info.module_min) : "" }
        Row2 { k: qsTr("Node config"); v: root.info.config_path || "" }
        Row2 { k: qsTr("Keystore"); v: root.info.keystore_present === undefined ? "" : (root.info.keystore_present ? qsTr("found beside the config") : qsTr("not found")) }
        Row2 { k: qsTr("Maintainer"); v: "OPDE" }

        // ---- One-click update ----
        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: Theme.spacing.small
            spacing: Theme.spacing.small
            LogosText {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                font.pixelSize: Theme.typography.secondaryText
                objectName: "updateStatusText"
                text: {
                    switch (root.updStatus) {
                    case "checking": return qsTr("Checking GitHub for a newer signed release…")
                    case "current": return qsTr("Up to date (%1).").arg(root.upd.release || "")
                    case "available": return qsTr("Update available: %1 (%2)").arg(root.upd.release || "").arg((root.upd.packages || []).join(", "))
                    case "started": return qsTr("The updater window is open: it closes Basecamp, installs %1 and starts Basecamp again. The node and mining resume by themselves.").arg(root.upd.release || "")
                    case "error": return qsTr("Update check failed: %1").arg(root.upd.error || "")
                    default: return qsTr("Updates: signed releases of this Windows build on GitHub.")
                    }
                }
                color: root.updStatus === "error" ? Theme.palette.error
                     : root.updStatus === "available" ? Theme.palette.text
                     : Theme.palette.textSecondary
            }
            LogosButton {
                objectName: "checkUpdateButton"
                text: qsTr("Check for updates")
                compact: true
                enabled: root.updStatus !== "checking"
                visible: root.updStatus !== "available"
                onClicked: root.checkUpdate()
            }
            LogosButton {
                objectName: "updateNowButton"
                text: qsTr("Update now")
                compact: true
                visible: root.updStatus === "available"
                onClicked: root.runUpdate()
            }
        }
        LogosText {
            Layout.fillWidth: true
            visible: root.updateError.length > 0
            wrapMode: Text.WordWrap
            text: root.updateError
            color: Theme.palette.error
            font.pixelSize: Theme.typography.secondaryText
        }
        LogosText {
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            text: qsTr("Not an official Logos release. Includes QR Code generator by Project Nayuki (MIT).")
            font.pixelSize: Theme.typography.secondaryText
            color: Theme.palette.textTertiary
        }
    }
}
