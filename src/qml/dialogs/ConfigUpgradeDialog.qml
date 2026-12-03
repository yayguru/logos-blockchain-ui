pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

import Logos.Icons
import Logos.Theme
import Logos.Controls
import Logos.BlockchainBackend 1.0

import "../controls"

// The refused-config conversation: one dialog with two faces, chosen by
// `configState` alone.
//
//   ConfigStale       the node refused a config older than this release. The
//                     node upgrades a config from the previous release by
//                     itself when it starts, so this one is older than that
//                     and nothing here can rebuild it. Offer a fresh start.
//   ConfigUnreadable  the file is not a usable config at all: usually a typo
//                     from editing it by hand, so say where it is.
//   ConfigNewer       written by a newer node. Updating the app runs it; the
//                     newer node's pre-upgrade copy, if beside it, is a
//                     config this one can run.
//   ConfigKeystoreMissing
//                     a sound config whose keystore is not where the node
//                     looks. Putting it back fixes it; Start fresh is a new
//                     wallet.
//
// Every other configState leaves it hidden.
LogosWarningDialog {
    id: root

    // One of BlockchainBackend.ConfigState.
    required property int configState

    // Whether a keystore sits beside the config. It stays where it is either
    // way; the wording says so, because a fresh start means new keys.
    property bool hasKeystore: false

    // The node's own words for why it refused the config
    property string refusalReason: ""
    // Where the node looked for the keystore, for ConfigKeystoreMissing.
    property string keystorePath: ""
    property string configPath: ""
    // The newer node's pre-upgrade copy, for ConfigNewer; empty if not there.
    property string backupPath: ""

    signal startFreshRequested()

    function rearm(): void { d.dismissed = false }
    function dismiss(): void { d.dismissed = true }

    QtObject {
        id: d

        property bool dismissed: false

        readonly property Item hostOverlay: root.Overlay.overlay

        readonly property bool stale: root.configState === BlockchainBackend.ConfigStale
        readonly property bool unreadable: root.configState === BlockchainBackend.ConfigUnreadable
        readonly property bool keystoreMissing:
            root.configState === BlockchainBackend.ConfigKeystoreMissing
        readonly property bool newer: root.configState === BlockchainBackend.ConfigNewer

        readonly property bool shouldShow:
            d.stale || d.unreadable || d.keystoreMissing || d.newer
        readonly property real maxHeight: d.hostOverlay
            ? d.hostOverlay.height - 2 * Theme.spacing.xxlarge
            : 600

        readonly property string heading:
              d.unreadable ? qsTr("This config can't be read")
            : d.newer ? qsTr("This config is from a newer version")
            : d.keystoreMissing ? qsTr("This config's keystore is missing")
            : qsTr("This config can't be updated")

        readonly property string body:
              d.unreadable
              ? root.refusalReason + "\n\n"
                + qsTr("If it was edited by hand, fix it in a text editor, then Start the "
                       + "node again. Or Start fresh: a new node in its own folder, with a new "
                       + "keystore; this file stays as it is.")
            : d.newer
              ? root.refusalReason + " "
                + qsTr("Update blockchain-ui to run it.")
                + (root.backupPath.length > 0
                       ? " " + qsTr("Or copy the newer node's backup from before its upgrade, "
                                    + "below, over this config, then Start the node again.")
                       : "")
                + " " + qsTr("Start fresh creates a new node in its own folder; this file "
                             + "stays as it is.")
            : d.keystoreMissing
              ? qsTr("The node keeps this config's keys in a keystore file, and it isn't "
                     + "where the node looks for it. If you backed it up (Back up your keys "
                     + "saves a copy), copy that file to the path below as keystore.yaml, then "
                     + "Start the node again. Without it, Start fresh creates a new node with "
                     + "a new keystore: a new wallet.")
            : qsTr("It was written for a release older than the one this version "
                   + "upgrades from, so the node won't start with it. Starting fresh "
                   + "creates a new node in its own folder, with a new keystore — a "
                   + "new wallet, and a new set of keys.")
              + (root.hasKeystore
                     ? " " + qsTr("The keystore beside this config is left where it is.")
                     : "")

        readonly property color accent:
              d.unreadable ? Theme.palette.error
            : d.keystoreMissing || d.newer ? Theme.palette.warning
            : Theme.palette.primary

        readonly property url icon:
              d.unreadable || d.keystoreMissing || d.newer ? LogosIcons.warning
                                                           : LogosIcons.info
    }

    onConfigStateChanged: d.dismissed = false

    parent: d.hostOverlay
    anchors.centerIn: parent

    visible: d.shouldShow && !d.dismissed
    modal: true
    closePolicy: Popup.NoAutoClose

    width: d.hostOverlay
           ? Math.min(560, d.hostOverlay.width - 2 * Theme.spacing.xxlarge)
           : 560
    height: Math.min(implicitHeight, d.maxHeight)

    title: d.heading
    accentColor: d.accent
    iconSource: d.icon

    contentItem: ColumnLayout {
        spacing: Theme.spacing.medium

        LogosText {
            Layout.fillWidth: true
            Layout.fillHeight: false
            text: d.body
            wrapMode: Text.WordWrap
            color: Theme.palette.textSecondary
            font.pixelSize: Theme.typography.secondaryText
        }

        HashRow {
            objectName: "configFilePath"
            Layout.fillHeight: false
            visible: d.unreadable
            label: qsTr("Config")
            labelWidth: 72
            value: root.configPath
        }

        HashRow {
            objectName: "configBackupPath"
            Layout.fillHeight: false
            visible: d.newer && root.backupPath.length > 0
            label: qsTr("Backup")
            labelWidth: 72
            value: root.backupPath
        }

        HashRow {
            objectName: "configKeystorePath"
            Layout.fillHeight: false
            visible: d.keystoreMissing
            label: qsTr("Keystore")
            labelWidth: 72
            value: root.keystorePath
        }
    }

    leftActions: [
        LogosButton {
            objectName: "configUpgradeDismissButton"
            text: qsTr("Not now")
            onClicked: d.dismissed = true
        }
    ]

    rightActions: [
        LogosButton {
            objectName: "configStartFreshButton"
            variant: LogosButton.Variant.Primary
            text: qsTr("Start fresh")
            onClicked: root.startFreshRequested()
        }
    ]
}
