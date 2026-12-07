// SPDX-License-Identifier: MIT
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
    property string error: ""            // shown under the field in red; also marks the border
    readonly property real inputY: input.y     // to line up a button with the input, not the error line
    signal edited()
    spacing: Theme.s4

    Txt { text: f.label; color: Theme.sub; font.pixelSize: Theme.fs12; visible: f.label !== "" }
    TextField {
        id: input
        readonly property bool o2gControl: true
        Accessible.role: Accessible.EditableText
        Accessible.name: f.label || f.placeholder
        Accessible.description: f.error !== "" ? f.error : f.hint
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
        FocusRing { target: input; showRing: false }      // scrolls the page to the field; the border shows focus
        background: Rectangle {
            radius: Theme.radiusSmall
            color: Theme.bg
            border.width: 1
            border.color: (f.invalid || f.error !== "") ? Theme.red : (input.activeFocus ? Theme.accent : Theme.lineInput)
            Behavior on border.color { ColorAnimation { duration: Theme.fast; easing.type: Theme.easing } }
        }
    }
    Txt {
        text: f.hint; visible: f.hint !== "" && f.error === ""
        width: f.width; wrapMode: Text.Wrap
        color: Theme.muted; font.pixelSize: Theme.fs12
    }
    Txt {
        text: f.error; visible: f.error !== ""
        width: f.width; wrapMode: Text.Wrap
        color: Theme.red; font.pixelSize: Theme.fs12
    }
}
