import QtQuick

// Small status label with a dot.
Rectangle {
    id: c
    property string text: ""
    property color tint: Theme.muted
    implicitWidth: row.implicitWidth + 2 * Theme.s8
    implicitHeight: 22
    radius: 11
    color: Theme.raised
    border.width: 1
    border.color: Theme.line
    Row {
        id: row
        anchors.centerIn: parent
        spacing: 6
        Rectangle { width: 6; height: 6; radius: 3; color: c.tint; anchors.verticalCenter: parent.verticalCenter }
        Txt { text: c.text; font.pixelSize: Theme.fs12; color: Theme.sub }
    }
}
