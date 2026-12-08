// SPDX-License-Identifier: MIT
import QtQuick

// Help (F1 or Ctrl+/): Save diagnostics, the known limitations (README "Known limits", in short) and the keyboard shortcuts. The list comes from o2gapp/shortcuts.py, the same one the docs use.
Rectangle {
    id: help
    objectName: "help"
    property bool open: false
    readonly property var groups: app.shortcuts()
    property var diag: ({})               // result of the last "Save diagnostics"
    property Item back: null              // focus before the list opened; it gets focus back on close
    onOpenChanged: {
        if (open) {
            back = Window.activeFocusItem
            helpClose.forceActiveFocus()
        } else {
            const b = back
            back = null
            if (b) Qt.callLater(() => { if (b.visible && b.enabled) b.forceActiveFocus() })
        }
    }
    Accessible.role: Accessible.Dialog
    Accessible.name: qsTr("Help")
    color: "#99000000"
    opacity: open ? 1 : 0
    visible: opacity > 0
    Behavior on opacity { NumberAnimation { duration: Theme.fast; easing.type: Theme.easing } }
    MouseArea { anchors.fill: parent; onClicked: help.open = false }

    Card {
        id: card
        anchors.centerIn: parent
        width: Math.min(560, parent.width - 2 * Theme.s32)
        height: Math.min(hc.height + 2 * Theme.s24, parent.height - 2 * Theme.s32)
        color: Theme.raised
        clip: true
        transform: Translate { y: help.open ? 0 : 8; Behavior on y { NumberAnimation { duration: Theme.mid; easing.type: Theme.easing } } }
        MouseArea { anchors.fill: parent }
        Flickable {
            anchors.fill: parent
            contentHeight: hc.height + 2 * Theme.s24
            boundsBehavior: Flickable.StopAtBounds
            Column {
                id: hc
                x: Theme.s24; y: Theme.s24
                width: card.width - 2 * Theme.s24
                spacing: Theme.s16
                Item {
                    width: parent.width; height: Theme.control
                    Txt { text: qsTr("Help"); font.pixelSize: Theme.fs15; font.weight: Font.DemiBold; anchors.verticalCenter: parent.verticalCenter }
                    Btn {
                        id: helpClose
                        anchors.right: parent.right
                        text: qsTr("Close"); kind: "primary"
                        onClicked: help.open = false
                        // Escape closes Help even when a dialog behind it also listens for Escape
                        Keys.onShortcutOverride: e => { e.accepted = help.open && e.key === Qt.Key_Escape }
                        Keys.onEscapePressed: help.open = false
                    }
                }
                // diagnostics bundle for an issue report
                Item {
                    width: parent.width; height: Math.max(diagCol.height, diagBtns.height)
                    Column {
                        id: diagCol
                        width: parent.width - diagBtns.width - Theme.s16
                        spacing: 2
                        Txt { text: qsTr("Reporting a problem?"); font.weight: Font.Medium }
                        Txt {
                            objectName: "diagText"
                            width: parent.width; wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                            color: help.diag.error ? Theme.red : Theme.sub; font.pixelSize: Theme.fs12
                            text: help.diag.ok ? qsTr("Saved. Attach the zip to an issue:\n%1").arg(help.diag.name)
                                  : help.diag.error ? qsTr("Not saved: %1").arg(help.diag.error)
                                  : qsTr("One zip to attach to an issue: versions, settings, health check, the last run's report. Paths, user and host names are removed.")
                        }
                    }
                    Row {
                        id: diagBtns
                        anchors.right: parent.right; anchors.verticalCenter: parent.verticalCenter
                        spacing: Theme.s8
                        Btn { visible: help.diag.ok === true; text: qsTr("Open folder"); kind: "quiet"; onClicked: app.openFolder(help.diag.folder) }
                        Btn { objectName: "saveDiag"; text: qsTr("Save diagnostics"); onClicked: help.diag = app.saveDiagnostics() }
                    }
                }
                Rectangle { width: parent.width; height: 1; color: Theme.line }
                // what Open2GPU cannot do (README "Known limits", in short)
                Column {
                    objectName: "helpLimits"
                    width: parent.width
                    spacing: Theme.s4
                    Txt { text: qsTr("Known limitations"); font.weight: Font.Medium }
                    Repeater {
                        model: [qsTr("Open2GPU is early and experimental. So far it has run only on a test scene and on its own test program, not on a real game. No speed-up is promised."),
                                qsTr("It needs two NVIDIA graphics cards of the same kind. With one card it cannot make anything faster."),
                                qsTr("It alternates frames: one card draws a frame, the other card draws the next. That can raise frames per second. It does not add video memory: each card keeps its own copy of the game's data."),
                                qsTr("The second card's slot matters. A slow slot (for example PCIe Gen4 x4) limits the result."),
                                qsTr("Games limited by the processor, games with very light frames (3 to 4 ms or less) and games that reuse the previous frame (TAA, DLSS, FSR) may gain nothing or look worse.")]
                        delegate: Txt {
                            required property string modelData
                            width: hc.width; wrapMode: Text.Wrap
                            text: "•  " + modelData   // i18n: not text
                            color: Theme.sub; font.pixelSize: Theme.fs12
                        }
                    }
                    Txt {
                        width: parent.width; wrapMode: Text.Wrap
                        text: qsTr("Anti-cheat: do not use Open2GPU with games that have anti-cheat. Anti-cheat systems may treat modified graphics DLLs or extra Vulkan layers as tampering. The game may refuse to start, remove you from a match, or your account may be banned. Open2GPU does not hide from, spoof or bypass anti-cheat.")
                        color: Theme.amber; font.pixelSize: Theme.fs12
                    }
                }
                Rectangle { width: parent.width; height: 1; color: Theme.line }
                Txt { text: qsTr("Keyboard shortcuts"); font.weight: Font.Medium }
                Repeater {
                    model: help.groups
                    delegate: Column {
                        id: grp
                        required property var modelData
                        width: hc.width
                        spacing: Theme.s8
                        SectionTitle { text: grp.modelData.title }
                        Repeater {
                            model: grp.modelData.rows
                            delegate: Row {
                                required property var modelData
                                width: grp.width
                                spacing: Theme.s16
                                Txt {
                                    width: 168; wrapMode: Text.Wrap
                                    text: modelData.keys; font.family: Theme.mono; font.pixelSize: Theme.fs12
                                }
                                Txt {
                                    width: parent.width - 168 - Theme.s16; wrapMode: Text.Wrap
                                    text: modelData.what; color: Theme.sub; font.pixelSize: Theme.fs12
                                }
                            }
                        }
                    }
                }
                Txt {
                    width: parent.width; wrapMode: Text.Wrap
                    text: qsTr("Mouse clicks do not move keyboard focus. The same list is in docs/app-design.md.")
                    color: Theme.muted; font.pixelSize: Theme.fs12
                }
            }
        }
    }
}
