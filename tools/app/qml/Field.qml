import QtQuick
import QtQuick.Controls.Basic

// Labelled text input. `mono` for paths and commands.
Column {
    id: f
    property alias text: input.text
    property string label: ""
    property string hint: ""
    property string placeholder: ""
    property bool mono: false
    property bool invalid: false
    signal edited()
    spacing: Theme.s4

    Txt { text: f.label; color: Theme.sub; font.pixelSize: Theme.fs12; visible: f.label !== "" }
    TextField {
        id: input
        width: f.width
        height: Theme.control
        leftPadding: Theme.s12; rightPadding: Theme.s12
        font.family: f.mono ? Theme.mono : Theme.font
        font.pixelSize: f.mono ? Theme.fs12 : Theme.fs13
        color: Theme.text
        placeholderText: f.placeholder
        placeholderTextColor: Theme.muted
        selectionColor: Theme.accent
        selectedTextColor: Theme.accentText
        selectByMouse: true
        onTextEdited: f.edited()
        onTextChanged: if (!activeFocus) cursorPosition = 0     // long paths show their start
        onActiveFocusChanged: if (!activeFocus) cursorPosition = 0
        background: Rectangle {
            radius: Theme.radiusSmall
            color: Theme.bg
            border.width: 1
            border.color: f.invalid ? Theme.red : (input.activeFocus ? Theme.accent : Theme.lineStrong)
            Behavior on border.color { ColorAnimation { duration: Theme.fast; easing.type: Theme.easing } }
        }
    }
    Txt {
        text: f.hint; visible: f.hint !== ""
        width: f.width; wrapMode: Text.Wrap
        color: Theme.muted; font.pixelSize: Theme.fs12
    }
}
