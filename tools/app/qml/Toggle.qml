import QtQuick

// On/off switch. The knob slides; the track colour fades.
Item {
    id: t
    property bool checked: false
    signal toggled(bool on)
    implicitWidth: 36
    implicitHeight: 20

    Rectangle {
        anchors.fill: parent
        radius: height / 2
        color: t.checked ? Theme.accent : Theme.lineStrong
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
        onClicked: { t.checked = !t.checked; t.toggled(t.checked) }
    }
}
