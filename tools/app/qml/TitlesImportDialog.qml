// SPDX-License-Identifier: MIT
import QtQuick

// Import title profiles: shows what the file holds (or every reason it is refused), then replaces the app's
// list only on "Replace" / "Import". Never starts anything.
Rectangle {
    id: dlg
    objectName: "titlesImportDialog"
    property bool open: false
    property string url: ""
    property var pv: ({ ok: false, errors: [], count: 0, allowed: 0, refused: 0, untested: 0, current: 0 })

    function show(u) {
        url = u
        pv = app.previewTitles(u)
        open = true
    }
    function finish() {
        const r = app.importTitles(url)
        if (r.ok) open = false
        else pv = Object.assign({}, pv, { ok: false, errors: r.errors })
    }
    function fileName() { const s = decodeURIComponent(url).split("/"); return s[s.length - 1] }

    onOpenChanged: if (open) cancelBtn.forceActiveFocus()
    Accessible.role: Accessible.Dialog
    Accessible.name: qsTr("Import title profiles")
    color: "#99000000"
    opacity: open ? 1 : 0
    visible: opacity > 0
    Behavior on opacity { NumberAnimation { duration: Theme.fast; easing.type: Theme.easing } }
    MouseArea { anchors.fill: parent; onClicked: dlg.open = false }

    Keys.onShortcutOverride: e => { e.accepted = dlg.open && e.key === Qt.Key_Escape }
    Keys.onEscapePressed: dlg.open = false

    Card {
        anchors.centerIn: parent
        width: Math.min(480, parent.width - 2 * Theme.s32)
        height: ic.height + 2 * Theme.s24
        color: Theme.raised
        transform: Translate { y: dlg.open ? 0 : 8; Behavior on y { NumberAnimation { duration: Theme.mid; easing.type: Theme.easing } } }
        MouseArea { anchors.fill: parent }
        Column {
            id: ic
            x: Theme.s24; y: Theme.s24
            width: parent.width - 2 * Theme.s24
            spacing: Theme.s12
            Txt {
                width: parent.width; wrapMode: Text.Wrap
                text: !dlg.pv.ok ? qsTr("This file cannot be imported")
                      : dlg.pv.count === 1 ? qsTr("Import 1 title profile?") : qsTr("Import %1 title profiles?").arg(dlg.pv.count)
                font.pixelSize: Theme.fs15; font.weight: Font.DemiBold
            }
            Txt { width: parent.width; elide: Text.ElideMiddle; text: dlg.fileName(); font.family: Theme.mono; font.pixelSize: Theme.fs12; color: Theme.muted }
            Txt {
                objectName: "titlesImportCounts"
                visible: dlg.pv.ok
                width: parent.width; wrapMode: Text.Wrap; font.pixelSize: Theme.fs12
                text: qsTr("%1 allowed").arg(dlg.pv.allowed) + " · " + qsTr("%1 refused").arg(dlg.pv.refused) + " · " + qsTr("%1 untested").arg(dlg.pv.untested)
            }
            Txt {
                visible: dlg.pv.ok
                width: parent.width; wrapMode: Text.Wrap; color: Theme.sub; font.pixelSize: Theme.fs12
                text: qsTr("Importing only saves the list. Nothing runs. Games it refuses or leaves untested still start, on one GPU.")
            }
            Txt {
                visible: dlg.pv.ok && dlg.pv.current > 0
                width: parent.width; wrapMode: Text.Wrap; color: Theme.amber; font.pixelSize: Theme.fs12
                text: qsTr("It replaces the current list (%1 titles).").arg(dlg.pv.current)
            }
            Column {
                visible: !dlg.pv.ok
                width: parent.width; spacing: Theme.s4
                Repeater {
                    model: (dlg.pv.errors || []).slice(0, 8)
                    delegate: Txt {
                        required property var modelData
                        width: ic.width; wrapMode: Text.Wrap
                        text: "• " + modelData; color: Theme.red; font.pixelSize: Theme.fs12
                    }
                }
                Txt {
                    visible: (dlg.pv.errors || []).length > 8
                    text: qsTr("and %1 more").arg((dlg.pv.errors || []).length - 8); color: Theme.muted; font.pixelSize: Theme.fs12
                }
            }
            Flow {
                width: parent.width
                layoutDirection: Qt.RightToLeft
                spacing: Theme.s8
                Btn {
                    objectName: "titlesImportOk"
                    visible: dlg.pv.ok
                    text: dlg.pv.current > 0 ? qsTr("Replace") : qsTr("Import"); kind: dlg.pv.current > 0 ? "danger" : "primary"
                    onClicked: dlg.finish()
                }
                Btn { id: cancelBtn; text: dlg.pv.ok ? qsTr("Cancel") : qsTr("Close"); kind: "quiet"; onClicked: dlg.open = false }
            }
        }
    }
}
