import QtQuick

// Import a profile file: shows what the file holds and what it would run, then saves it only when
// asked. Never starts anything; never replaces a profile without the "Replace" button.
Rectangle {
    id: dlg
    objectName: "importDialog"
    property bool open: false
    property string url: ""
    property var pv: ({ ok: false, errors: [], profile: {}, exists: false, existing_name: "", runs: "" })
    signal imported(string id)

    function show(u) {
        url = u
        pv = app.previewImport(u)
        open = true
    }
    function finish(mode) {
        const r = app.importProfile(url, mode)
        if (r.id) { open = false; imported(r.id) }
        else pv = Object.assign({}, pv, { ok: false, errors: r.errors })
    }
    function fileName() { const s = decodeURIComponent(url).split("/"); return s[s.length - 1] }

    onOpenChanged: if (open) cancelBtn.forceActiveFocus()
    Accessible.role: Accessible.Dialog
    Accessible.name: "Import a profile"
    color: "#99000000"
    opacity: open ? 1 : 0
    visible: opacity > 0
    Behavior on opacity { NumberAnimation { duration: Theme.fast; easing.type: Theme.easing } }
    MouseArea { anchors.fill: parent; onClicked: dlg.open = false }

    // Escape closes this dialog first, even when a dialog behind it listens for Escape too
    Keys.onShortcutOverride: e => { e.accepted = dlg.open && e.key === Qt.Key_Escape }
    Keys.onEscapePressed: dlg.open = false

    Card {
        id: card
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
                width: parent.width; elide: Text.ElideRight
                text: dlg.pv.ok ? "Import " + dlg.pv.profile.name + "?" : "This file cannot be imported"
                font.pixelSize: Theme.fs15; font.weight: Font.DemiBold
            }
            Txt { width: parent.width; elide: Text.ElideMiddle; text: dlg.fileName(); font.family: Theme.mono; font.pixelSize: Theme.fs12; color: Theme.muted }

            // what it holds
            Grid {
                visible: dlg.pv.ok
                width: parent.width
                columns: 2; columnSpacing: Theme.s16; rowSpacing: Theme.s4
                Txt { text: "Kind"; color: Theme.muted; font.pixelSize: Theme.fs12 }
                Txt { text: dlg.pv.ok ? Theme.kindLabel(dlg.pv.profile.kind) : ""; font.pixelSize: Theme.fs12 }
                Txt { text: "Two GPUs"; color: Theme.muted; font.pixelSize: Theme.fs12 }
                Txt { text: dlg.pv.ok ? (dlg.pv.profile.enabled ? "on, split " + dlg.pv.profile.split + ", pacer " + dlg.pv.profile.pacer : "off") : ""; font.pixelSize: Theme.fs12 }
                Txt { text: "Runs"; color: Theme.muted; font.pixelSize: Theme.fs12 }
                Txt {
                    objectName: "importRuns"
                    width: ic.width - 80; wrapMode: Text.Wrap
                    text: dlg.pv.runs; font.family: Theme.mono; font.pixelSize: Theme.fs12
                }
            }
            Txt {
                visible: dlg.pv.ok
                width: parent.width; wrapMode: Text.Wrap; color: Theme.sub; font.pixelSize: Theme.fs12
                text: "Importing only saves the profile. Nothing runs until you press Launch; check the command above first."
            }
            Txt {
                visible: dlg.pv.ok && dlg.pv.exists
                width: parent.width; wrapMode: Text.Wrap; color: Theme.amber; font.pixelSize: Theme.fs12
                text: "A profile named \"" + dlg.pv.existing_name + "\" exists. Keep both, or replace it (its settings are lost)."
            }
            // why not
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
                    text: "and " + ((dlg.pv.errors || []).length - 8) + " more"; color: Theme.muted; font.pixelSize: Theme.fs12
                }
            }
            Row {
                anchors.right: parent.right
                spacing: Theme.s8
                Btn { id: cancelBtn; text: dlg.pv.ok ? "Cancel" : "Close"; kind: "quiet"; onClicked: dlg.open = false }
                Btn { visible: dlg.pv.ok && dlg.pv.exists; text: "Replace"; kind: "danger"; onClicked: dlg.finish("replace") }
                Btn { visible: dlg.pv.ok && dlg.pv.exists; text: "Keep both"; kind: "primary"; onClicked: dlg.finish("copy") }
                Btn { visible: dlg.pv.ok && !dlg.pv.exists; text: "Import"; kind: "primary"; onClicked: dlg.finish("new") }
            }
        }
    }
}
