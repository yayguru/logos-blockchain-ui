import QtQuick
import QtQuick.Controls

import Logos.Theme

// Shared keyboard- and screen-reader-accessible interactive wrapper for custom
// clickable surfaces (cards, expandable table rows, disclosure headers).
//
// Extends AbstractButton so pointer clicks and Space activation work natively,
// adds Return/Enter activation, renders a visible focus ring on visualFocus,
// and exposes declarative Accessible semantics including optional expanded /
// collapsed state labeling.
AbstractButton {
    id: root

    property real radius: Theme.spacing.radiusSmall
    property color backgroundColor: "transparent"
    property color focusBorderColor: Theme.palette.overlayOrange
    property int focusBorderWidth: 2

    property int accessibleRole: Accessible.Button
    property string accessibleName: text
    property bool accessibleCheckable: checkable
    property bool accessibleChecked: checked
    property bool expandable: false
    property bool expanded: false

    activeFocusOnTab: true
    hoverEnabled: true
    padding: 0

    Accessible.role: root.accessibleRole
    Accessible.name: root.expandable
                     ? root.accessibleName + (root.expanded ? qsTr(", expanded") : qsTr(", collapsed"))
                     : root.accessibleName
    Accessible.checkable: root.accessibleCheckable
    Accessible.checked: root.accessibleChecked
    Accessible.onPressAction: if (root.enabled) root.click()

    Keys.onReturnPressed: function(event) {
        if (!root.enabled)
            return
        event.accepted = true
        root.click()
    }

    Keys.onEnterPressed: function(event) {
        if (!root.enabled)
            return
        event.accepted = true
        root.click()
    }

    background: Rectangle {
        radius: root.radius
        color: root.backgroundColor

        HoverHandler {
            enabled: root.enabled
            cursorShape: Qt.PointingHandCursor
        }
    }

    Rectangle {
        id: focusRing
        parent: root
        anchors.fill: parent
        z: 100
        radius: root.radius
        color: "transparent"
        border.width: root.focusBorderWidth
        border.color: root.focusBorderColor
        visible: root.visualFocus
    }
}
