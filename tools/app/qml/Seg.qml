// SPDX-License-Identifier: MIT
import QtQuick

// Segmented control: options [{value, label}], the highlight slides to the chosen one.
Rectangle {
    id: s
    property var options: []
    property string value: ""
    signal picked(string value)
    readonly property bool o2gControl: true
    property string label: ""                      // what it chooses, for screen readers
    readonly property string valueLabel: idx >= 0 ? options[idx].label : ""
    // read as "<label>: <choice>"; arrow keys change it, like a combo box
    Accessible.role: Accessible.ComboBox
    Accessible.name: label + ": " + valueLabel
    Accessible.description: options.map(o => o.label).join(", ")
    Accessible.focusable: true
    Accessible.onIncreaseAction: step(1)
    Accessible.onDecreaseAction: step(-1)
    activeFocusOnTab: true          // Tab skips hidden and disabled items by itself; a binding here warns when focus is on it
    function step(d) {
        const i = Math.max(0, Math.min(options.length - 1, (idx < 0 ? 0 : idx + d)))
        if (options.length && options[i].value !== value) { value = options[i].value; picked(value) }
    }
    Keys.onPressed: e => {
        if (e.key === Qt.Key_Left || e.key === Qt.Key_Up) { step(-1); e.accepted = true }
        else if (e.key === Qt.Key_Right || e.key === Qt.Key_Down) { step(1); e.accepted = true }
        else if (e.key === Qt.Key_Home && options.length) { step(-options.length); e.accepted = true }
        else if (e.key === Qt.Key_End && options.length) { step(options.length); e.accepted = true }
    }
    FocusRing { target: s }
    implicitHeight: Theme.control
    implicitWidth: row.implicitWidth + 8
    radius: Theme.radiusSmall
    color: Theme.bg
    border.width: 1
    border.color: Theme.lineInput

    property int laid: 0                 // bumped when a segment gets its size
    property int idx: {
        for (let i = 0; i < options.length; i++) if (options[i].value === value) return i
        return -1
    }
    Rectangle {
        visible: s.idx >= 0
        y: 4; height: s.height - 8
        x: { s.laid; const it = s.idx >= 0 ? rep.itemAt(s.idx) : null; return it ? row.x + it.x : 4 }
        width: { s.laid; const it = s.idx >= 0 ? rep.itemAt(s.idx) : null; return it ? it.width : 0 }
        radius: 4
        color: Theme.hover
        Behavior on x { NumberAnimation { duration: Theme.mid; easing.type: Theme.easing } }
        Behavior on width { NumberAnimation { duration: Theme.mid; easing.type: Theme.easing } }
    }
    Row {
        id: row
        x: 4; height: parent.height
        Repeater {
            id: rep
            model: s.options
            delegate: Item {
                required property var modelData
                required property int index
                width: t.implicitWidth + 2 * Math.round(Theme.s12 / Theme.textScale)    // larger text: less padding
                height: row.height
                onWidthChanged: s.laid++
                onXChanged: s.laid++
                Component.onCompleted: s.laid++
                Txt {
                    id: t
                    anchors.centerIn: parent
                    text: modelData.label
                    color: index === s.idx ? Theme.text : Theme.sub
                    font.weight: index === s.idx ? Font.Medium : Font.Normal
                    Behavior on color { ColorAnimation { duration: Theme.fast } }
                }
                MouseArea {
                    anchors.fill: parent
                    cursorShape: Qt.PointingHandCursor
                    onClicked: { s.value = modelData.value; s.picked(modelData.value) }
                }
            }
        }
    }
}
