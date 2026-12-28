import QtQuick

import Logos.Controls

// A LogosComboBox over account rows ({ address, label, … }) that shows the
// account `address` names, whatever happens to the list.
//
// ComboBox answers a new model by jumping to its first row, and the account
// list is replaced on every node start, in a new order each time, so a pick
// held as a row would silently become another account. Here the pick is an
// address the parent holds: `address` in, `picked(address)` out. Nothing is
// picked until the user picks, and an account that leaves the list reads as
// no pick.
LogosComboBox {
    id: root

    property string address: ""
    property string accessibleLabel: ""
    property Item accessibleLabelledBy: null

    signal picked(string address)

    Accessible.name: root.accessibleLabel.length > 0 ? root.accessibleLabel : root.placeholderText
    Accessible.labelledBy: root.accessibleLabelledBy

    textRole: "label"
    valueRole: "address"
    currentIndex: -1

    onAddressChanged: d.follow()
    onModelChanged: d.follow()
    onActivated: root.picked(String(root.currentValue || ""))
    Component.onCompleted: {
        d.completed = true
        d.follow()
    }

    QtObject {
        id: d

        property bool completed: false

        function follow() {
            if (!d.completed)
                return
            const at = root.address.length > 0 ? root.indexOfValue(root.address) : -1
            if (root.currentIndex !== at)
                root.currentIndex = at
            if (at < 0 && root.address.length > 0)
                root.picked("")
        }
    }
}
