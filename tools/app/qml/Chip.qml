// SPDX-License-Identifier: MIT
import QtQuick

// Small status label with a dot. With maxWidth set (in a Flow, the Flow's width) a long text wraps instead of
// running out of its parent.
Rectangle {
    id: c
    property string text: ""
    property color tint: Theme.muted
    property real maxWidth: Infinity
    implicitWidth: row.implicitWidth + 2 * Theme.s8
    implicitHeight: Math.max(22, label.height + 6)
    radius: 11
    color: Theme.raised
    border.width: 1
    border.color: Theme.line
    Row {
        id: row
        anchors.centerIn: parent
        spacing: 6
        Rectangle { width: 6; height: 6; radius: 3; color: c.tint; anchors.verticalCenter: parent.verticalCenter }
        Txt {
            id: label
            text: c.text; font.pixelSize: Theme.fs12; color: Theme.sub
            width: Math.min(implicitWidth, c.maxWidth - 2 * Theme.s8 - 12)
            wrapMode: Text.Wrap
        }
    }
}
