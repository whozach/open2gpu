// SPDX-License-Identifier: MIT
import QtQuick

// Flat button: primary (accent), secondary (outlined), danger (red text), quiet (text only).
Rectangle {
    id: b
    property string text: ""
    property string kind: "secondary"
    property bool busy: false
    signal clicked()
    readonly property bool o2gControl: true       // keyboard-reachable control (focus test)
    property string hint: ""                       // read by screen readers after the name
    Accessible.role: Accessible.Button
    Accessible.name: text
    Accessible.description: hint
    Accessible.focusable: true
    Accessible.onPressAction: if (enabled && !busy) clicked()
    activeFocusOnTab: true          // Tab skips hidden and disabled items by itself; a binding here warns when focus is on it
    Keys.onPressed: e => {
        if ((e.key === Qt.Key_Return || e.key === Qt.Key_Enter || e.key === Qt.Key_Space) && b.enabled && !b.busy) {
            b.clicked(); e.accepted = true
        }
    }

    implicitWidth: Math.max(Theme.control * 2, label.implicitWidth + 2 * Theme.s16)
    implicitHeight: Theme.control
    radius: Theme.radiusSmall
    opacity: enabled ? 1 : 0.45
    color: kind === "primary" ? (ma.pressed ? Qt.darker(Theme.accent, 1.15) : ma.containsMouse ? Qt.lighter(Theme.accent, 1.08) : Theme.accent)
         : (ma.pressed ? Theme.hover : ma.containsMouse ? Theme.raised : "transparent")
    border.width: kind === "secondary" || kind === "danger" ? 1 : 0
    border.color: kind === "danger" && ma.containsMouse ? Theme.red : Theme.lineStrong
    Behavior on color { ColorAnimation { duration: Theme.fast; easing.type: Theme.easing } }
    Behavior on border.color { ColorAnimation { duration: Theme.fast; easing.type: Theme.easing } }
    Behavior on opacity { NumberAnimation { duration: Theme.fast } }

    Txt {
        id: label
        anchors.centerIn: parent
        text: b.text
        font.weight: Font.Medium
        color: b.kind === "primary" ? Theme.accentText : (b.kind === "danger" ? Theme.red : Theme.text)
    }
    FocusRing { target: b }
    MouseArea {
        id: ma
        anchors.fill: parent
        hoverEnabled: true
        enabled: b.enabled && !b.busy
        cursorShape: Qt.PointingHandCursor
        onClicked: b.clicked()
    }
}
