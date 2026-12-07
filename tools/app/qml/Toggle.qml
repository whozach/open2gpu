// SPDX-License-Identifier: MIT
import QtQuick

// On/off switch. The knob slides; the track colour fades.
Item {
    id: t
    property bool checked: false
    signal toggled(bool on)
    readonly property bool o2gControl: true
    property string label: ""                      // what it turns on, for screen readers
    Accessible.role: Accessible.CheckBox
    Accessible.name: label
    Accessible.checkable: true
    Accessible.checked: checked
    Accessible.focusable: true
    Accessible.onToggleAction: if (enabled) flip()
    Accessible.onPressAction: if (enabled) flip()
    property real radius: height / 2               // for the focus ring
    activeFocusOnTab: true          // Tab skips hidden and disabled items by itself; a binding here warns when focus is on it
    function flip() { checked = !checked; toggled(checked) }
    Keys.onPressed: e => {
        if (e.key === Qt.Key_Space || e.key === Qt.Key_Return || e.key === Qt.Key_Enter) { flip(); e.accepted = true }
    }
    implicitWidth: 36
    implicitHeight: 20

    Rectangle {
        anchors.fill: parent
        radius: height / 2
        color: t.checked ? Theme.accent : "transparent"           // off: an outline (3:1), the knob on the left
        border.width: t.checked ? 0 : 1.5
        border.color: Theme.lineInput
        Behavior on color { ColorAnimation { duration: Theme.fast; easing.type: Theme.easing } }
    }
    Rectangle {
        width: 14; height: 14; radius: 7
        y: 3
        x: t.checked ? t.width - width - 3 : 3
        color: t.checked ? Theme.accentText : Theme.sub
        Behavior on x { NumberAnimation { duration: Theme.fast; easing.type: Theme.easing } }
        Behavior on color { ColorAnimation { duration: Theme.fast } }
    }
    MouseArea {
        anchors.fill: parent
        anchors.margins: -4
        cursorShape: Qt.PointingHandCursor
        onClicked: t.flip()
    }
    FocusRing { target: t }
}
