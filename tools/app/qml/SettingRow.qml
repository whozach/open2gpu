// SPDX-License-Identifier: MIT
import QtQuick

// A labelled row: a title and a muted line on the left, one control on the right. When the row is
// narrow the text wraps instead of running under the control.
Item {
    id: r
    property string title: ""
    property string sub: ""
    default property alias control: slot.data
    width: parent ? parent.width : 0
    height: Math.max(Theme.control, textCol.implicitHeight)

    Item {
        id: slot
        anchors.right: parent.right
        anchors.verticalCenter: parent.verticalCenter
        width: childrenRect.width
        height: childrenRect.height
    }
    Column {
        id: textCol
        anchors.verticalCenter: parent.verticalCenter
        width: Math.max(0, r.width - slot.width - Theme.s16)
        Txt { text: r.title; width: parent.width; elide: Text.ElideRight }
        Txt {
            text: r.sub; visible: text !== ""
            width: parent.width; wrapMode: Text.Wrap
            color: Theme.muted; font.pixelSize: Theme.fs12
        }
    }
}
