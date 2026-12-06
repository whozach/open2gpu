import QtQuick

// Keyboard shortcuts (F1 or Ctrl+/). The list comes from o2gapp/shortcuts.py, the same one the docs use.
Rectangle {
    id: help
    objectName: "help"
    property bool open: false
    readonly property var groups: app.shortcuts()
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
                    Txt { text: "Keyboard shortcuts"; font.pixelSize: Theme.fs15; font.weight: Font.DemiBold; anchors.verticalCenter: parent.verticalCenter }
                    Btn {
                        id: helpClose
                        anchors.right: parent.right
                        text: "Close"; kind: "primary"
                        onClicked: help.open = false
                        // Escape closes this list even when a dialog behind it also listens for Escape
                        Keys.onShortcutOverride: e => { e.accepted = help.open && e.key === Qt.Key_Escape }
                        Keys.onEscapePressed: help.open = false
                        KeyNavigation.tab: helpClose
                        KeyNavigation.backtab: helpClose
                    }
                }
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
                    text: "Mouse clicks do not move keyboard focus. The same list is in docs/app-design.md."
                    color: Theme.muted; font.pixelSize: Theme.fs12
                }
            }
        }
    }
}
