// SPDX-License-Identifier: MIT
import QtQuick

// Thin bar 0..100 that eases to new values.
Item {
    id: m
    property real value: 0
    property color tint: Theme.accent
    implicitHeight: 6
    Rectangle { anchors.fill: parent; radius: height / 2; color: Theme.line }
    Rectangle {
        height: parent.height; radius: height / 2
        width: Math.max(0, Math.min(1, m.value / 100)) * m.width
        color: m.tint
        Behavior on width { NumberAnimation { duration: Theme.slow; easing.type: Theme.easing } }
    }
}
