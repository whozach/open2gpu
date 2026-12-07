// SPDX-License-Identifier: MIT
import QtQuick

// One-line message that slides up, stays 3.5 s, and fades out.
Rectangle {
    id: t
    objectName: "toast"
    property string kind: "info"
    readonly property alias message: label.text
    Accessible.role: Accessible.AlertMessage       // read out when it appears
    Accessible.name: message
    implicitWidth: Math.min(560, label.implicitWidth + 2 * Theme.s16 + 14)
    implicitHeight: 40
    radius: Theme.radius
    color: Theme.raised
    border.width: 1
    border.color: Theme.lineStrong
    opacity: 0
    visible: opacity > 0
    transform: Translate { id: sh; y: 8 }

    function show(text, kind) {
        label.text = text
        t.kind = kind || "info"
        hide.stop()
        anim.restart()
        hide.restart()
    }
    ParallelAnimation {
        id: anim
        NumberAnimation { target: t; property: "opacity"; from: 0; to: 1; duration: Theme.mid; easing.type: Theme.easing }
        NumberAnimation { target: sh; property: "y"; from: 8; to: 0; duration: Theme.mid; easing.type: Theme.easing }
    }
    Timer { id: hide; interval: 3500; onTriggered: out.restart() }
    NumberAnimation { id: out; target: t; property: "opacity"; to: 0; duration: Theme.mid; easing.type: Theme.easing }

    Rectangle {
        x: Theme.s16; anchors.verticalCenter: parent.verticalCenter
        width: 6; height: 6; radius: 3
        color: t.kind === "error" ? Theme.red : Theme.accent
    }
    Txt {
        id: label
        x: Theme.s16 + 14
        anchors.verticalCenter: parent.verticalCenter
        width: t.width - x - Theme.s16
        elide: Text.ElideRight
    }
}
