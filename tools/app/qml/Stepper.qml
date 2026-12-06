import QtQuick

// − value +, for small integers.
Rectangle {
    id: st
    property int value: 1
    property int from: 1
    property int to: 9
    signal moved(int value)
    implicitWidth: 104
    implicitHeight: Theme.control
    radius: Theme.radiusSmall
    color: Theme.bg
    border.width: 1
    border.color: Theme.lineStrong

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
                onClicked: {
                    const v = Math.max(st.from, Math.min(st.to, st.value + modelData.d))
                    if (v !== st.value) { st.value = v; st.moved(v) }
                }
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
