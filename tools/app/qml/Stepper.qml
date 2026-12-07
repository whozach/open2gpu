// SPDX-License-Identifier: MIT
import QtQuick

// − value +, for small integers.
Rectangle {
    id: st
    property int value: 1
    property int from: 1
    property int to: 9
    signal moved(int value)
    readonly property bool o2gControl: true
    property string label: ""                      // what it counts, for screen readers
    Accessible.role: Accessible.SpinBox
    Accessible.name: qsTr("%1: %2").arg(label).arg(value)
    Accessible.description: qsTr("%1 to %2").arg(from).arg(to)
    Accessible.focusable: true
    Accessible.onIncreaseAction: bump(1)
    Accessible.onDecreaseAction: bump(-1)
    activeFocusOnTab: true          // Tab skips hidden and disabled items by itself; a binding here warns when focus is on it
    function bump(d) {
        const v = Math.max(from, Math.min(to, value + d))
        if (v !== value) { value = v; moved(v) }
    }
    Keys.onPressed: e => {
        if (e.key === Qt.Key_Left || e.key === Qt.Key_Down || e.key === Qt.Key_Minus) { bump(-1); e.accepted = true }
        else if (e.key === Qt.Key_Right || e.key === Qt.Key_Up || e.key === Qt.Key_Plus) { bump(1); e.accepted = true }
    }
    FocusRing { target: st }
    implicitWidth: 104
    implicitHeight: Theme.control
    radius: Theme.radiusSmall
    color: Theme.bg
    border.width: 1
    border.color: Theme.lineInput

    Repeater {
        model: [{ d: -1, x: 0, t: "−" }, { d: 1, x: 1, t: "+" }]
        delegate: Rectangle {
            required property var modelData
            width: Theme.control; height: st.height
            x: modelData.x ? st.width - width : 0
            color: ma.containsMouse ? Theme.hover : "transparent"
            radius: Theme.radiusSmall
            opacity: (modelData.d < 0 ? st.value > st.from : st.value < st.to) ? 1 : 0.35
            Behavior on color { ColorAnimation { duration: Theme.fast } }
            Txt { anchors.centerIn: parent; text: modelData.t; font.pixelSize: Theme.fs15; color: Theme.sub }
            MouseArea {
                id: ma
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: st.bump(modelData.d)
            }
        }
    }
    Txt {
        anchors.centerIn: parent
        text: st.value
        font.family: Theme.mono
        font.weight: Font.Medium
    }
}
