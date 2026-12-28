import QtQuick
import QtQuick.Layouts

import Logos.Theme
import Logos.Controls

// Shared form field wrapper that pairs a persistent visible LogosText label
// with a hosted form control and automatically binds both Accessible.labelledBy
// and Accessible.name for desktop screen readers (AT-SPI, NSAccessibility, UIA).
GridLayout {
    id: root

    // Visible label text (wrap in qsTr(...) at call sites).
    property string label: ""
    // Optional override for Accessible.name; falls back to `label`.
    property string accessibleLabel: ""
    readonly property string effectiveAccessibleName:
        root.accessibleLabel.length > 0 ? root.accessibleLabel : root.label

    // Qt.Vertical (stacked) or Qt.Horizontal (inline row).
    property int orientation: Qt.Vertical
    property real spacing: root.orientation === Qt.Horizontal
                           ? Theme.spacing.medium
                           : Theme.spacing.tiny

    // Label styling and sizing hooks to match existing form densities.
    property int labelWidth: -1
    property bool labelFillWidth: root.orientation === Qt.Vertical
    property color labelColor: Theme.palette.textSecondary
    property int labelPixelSize: Theme.typography.secondaryText
    property int labelWeight: Theme.typography.weightRegular
    property int labelWrapMode: Text.WordWrap

    // Whether the hosted control row expands to fill remaining width.
    property bool controlFillWidth: true

    // Optional explicit target control; defaults to the first child Item.
    property Item targetControl: null

    // Expose the label item and optional trailing header slot (e.g. balance,
    // copy button, or inline preset checkbox).
    property alias labelItem: fieldLabel
    property alias labelTrailing: trailingHost.data
    default property alias contentData: controlHost.data

    readonly property Item resolvedTarget: {
        if (root.targetControl)
            return root.targetControl
        for (let i = 0; i < controlHost.children.length; ++i) {
            const child = controlHost.children[i]
            if (child)
                return child
        }
        return null
    }

    // LogosTextField and LogosSearchBar delegate keyboard focus to an internal
    // `textInput`; bind accessibility properties there too when present.
    readonly property Item resolvedInput: {
        var t = root.resolvedTarget
        return (t && t.textInput) ? t.textInput : null
    }

    Layout.fillWidth: true
    columns: root.orientation === Qt.Horizontal ? 2 : 1
    columnSpacing: root.spacing
    rowSpacing: root.spacing

    RowLayout {
        id: labelRow
        visible: root.label.length > 0 || trailingHost.children.length > 0
        Layout.fillWidth: root.orientation === Qt.Vertical
                          || (root.labelWidth < 0 && root.labelFillWidth)
        Layout.preferredWidth: root.orientation === Qt.Horizontal && root.labelWidth >= 0
                               ? root.labelWidth : -1
        Layout.alignment: root.orientation === Qt.Horizontal
                          ? Qt.AlignVCenter
                          : (Qt.AlignLeft | Qt.AlignVCenter)
        spacing: Theme.spacing.small

        LogosText {
            id: fieldLabel
            visible: root.label.length > 0
            Layout.fillWidth: root.orientation === Qt.Vertical
                              || root.labelWidth >= 0
                              || root.labelFillWidth
            Layout.minimumWidth: 0
            text: root.label
            color: root.labelColor
            font.pixelSize: root.labelPixelSize
            font.weight: root.labelWeight
            wrapMode: root.labelWrapMode
        }

        RowLayout {
            id: trailingHost
            visible: children.length > 0
            Layout.alignment: Qt.AlignVCenter
            spacing: Theme.spacing.small
        }
    }

    RowLayout {
        id: controlHost
        Layout.fillWidth: root.controlFillWidth
        Layout.alignment: Qt.AlignVCenter
        spacing: Theme.spacing.small
    }

    Binding {
        target: root.resolvedTarget
        property: "Accessible.labelledBy"
        value: fieldLabel
        when: root.resolvedTarget !== null && root.label.length > 0
    }

    Binding {
        target: root.resolvedTarget
        property: "Accessible.name"
        value: root.effectiveAccessibleName
        when: root.resolvedTarget !== null && root.effectiveAccessibleName.length > 0
    }

    Binding {
        target: root.resolvedInput
        property: "Accessible.labelledBy"
        value: fieldLabel
        when: root.resolvedInput !== null && root.label.length > 0
    }

    Binding {
        target: root.resolvedInput
        property: "Accessible.name"
        value: root.effectiveAccessibleName
        when: root.resolvedInput !== null && root.effectiveAccessibleName.length > 0
    }
}
