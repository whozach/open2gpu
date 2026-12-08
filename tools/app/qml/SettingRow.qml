// SPDX-License-Identifier: MIT
import QtQuick

// A labelled row: a title and a muted line on the left, one control on the right. When the row is
// narrow the text wraps instead of running under the control; when too little room is left for the text
// (a wide control, larger text), the control goes under the text.
Item {
    id: r
    property string title: ""
    property string sub: ""
    default property alias control: slot.data
    readonly property bool stacked: r.width - slot.width - Theme.s16 < Math.round(200 * Theme.textScale)
    width: parent ? parent.width : 0
    height: stacked ? textCol.implicitHeight + Theme.s8 + slot.height : Math.max(Theme.control, textCol.implicitHeight, slot.height)

    Item {
        id: slot
        x: r.stacked ? 0 : r.width - width
        y: r.stacked ? textCol.implicitHeight + Theme.s8 : (r.height - height) / 2
        width: childrenRect.width
        height: childrenRect.height
    }
    Column {
        id: textCol
        y: r.stacked ? 0 : (r.height - implicitHeight) / 2
        width: r.stacked ? r.width : Math.max(0, r.width - slot.width - Theme.s16)
        Txt { text: r.title; width: parent.width; elide: Text.ElideRight }
        Txt {
            text: r.sub; visible: text !== ""
            width: parent.width; wrapMode: Text.Wrap
            color: Theme.muted; font.pixelSize: Theme.fs12
        }
    }
}
