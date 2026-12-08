// SPDX-License-Identifier: MIT
import QtQuick
import QtQuick.Dialogs

// Profile list on the left, editor on the right.
Item {
    id: page
    objectName: "games"
    property int replay: 0
    property bool active: true
    property string selected: ""
    property var draftNew: null          // an unsaved new profile
    readonly property bool dirty: editor.dirty || editor.isNew
    readonly property bool modal: importDlg.open || editor.modal     // a dialog is open: the rail leaves the Tab order
    property alias addMenuOpen: addMenu.open
    signal launched()

    // Both ask first when the editor has unsaved changes.
    function select(id) {
        if (id === selected && !draftNew) return
        editor.guardLeave(() => { draftNew = null; selected = id; editor.loadId(id) })
    }
    function addNew(kind) {
        if (kind === "file") { importFile.open(); return }
        editor.guardLeave(() => { draftNew = app.newProfile(kind); selected = ""; editor.loadMap(draftNew) })
    }

    FileDialog {
        id: importFile
        title: qsTr("Import a profile")
        nameFilters: [qsTr("Open2GPU profiles (*.json)"), qsTr("All files (*)")]
        onAccepted: importDlg.show(selectedFile.toString())
    }

    Connections {
        target: app
        function onSelectRequested(id) { page.select(id) }
    }
    Component.onCompleted: {
        if (startSelect) select(startSelect)
        else if (app.profiles.length > 0) select(app.profiles[0].id)
    }

    // ---------- list ----------
    Item {
        id: listPane
        readonly property bool o2gBox: true
        enabled: !importDlg.open
        width: Math.round((page.width < 900 ? 260 : 320) * Math.min(Theme.textScale, 1.15))   // more room for the editor in small windows
        height: parent.height
        z: addMenu.open ? 6 : 0
        MouseArea { anchors.fill: parent; z: 9; visible: addMenu.open; onClicked: addMenu.open = false }

        Item {
            id: head
            x: Theme.s24; y: Theme.s24
            width: listPane.width - 2 * Theme.s24
            height: Math.max(Theme.control, gamesTitle.height)
            // the title wraps beside the Add button when a language or a wide default font makes it long
            Txt { id: gamesTitle; text: qsTr("Games"); font.pixelSize: Theme.fs20; font.weight: Font.DemiBold; anchors.verticalCenter: parent.verticalCenter
                  width: parent.width - addBtn.width - Theme.s12; wrapMode: Text.Wrap
                  fontSizeMode: Text.HorizontalFit; minimumPixelSize: Theme.fs13 }   // a word too wide for the room: smaller, not broken
            Btn {
                id: addBtn
                text: qsTr("Add")
                anchors.right: parent.right
                onClicked: {
                    addMenu.open = !addMenu.open
                    if (addMenu.open && activeFocus) Qt.callLater(() => menuRep.itemAt(0).forceActiveFocus())   // opened from the keyboard
                }
            }
        }

        // GPU work stopped (GPU_STOP) or GPU1 handed to a virtual machine (GPU1_IN_VM): no game starts
        Rectangle {
            id: gpuBlock
            objectName: "gamesGpuBanner"
            readonly property string st: app.gpuState.state || "ok"
            readonly property bool shown: st === "vm" || st === "stop"
            x: Theme.s16; y: head.y + head.height + Theme.s12
            width: listPane.width - 2 * Theme.s16
            height: shown ? blockCol.height + 2 * Theme.s12 : 0
            visible: height > 0
            clip: true
            radius: Theme.radius
            color: Theme.raised
            border.width: 1; border.color: Theme.amber
            opacity: shown ? 1 : 0
            Behavior on height { NumberAnimation { duration: Theme.mid; easing.type: Theme.easing } }
            Behavior on opacity { NumberAnimation { duration: Theme.mid; easing.type: Theme.easing } }
            Accessible.role: Accessible.AlertMessage
            Accessible.name: blockTitle.text
            Accessible.description: blockText.text
            Column {
                id: blockCol
                x: Theme.s12; y: Theme.s12
                width: parent.width - 2 * Theme.s12
                spacing: Theme.s4
                Txt {
                    id: blockTitle
                    width: parent.width; wrapMode: Text.Wrap
                    text: gpuBlock.st === "vm" ? qsTr("Games are paused: second card in a virtual machine") : qsTr("GPU work stopped")
                    color: Theme.amber; font.pixelSize: Theme.fs12; font.weight: Font.DemiBold
                }
                Txt {
                    id: blockText
                    width: parent.width; wrapMode: Text.Wrap
                    text: gpuBlock.st === "vm" ? qsTr("The second card is marked as used by a virtual machine (the Health check shows the file). Delete the file when the card is back with the NVIDIA driver. Meanwhile Open2GPU reads only the first card.")
                                               : qsTr("A stop file exists after a GPU problem. No game starts until it is deleted (the Health check shows where and why).")
                    color: Theme.sub; font.pixelSize: Theme.fs12
                }
            }
        }

        Flickable {
            id: list
            x: 0; y: head.y + head.height + Theme.s16 + (gpuBlock.visible ? gpuBlock.height + Theme.s12 : 0)
            width: listPane.width
            height: listPane.height - y
            contentHeight: col.height + Theme.s24
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            Column {
                id: col
                width: list.width
                Repeater {
                    model: app.profiles
                    delegate: FadeIn {
                        id: row
                        required property var modelData
                        required property int index
                        order: index; replay: page.replay
                        width: col.width
                        height: Math.max(64, rowCol.height + 28)      // grows when the subtitle wraps
                        readonly property bool sel: page.selected === modelData.id
                        readonly property bool o2gControl: true
                        activeFocusOnTab: true
                        Accessible.role: Accessible.ListItem
                        Accessible.name: modelData.name
                        Accessible.description: rowSub.text + (rowRefused.visible ? ". " + rowRefused.text : "")
                                                + (rowOneGpu.visible ? ". " + rowOneGpu.text : "")
                        Accessible.selected: row.sel
                        Accessible.focusable: true
                        Accessible.onPressAction: page.select(row.modelData.id)
                        Keys.onPressed: e => { if (e.key === Qt.Key_Return || e.key === Qt.Key_Enter || e.key === Qt.Key_Space) { page.select(row.modelData.id); e.accepted = true } }
                        FocusRing { target: row; inset: 6 }
                        Rectangle {
                            x: Theme.s8; width: parent.width - 2 * Theme.s8; height: parent.height - Theme.s4
                            radius: Theme.radiusSmall
                            color: row.sel ? Theme.raised : (rma.containsMouse ? Theme.surface : "transparent")
                            Behavior on color { ColorAnimation { duration: Theme.fast } }
                            Rectangle { visible: row.sel; x: 0; y: 18; width: 3; height: parent.height - 36; radius: 1.5; color: Theme.accent }
                        }
                        MouseArea { id: rma; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: page.select(row.modelData.id) }
                        Column {
                            id: rowCol
                            x: Theme.s24; anchors.verticalCenter: parent.verticalCenter; anchors.verticalCenterOffset: -2
                            width: parent.width - x - 36 - Theme.s24 - Theme.s12
                            spacing: Theme.s4
                            Row {
                                width: parent.width; spacing: 6
                                Txt { id: rowName; text: row.modelData.name; width: Math.min(implicitWidth, parent.width - 12); elide: Text.ElideRight; font.weight: Font.Medium }
                                Rectangle {
                                    visible: row.sel && editor.dirty
                                    width: 6; height: 6; radius: 3; color: Theme.amber
                                    anchors.verticalCenter: rowName.verticalCenter
                                }
                            }
                            Txt {
                                id: rowSub
                                width: parent.width; wrapMode: Text.Wrap
                                font.pixelSize: Theme.fs12; color: Theme.muted
                                text: Theme.kindLabel(row.modelData.kind)
                                      + (row.modelData.enabled ? qsTr(" · split %1").arg(row.modelData.split) : qsTr(" · off"))
                                      + (row.modelData.last_run ? " · " + row.modelData.last_run : "")
                            }
                            Txt {                       // why it never starts: anti-cheat, Steam
                                id: rowRefused
                                objectName: "rowRefused"
                                visible: (row.modelData.refusals || []).length > 0
                                width: parent.width; wrapMode: Text.Wrap
                                font.pixelSize: Theme.fs12; color: Theme.red
                                text: visible ? qsTr("Refused: %1").arg(row.modelData.refusals.map(r => r.short).filter((v, i, a) => a.indexOf(v) === i).join(", ")) : ""
                            }
                            Txt {                       // its title profile refuses two GPUs: it starts on one, no override
                                id: rowOneGpu
                                objectName: "rowOneGpu"
                                readonly property var refused: (row.modelData.title_entries || []).filter(e => e.afr === "refused")
                                visible: refused.length > 0
                                width: parent.width; wrapMode: Text.Wrap
                                font.pixelSize: Theme.fs12; color: Theme.amber
                                text: visible ? qsTr("One GPU only: %1").arg(refused.map(e => e.reason).filter((v, i, a) => a.indexOf(v) === i).join("; ")) : ""
                            }
                            Txt {                       // one-GPU mode (Settings): Open2GPU on does not start
                                objectName: "rowOneMode"
                                visible: app.settings.gpu_mode === "one" && row.modelData.enabled
                                width: parent.width; wrapMode: Text.Wrap
                                font.pixelSize: Theme.fs12; color: Theme.amber
                                text: qsTr("One-GPU mode: turn Open2GPU off to start it")
                            }
                        }
                        Toggle {
                            anchors.right: parent.right; anchors.rightMargin: Theme.s24
                            anchors.verticalCenter: parent.verticalCenter; anchors.verticalCenterOffset: -2
                            checked: row.modelData.enabled
                            label: qsTr("Open2GPU for %1").arg(row.modelData.name)
                            onToggled: on => { app.setEnabled(row.modelData.id, on); if (page.selected === row.modelData.id) editor.setEnabledFromList(on) }
                        }
                    }
                }
            }
        }

        // empty state
        FadeIn {
            visible: app.profiles.length === 0 && page.draftNew === null
            replay: page.replay
            x: Theme.s24; y: head.y + head.height + Theme.s24
            width: listPane.width - 2 * Theme.s24
            height: emptyCol.height
            Column {
                id: emptyCol
                width: parent.width
                spacing: Theme.s8
                Txt { text: qsTr("No games yet"); font.weight: Font.Medium }
                Txt {
                    width: parent.width; wrapMode: Text.Wrap
                    color: Theme.muted; font.pixelSize: Theme.fs12
                    text: qsTr("Add a Windows game that runs through Wine or Proton, a Linux command, or the built-in smoke test, which runs hidden.")
                }
            }
        }

        // add menu
        Rectangle {
            id: addMenu
            property bool open: false
            z: 10
            x: head.x + head.width - width
            y: head.y + head.height + Theme.s4
            width: 220
            height: menuCol.height + 2 * Theme.s4
            radius: Theme.radius
            color: Theme.raised
            border.width: 1; border.color: Theme.lineStrong
            opacity: open ? 1 : 0
            visible: opacity > 0
            Behavior on opacity { NumberAnimation { duration: Theme.fast; easing.type: Theme.easing } }
            transform: Translate { y: addMenu.open ? 0 : -4; Behavior on y { NumberAnimation { duration: Theme.fast; easing.type: Theme.easing } } }
            Column {
                id: menuCol
                y: Theme.s4; width: parent.width
                Repeater {
                    id: menuRep
                    model: [{ k: "wine", t: qsTr("Windows game"), d: qsTr("Wine or Proton") }, { k: "native", t: qsTr("Linux command"), d: qsTr("DXVK-native app") }, { k: "test", t: qsTr("Smoke test"), d: qsTr("d3d11smoke, hidden") }, { k: "file", t: qsTr("From a file…"), d: qsTr("a profile someone exported") }]
                    delegate: Rectangle {
                        id: mi
                        required property var modelData
                        required property int index
                        readonly property bool o2gControl: addMenu.open
                        activeFocusOnTab: addMenu.open
                        Keys.onPressed: e => { if (e.key === Qt.Key_Return || e.key === Qt.Key_Enter || e.key === Qt.Key_Space) { addMenu.open = false; page.addNew(mi.modelData.k); e.accepted = true } }
                        Keys.onEscapePressed: { addMenu.open = false; addBtn.forceActiveFocus() }
                        FocusRing { target: mi; inset: 2 }
                        width: menuCol.width; height: 44
                        color: mma.containsMouse ? Theme.hover : "transparent"
                        Behavior on color { ColorAnimation { duration: Theme.fast } }
                        Column {
                            x: Theme.s12; anchors.verticalCenter: parent.verticalCenter
                            Txt { text: modelData.t }
                            Txt { text: modelData.d; color: Theme.muted; font.pixelSize: Theme.fs12 }
                        }
                        MouseArea { id: mma; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: { addMenu.open = false; page.addNew(modelData.k) } }
                    }
                }
            }
        }
    }

    Rectangle { x: listPane.width; width: 1; height: parent.height; color: Theme.line }

    ProfileEditor {
        id: editor
        objectName: "editor"
        enabled: !importDlg.open
        x: listPane.width + 1
        width: parent.width - x
        height: parent.height
        replay: page.replay
        onSaved: id => { page.draftNew = null; page.selected = id; editor.loadId(id) }
        onDeleted: { page.draftNew = null; page.selected = ""; editor.clear(); if (app.profiles.length) page.select(app.profiles[0].id) }
        onLaunched: page.launched()
    }

    MouseArea {
        anchors.fill: parent
        visible: addMenu.open
        z: 5
        onClicked: addMenu.open = false
    }

    ImportDialog {
        id: importDlg
        anchors.fill: parent
        z: 20
        onImported: id => page.select(id)
    }
}
