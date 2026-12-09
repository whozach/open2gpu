// SPDX-License-Identifier: MIT
import QtQuick
import QtQuick.Dialogs

// Editor for one profile. `d` is the working copy; every control writes through set().
Item {
    id: ed
    property int replay: 0
    property var d: null
    property string orig: ""
    property int bump: 0
    signal saved(string id)
    signal deleted()
    signal launched()

    readonly property bool has: d !== null
    readonly property bool isNew: has && !d.id
    readonly property bool dirty: has && JSON.stringify(d) !== orig
    readonly property var errors: has ? app.validateProfile(d) : []
    readonly property var fp: has ? app.fieldProblems(d) : ({})
    property var touched: ({})
    property bool tried: false            // a save or launch was attempted: show every problem
    readonly property int fixCount: Object.keys(fp).filter(k => k !== "settings" && (!isNew || tried || touched[k])).length
    // fields this kind shows; a problem anywhere else is listed in the footer instead
    readonly property var shownKeys: !has ? [] : d.kind === "wine" ? ["name", "exe", "args", "wine", "prefix"]
                                     : d.kind === "native" ? ["name", "command", "args", "workdir"] : ["name"]
    readonly property var otherProblems: Object.keys(fp).filter(k => k !== "settings" && shownKeys.indexOf(k) < 0).map(k => fp[k])
    readonly property var envRows: has ? app.previewEnv(d) : []
    readonly property var refusals: has ? app.refusals(d) : []      // why this game never starts (anti-cheat, Steam)
    readonly property var titles: has ? app.titleFor(d) : []         // its title profile entries (one per graphics API)
    readonly property bool running: has && app.live.run && app.live.run.state === "running" && app.runs.length > 0
                                    && app.runs[0].profile_id === d.id && app.runs[0].state === "running"
    property var launchErrors: []
    property var pending: null            // what to do after the unsaved-changes prompt
    property bool dryOpen: false
    property string dryTab: "command"
    readonly property var dr: dryOpen && has ? app.dryRun(d) : null
    readonly property bool modal: leaveDlg.open || confirmDel.open || dryOpen
    onDryOpenChanged: if (dryOpen) dryClose.forceActiveFocus()

    Shortcut {
        sequence: "Escape"; enabled: ed.modal && ed.enabled
        onActivated: { if (leaveDlg.open) ed.finishLeave("keep"); else if (confirmDel.open) confirmDel.open = false; else ed.dryOpen = false }
    }
    Shortcut {
        sequence: "Ctrl+S"; enabled: ed.visible && ed.enabled && ed.has && !ed.modal && (ed.dirty || ed.isNew)
        onActivated: { ed.tried = true; const r = ed.save(); ed.launchErrors = r.errors }
    }

    // Inline problem for one field: saved profiles show all, a new one only after the field was used.
    function err(k) {
        if (!has || !fp[k]) return ""
        return (!isNew || tried || touched[k]) ? fp[k] : ""
    }
    function touch(k) { if (!touched[k]) { const t = Object.assign({}, touched); t[k] = true; touched = t } }
    // Run `action` now, or after the user decides what happens to unsaved changes.
    function guardLeave(action) {
        if (!dirty) { action(); return }
        pending = action
        leaveDlg.open = true
    }
    function finishLeave(choice) {
        leaveDlg.open = false
        const a = pending; pending = null
        if (choice === "keep" || !a) return
        if (choice === "save") {
            tried = true
            const r = save()
            if (!r.ok) { launchErrors = r.errors; return }
        }
        a()
    }

    function strip(p) {
        const o = Object.assign({}, p); delete o.last_run; delete o.last_ok; delete o.refusals; delete o.title_entries; return o
    }
    function loadMap(p) { d = strip(p); orig = p.id ? JSON.stringify(d) : ""; launchErrors = []; touched = ({}); tried = false; dryOpen = false; bump++ }
    function loadId(id) {
        const p = app.profiles.find(x => x.id === id)
        if (p) loadMap(p)
    }
    function clear() { d = null; orig = "" }
    function set(k, v) { const o = Object.assign({}, d); o[k] = v; d = o; touch(k) }
    function setEnabledFromList(on) {
        set("enabled", on)
        const o = JSON.parse(orig || "{}"); o.enabled = on; orig = JSON.stringify(o)
    }
    function save() {
        const r = app.saveProfile(d)
        if (r.ok) saved(r.id)
        return r
    }
    function launch() {
        tried = true
        let id = d.id
        if (dirty || isNew) {
            const r = save()
            if (!r.ok) { launchErrors = r.errors; return }
            id = r.id
        }
        const res = app.launch(id)
        launchErrors = res.errors
        if (res.ok) launched()
    }
    function localPath(u) { return decodeURIComponent(u.toString().replace(/^file:\/\//, "")) }
    function splitPart(i) { const p = (d && d.split || "2:3").split(":"); return parseInt(p[i]) || 1 }

    FileDialog {
        id: exeDialog
        title: qsTr("Choose the game's .exe")
        nameFilters: [qsTr("Windows programs (*.exe)"), qsTr("All files (*)")]
        onAccepted: ed.set("exe", ed.localPath(selectedFile))
    }
    FileDialog {
        id: wineDialog
        title: qsTr("Choose a Wine binary")
        onAccepted: ed.set("wine", ed.localPath(selectedFile))
    }
    FileDialog {
        id: exportDialog
        title: qsTr("Export the profile")
        fileMode: FileDialog.SaveFile
        nameFilters: [qsTr("Open2GPU profiles (*.json)")]
        onAccepted: app.exportProfile(ed.d.id, selectedFile.toString())
    }
    FolderDialog {
        id: dirDialog
        property string key: "workdir"
        onAccepted: ed.set(key, ed.localPath(selectedFolder))
    }

    Txt {
        visible: !ed.has
        anchors.centerIn: parent
        text: qsTr("Select a game, or add one.")
        color: Theme.muted
    }

    Flickable {
        id: flick
        visible: ed.has
        enabled: !ed.modal                     // keeps Tab inside an open dialog
        width: parent.width
        height: parent.height - footer.height
        contentHeight: body.height + 2 * Theme.s24
        clip: true
        boundsBehavior: Flickable.StopAtBounds

        Column {
            id: body
            x: Theme.s32; y: Theme.s24
            width: Math.min(720, flick.width - 2 * Theme.s32)
            spacing: Theme.s24

            // ---------- header ----------
            FadeIn {
                order: 0; replay: ed.replay + ed.bump
                width: body.width; height: headRow.height
                Item {
                    id: headRow
                    width: parent.width; height: Math.max(56, nameCol.height)
                    Column {
                        id: nameCol
                        width: parent.width - onBox.width - Theme.s24
                        spacing: Theme.s4
                        Txt { text: ed.isNew ? qsTr("New profile") : qsTr("Profile"); color: Theme.muted; font.pixelSize: Theme.fs12 }
                        Field {
                            id: nameField
                            width: parent.width
                            text: ed.has ? ed.d.name : ""
                            placeholder: qsTr("Game name")
                            error: ed.err("name")
                            onEdited: ed.set("name", text)
                        }
                    }
                    Row {
                        id: onBox
                        anchors.right: parent.right
                        y: nameField.y + nameField.inputY + (Theme.control - height) / 2     // level with the name input
                        spacing: Theme.s12
                        Txt { text: ed.has && ed.d.enabled ? qsTr("Open2GPU on") : qsTr("Open2GPU off"); color: ed.has && ed.d.enabled ? Theme.text : Theme.sub; anchors.verticalCenter: parent.verticalCenter }
                        Toggle { label: qsTr("Open2GPU for this game"); checked: ed.has && ed.d.enabled; onToggled: on => ed.set("enabled", on); anchors.verticalCenter: parent.verticalCenter }
                    }
                }
            }

            // ---------- why this game is refused ----------
            FadeIn {
                order: 0; replay: ed.replay + ed.bump
                visible: ed.refusals.length > 0
                width: body.width; height: visible ? refCard.height : 0
                Card {
                    id: refCard
                    objectName: "refusalCard"
                    width: parent.width
                    height: refCol.height + 2 * Theme.s16
                    border.color: Theme.red
                    Column {
                        id: refCol
                        x: Theme.s16; y: Theme.s16
                        width: parent.width - 2 * Theme.s16
                        spacing: Theme.s8
                        Txt {
                            width: parent.width; wrapMode: Text.Wrap
                            text: qsTr("Open2GPU will not start this game"); color: Theme.red; font.weight: Font.DemiBold
                        }
                        Repeater {
                            model: ed.refusals
                            delegate: Column {
                                required property var modelData
                                width: refCol.width
                                spacing: Theme.s4
                                Txt { width: parent.width; wrapMode: Text.Wrap; text: modelData.text }
                                Txt {
                                    visible: !!modelData.warning
                                    objectName: "anticheatWarning"
                                    width: parent.width; wrapMode: Text.Wrap
                                    text: modelData.warning; color: Theme.sub; font.pixelSize: Theme.fs12
                                }
                            }
                        }
                    }
                }
            }

            // ---------- launch ----------
            FadeIn {
                order: 1; replay: ed.replay + ed.bump
                width: body.width; height: launchCard.height
                Card {
                    id: launchCard
                    width: parent.width
                    height: launchCol.height + 2 * Theme.s16
                    Column {
                        id: launchCol
                        x: Theme.s16; y: Theme.s16
                        width: parent.width - 2 * Theme.s16
                        spacing: Theme.s16
                        Flow {                      // the kind choice goes under the title when both do not fit in one line
                            width: parent.width
                            spacing: Theme.s16
                            SectionTitle { text: qsTr("Launch"); width: 120; height: Theme.control; verticalAlignment: Text.AlignVCenter; wrapMode: Text.Wrap }
                            Seg {
                                label: qsTr("Launch kind")
                                options: [{ value: "wine", label: qsTr("Windows") }, { value: "native", label: qsTr("Linux") }, { value: "test", label: qsTr("Smoke test") }]
                                value: ed.has ? ed.d.kind : "wine"
                                onPicked: v => { ed.set("kind", v); if (v === "test") ed.set("hidden", true) }
                            }
                        }
                        Repeater {                  // what the render build's title profiles say about this game
                            model: ed.titles
                            delegate: Row {
                                id: tRow
                                required property var modelData
                                required property int index
                                width: launchCol.width; spacing: Theme.s8
                                Rectangle { y: 5; width: 8; height: 8; radius: 4; color: Theme.titleTint(tRow.modelData.afr) }
                                Column {
                                    width: parent.width - 16; spacing: 2
                                    Txt {
                                        width: parent.width; wrapMode: Text.Wrap; font.pixelSize: Theme.fs12
                                        color: tRow.modelData.afr === "refused" ? Theme.amber : Theme.sub
                                        text: qsTr("Title profile %1: %2").arg(tRow.modelData.name).arg(Theme.titleWord(tRow.modelData.afr))
                                              + (tRow.modelData.afr === "refused" ? ". " + tRow.modelData.reason : "")
                                    }
                                    Txt {
                                        width: parent.width; wrapMode: Text.Wrap; font.pixelSize: Theme.fs12; color: Theme.muted
                                        text: (tRow.modelData.afr === "allowed" ? qsTr("With Open2GPU on, the render build may split it across both GPUs.")
                                               : qsTr("It starts on one GPU, even with Open2GPU on. There is no override."))
                                              + " " + Theme.titleDetails(tRow.modelData)
                                    }
                                }
                            }
                        }
                        // wine
                        Column {
                            visible: ed.has && ed.d.kind === "wine"
                            width: parent.width; spacing: Theme.s12
                            Row {
                                width: parent.width; spacing: Theme.s8
                                Field {
                                    id: exeField
                                    width: parent.width - browse1.width - Theme.s8
                                    error: ed.err("exe")
                                    label: qsTr("Game .exe"); mono: true
                                    placeholder: qsTr("/path/to/Game/Game.exe")
                                    text: ed.has ? ed.d.exe : ""
                                    onEdited: ed.set("exe", text)
                                }
                                Btn { id: browse1; text: qsTr("Browse"); y: exeField.inputY; onClicked: exeDialog.open() }
                            }
                            Field { width: parent.width; label: qsTr("Arguments"); mono: true; placeholder: qsTr("optional"); error: ed.err("args"); text: ed.has ? ed.d.args : ""; onEdited: ed.set("args", text) }
                            Row {
                                width: parent.width; spacing: Theme.s12
                                Field {
                                    width: (parent.width - Theme.s12) / 2
                                    label: qsTr("Wine binary"); mono: true
                                    error: ed.err("wine")
                                    placeholder: app.settings.wine ? qsTr("Settings: %1").arg(app.settings.wine.split("/").slice(-4).join("/")) : qsTr("set in Settings")
                                    text: ed.has ? ed.d.wine : ""
                                    onEdited: ed.set("wine", text)
                                }
                                Field {
                                    width: (parent.width - Theme.s12) / 2
                                    label: qsTr("Wine prefix"); mono: true
                                    error: ed.err("prefix")
                                    placeholder: qsTr("made by the app")
                                    text: ed.has ? ed.d.prefix : ""
                                    onEdited: ed.set("prefix", text)
                                }
                            }
                        }
                        // native
                        Column {
                            visible: ed.has && ed.d.kind === "native"
                            width: parent.width; spacing: Theme.s12
                            Field { width: parent.width; label: qsTr("Command"); mono: true; placeholder: qsTr("./game --flag"); error: ed.err("command"); text: ed.has ? ed.d.command : ""; onEdited: ed.set("command", text) }
                            Field { width: parent.width; label: qsTr("Arguments"); mono: true; placeholder: qsTr("optional"); error: ed.err("args"); text: ed.has ? ed.d.args : ""; onEdited: ed.set("args", text) }
                            Field { width: parent.width; label: qsTr("Working folder"); mono: true; placeholder: qsTr("home folder"); error: ed.err("workdir"); text: ed.has ? ed.d.workdir : ""; onEdited: ed.set("workdir", text) }
                        }
                        // test
                        Column {
                            visible: ed.has && ed.d.kind === "test"
                            width: parent.width; spacing: Theme.s12
                            Txt {
                                width: parent.width; wrapMode: Text.Wrap; color: Theme.sub; font.pixelSize: Theme.fs12
                                text: qsTr("Renders d3d11smoke through the DXVK build inside a headless gamescope. Nothing shows on any screen; the frame cap keeps the GPUs nearly idle.")
                            }
                            Row {
                                spacing: Theme.s24
                                Column { spacing: Theme.s4
                                    Txt { text: qsTr("Frames"); color: Theme.sub; font.pixelSize: Theme.fs12 }
                                    Seg { label: qsTr("Test frames"); options: [{ value: "300", label: "300" }, { value: "600", label: "600" }, { value: "1800", label: "1800" }]; value: ed.has ? String(ed.d.test_frames) : "600"; onPicked: v => ed.set("test_frames", parseInt(v)) }
                                }
                                Column { spacing: Theme.s4
                                    Txt { text: qsTr("Frame cap"); color: Theme.sub; font.pixelSize: Theme.fs12 }
                                    Seg { label: qsTr("Test frame cap"); options: [{ value: "30", label: "30" }, { value: "60", label: "60" }, { value: "144", label: "144" }]; value: ed.has ? String(ed.d.test_fps) : "60"; onPicked: v => ed.set("test_fps", parseInt(v)) }
                                }
                            }
                        }
                        Row {
                            width: parent.width; spacing: Theme.s12
                            Toggle {
                                label: qsTr("Run hidden")
                                checked: ed.has && (ed.d.hidden || ed.d.kind === "test")
                                enabled: ed.has && ed.d.kind !== "test"
                                opacity: enabled ? 1 : 0.5
                                onToggled: on => ed.set("hidden", on)
                                anchors.verticalCenter: parent.verticalCenter
                            }
                            Txt { text: qsTr("Run hidden"); anchors.verticalCenter: parent.verticalCenter }
                            Txt { text: qsTr("headless gamescope, no window on any screen"); color: Theme.muted; font.pixelSize: Theme.fs12; anchors.verticalCenter: parent.verticalCenter
                                  width: parent.width - x; wrapMode: Text.Wrap }
                        }
                        // a blocker that is fixed on the Settings page, not in this profile
                        Row {
                            visible: ed.err("settings") !== ""
                            width: parent.width; spacing: Theme.s12
                            Txt {
                                width: parent.width - toSettings.width - Theme.s12
                                anchors.verticalCenter: parent.verticalCenter
                                wrapMode: Text.Wrap; color: Theme.red; font.pixelSize: Theme.fs12
                                text: ed.err("settings")
                            }
                            Btn { id: toSettings; text: qsTr("Open Settings"); kind: "quiet"; onClicked: app.showPage("settings") }
                        }
                    }
                }
            }

            // ---------- rendering ----------
            FadeIn {
                order: 2; replay: ed.replay + ed.bump
                width: body.width; height: rCard.height
                Card {
                    id: rCard
                    width: parent.width
                    height: rCol.height + 2 * Theme.s16
                    opacity: ed.has && ed.d.enabled ? 1 : 0.5
                    Behavior on opacity { NumberAnimation { duration: Theme.mid; easing.type: Theme.easing } }
                    Column {
                        id: rCol
                        x: Theme.s16; y: Theme.s16
                        width: parent.width - 2 * Theme.s16
                        spacing: Theme.s16
                        SectionTitle { width: parent.width; wrapMode: Text.Wrap
                                       text: ed.has && ed.d.enabled ? qsTr("Two-GPU rendering") : qsTr("Two-GPU rendering · off for this game") }

                        // split
                        SettingRow {
                            title: qsTr("Split ratio"); sub: qsTr("Frames per round, GPU0 : GPU1")
                            Row {
                                spacing: Theme.s8
                                Stepper { label: qsTr("Split, GPU0 frames"); from: 1; to: 9; value: ed.splitPart(0); onMoved: v => ed.set("split", v + ":" + ed.splitPart(1)) }
                                Txt { text: ":"; anchors.verticalCenter: parent.verticalCenter; color: Theme.muted }
                                Stepper { label: qsTr("Split, GPU1 frames"); from: 1; to: 9; value: ed.splitPart(1); onMoved: v => ed.set("split", ed.splitPart(0) + ":" + v) }
                            }
                        }
                        // split bar
                        Item {
                            width: parent.width; height: 8
                            readonly property real f0: ed.splitPart(0) / (ed.splitPart(0) + ed.splitPart(1))
                            Rectangle { width: parent.width * parent.f0 - 2; height: 8; radius: 4; color: Theme.gpu0
                                Behavior on width { NumberAnimation { duration: Theme.mid; easing.type: Theme.easing } } }
                            Rectangle { x: parent.width * parent.f0 + 2; width: parent.width - x; height: 8; radius: 4; color: Theme.gpu1
                                Behavior on x { NumberAnimation { duration: Theme.mid; easing.type: Theme.easing } } }
                        }
                        Row {
                            width: parent.width; spacing: Theme.s12
                            Toggle { label: qsTr("Auto split"); checked: ed.has && ed.d.split_auto; onToggled: on => ed.set("split_auto", on); anchors.verticalCenter: parent.verticalCenter }
                            Txt { text: qsTr("Auto split"); anchors.verticalCenter: parent.verticalCenter }
                            Txt { text: qsTr("opt-in · saved, not sent: the render build has no auto split yet, so the fixed ratio runs"); color: Theme.muted; font.pixelSize: Theme.fs12; anchors.verticalCenter: parent.verticalCenter
                                  width: parent.width - x; wrapMode: Text.Wrap }
                        }
                        Rectangle { width: parent.width; height: 1; color: Theme.line }
                        SettingRow {
                            title: qsTr("Pacer"); sub: ed.has ? app.pacerStatus(ed.d) : ""
                            Seg {
                                label: qsTr("Pacer")
                                options: app.pacerOptions()
                                value: ed.has ? ed.d.pacer : "tick"
                                onPicked: v => ed.set("pacer", v)
                            }
                        }
                        SettingRow {
                            visible: ed.has && ed.d.pacer === "tick" && app.pacerSent()
                            title: qsTr("Tick rate"); sub: qsTr("Auto: the test's frame cap, else the display's refresh rate")
                            Seg {
                                label: qsTr("Tick rate")
                                options: app.pacerRates()
                                value: ed.has ? String(ed.d.pacer_hz) : "0"
                                onPicked: v => ed.set("pacer_hz", parseInt(v))
                            }
                        }
                        Txt {
                            id: pacerNote
                            readonly property string note: ed.has ? app.pacerNote(ed.d.pacer) : ""
                            width: parent.width
                            visible: note !== ""
                            opacity: visible ? 1 : 0
                            Behavior on opacity { NumberAnimation { duration: Theme.mid; easing.type: Theme.easing } }
                            wrapMode: Text.WordWrap
                            text: note
                            color: Theme.amber; font.pixelSize: Theme.fs12
                        }
                        SettingRow {
                            title: qsTr("Frames in flight"); sub: qsTr("DXVK frame latency (dxgi.maxFrameLatency), 1 to 4")
                            Stepper { label: qsTr("Frames in flight"); from: 1; to: 4; value: ed.has ? ed.d.frames_in_flight : 2; onMoved: v => ed.set("frames_in_flight", v) }
                        }
                        SettingRow {
                            title: qsTr("Frame copy"); sub: qsTr("How GPU1's frames reach GPU0")
                            Seg { label: qsTr("Frame copy"); options: [{ value: "link", label: qsTr("Link") }, { value: "staging", label: qsTr("Staging") }]; value: ed.has ? ed.d.cross : "link"; onPicked: v => ed.set("cross", v) }
                        }
                    }
                }
            }

            // ---------- environment ----------
            FadeIn {
                order: 3; replay: ed.replay + ed.bump
                width: body.width; height: envCard.height
                Card {
                    id: envCard
                    width: parent.width
                    height: envCol.height + 2 * Theme.s16
                    Column {
                        id: envCol
                        x: Theme.s16; y: Theme.s16
                        width: parent.width - 2 * Theme.s16
                        spacing: Theme.s8
                        SectionTitle { text: qsTr("What a launch sets") }
                        Txt { visible: ed.envRows.length === 0; width: parent.width; wrapMode: Text.Wrap; text: qsTr("Nothing: Open2GPU is off and the game starts as usual."); color: Theme.muted; font.pixelSize: Theme.fs12 }
                        Repeater {
                            model: ed.envRows
                            delegate: Row {
                                required property var modelData
                                width: envCol.width
                                spacing: Theme.s12
                                Txt { width: 190; text: modelData.k; font.family: Theme.mono; font.pixelSize: Theme.fs12; color: modelData.reserved ? Theme.muted : Theme.sub; elide: Text.ElideRight }
                                Txt { width: parent.width - 190 - Theme.s12; text: modelData.reserved ? qsTr("%1   (reserved)").arg(modelData.v) : modelData.v; font.family: Theme.mono; font.pixelSize: Theme.fs12; color: modelData.reserved ? Theme.muted : Theme.text; elide: Text.ElideMiddle }
                            }
                        }
                    }
                }
            }
        }
    }

    // ---------- footer ----------
    Rectangle {
        id: footer
        visible: ed.has
        enabled: !ed.modal
        anchors.bottom: parent.bottom
        width: parent.width
        // the left and right buttons on two rows when one row would run them into each other (long labels)
        readonly property bool stacked: footLeft.x + footLeft.width + Theme.s16 > footRight.x0
        // buttons grow with larger text (Theme.control), so the bar does too: the form above ends where it starts
        height: Theme.control + 2 * Theme.s16 + (stacked ? Theme.control + Theme.s8 : 0) + (msg.visible ? msg.height + Theme.s8 : 0)
        color: Theme.bg
        Behavior on height { NumberAnimation { duration: Theme.fast; easing.type: Theme.easing } }
        Rectangle { width: parent.width; height: 1; color: Theme.line }
        Txt {
            id: msg
            x: Theme.s32; y: Theme.s12
            width: body.width
            wrapMode: Text.Wrap
            font.pixelSize: Theme.fs12
            readonly property var lines: ed.launchErrors.length ? ed.launchErrors : ((ed.dirty || ed.tried) ? ed.otherProblems : [])
            visible: lines.length > 0
            color: Theme.red
            text: lines.join("\n")
        }
        Row {
            id: footLeft
            x: Theme.s32
            height: Theme.control
            anchors.bottom: parent.bottom; anchors.bottomMargin: Theme.s16 + (footer.stacked ? Theme.control + Theme.s8 : 0)
            spacing: Theme.s8
            Btn { text: qsTr("Delete"); kind: "danger"; visible: !ed.isNew; onClicked: confirmDel.open = true }
            Btn {
                text: qsTr("Export"); kind: "quiet"
                visible: ed.has && !ed.isNew && !ed.dirty          // exports the saved profile
                onClicked: { exportDialog.selectedFile = app.exportSuggestion(ed.d.id); exportDialog.open() }
            }
            Row {
                visible: ed.dirty || ed.isNew
                anchors.verticalCenter: parent.verticalCenter
                leftPadding: Theme.s8; spacing: 6
                Rectangle { width: 6; height: 6; radius: 3; color: Theme.amber; anchors.verticalCenter: parent.verticalCenter }
                Txt { text: ed.isNew ? qsTr("Not saved yet") : qsTr("Unsaved changes"); color: Theme.amber; font.pixelSize: Theme.fs12 }
            }
            Txt {
                visible: ed.fixCount > 0
                anchors.verticalCenter: parent.verticalCenter
                leftPadding: Theme.s8
                text: ed.fixCount === 1 ? qsTr("1 field to fix") : qsTr("%1 fields to fix").arg(ed.fixCount)
                color: Theme.red; font.pixelSize: Theme.fs12
            }
        }
        Row {
            id: footRight
            readonly property real x0: body.x + body.width - width
            x: x0                                          // right edge of the form column
            anchors.bottom: parent.bottom; anchors.bottomMargin: Theme.s16
            spacing: Theme.s8
            Btn { text: qsTr("Revert"); kind: "quiet"; visible: ed.dirty && !ed.isNew; onClicked: ed.loadId(ed.d.id) }
            Btn { text: qsTr("Dry run"); kind: "quiet"; onClicked: ed.dryOpen = true }
            Btn { text: qsTr("Save"); enabled: ed.dirty || ed.isNew; onClicked: { ed.tried = true; const r = ed.save(); ed.launchErrors = r.errors } }
            Btn {
                kind: "primary"
                text: ed.has && ed.d.kind === "test" ? qsTr("Run test") : (ed.has && ed.d.hidden ? qsTr("Launch hidden") : qsTr("Launch"))
                enabled: ed.errors.length === 0
                onClicked: ed.launch()
            }
        }
    }

    // delete confirmation
    Rectangle {
        id: confirmDel
        property bool open: false
        Accessible.role: Accessible.Dialog
        Accessible.name: qsTr("Delete this profile?")
        onOpenChanged: if (open) delCancel.forceActiveFocus()
        anchors.fill: parent
        color: "#99000000"
        opacity: open ? 1 : 0
        visible: opacity > 0
        Behavior on opacity { NumberAnimation { duration: Theme.fast; easing.type: Theme.easing } }
        MouseArea { anchors.fill: parent; onClicked: confirmDel.open = false }
        Card {
            anchors.centerIn: parent
            width: 380; height: dc.height + 2 * Theme.s24
            color: Theme.raised
            MouseArea { anchors.fill: parent }
            Column {
                id: dc
                x: Theme.s24; y: Theme.s24
                width: parent.width - 2 * Theme.s24
                spacing: Theme.s16
                Txt { text: qsTr("Delete %1?").arg(ed.has ? ed.d.name : ""); font.pixelSize: Theme.fs15; font.weight: Font.DemiBold; width: parent.width; elide: Text.ElideRight }
                Txt { width: parent.width; wrapMode: Text.Wrap; color: Theme.sub; text: qsTr("This removes the profile file only. The game, its Wine prefix and past runs stay.") }
                Row {
                    anchors.right: parent.right
                    spacing: Theme.s8
                    Btn { id: delCancel; text: qsTr("Cancel"); kind: "quiet"; onClicked: confirmDel.open = false }
                    Btn { text: qsTr("Delete"); kind: "danger"; onClicked: { confirmDel.open = false; if (app.deleteProfile(ed.d.id)) ed.deleted() } }
                }
            }
        }
    }

    // ---------- unsaved changes prompt ----------
    Rectangle {
        id: leaveDlg
        property bool open: false
        Accessible.role: Accessible.Dialog
        Accessible.name: qsTr("Unsaved changes")
        onOpenChanged: if (open) leaveKeep.forceActiveFocus()
        anchors.fill: parent
        color: "#99000000"
        opacity: open ? 1 : 0
        visible: opacity > 0
        Behavior on opacity { NumberAnimation { duration: Theme.fast; easing.type: Theme.easing } }
        MouseArea { anchors.fill: parent; onClicked: ed.finishLeave("keep") }
        Card {
            anchors.centerIn: parent
            width: 420; height: lc.height + 2 * Theme.s24
            color: Theme.raised
            transform: Translate { y: leaveDlg.open ? 0 : 8; Behavior on y { NumberAnimation { duration: Theme.mid; easing.type: Theme.easing } } }
            MouseArea { anchors.fill: parent }
            Column {
                id: lc
                x: Theme.s24; y: Theme.s24
                width: parent.width - 2 * Theme.s24
                spacing: Theme.s16
                Txt {
                    width: parent.width; elide: Text.ElideRight
                    text: ed.isNew ? qsTr("This profile is not saved") : qsTr("Unsaved changes to %1").arg(ed.has ? ed.d.name : "")
                    font.pixelSize: Theme.fs15; font.weight: Font.DemiBold
                }
                Txt { width: parent.width; wrapMode: Text.Wrap; color: Theme.sub; text: qsTr("Save them before you leave this profile, or discard them.") }
                Row {
                    anchors.right: parent.right
                    spacing: Theme.s8
                    Btn { id: leaveKeep; text: qsTr("Keep editing"); kind: "quiet"; onClicked: ed.finishLeave("keep") }
                    Btn { text: qsTr("Discard"); kind: "danger"; onClicked: ed.finishLeave("discard") }
                    Btn { text: qsTr("Save"); kind: "primary"; enabled: ed.errors.length === 0; onClicked: ed.finishLeave("save") }
                }
            }
        }
    }

    // ---------- dry run ----------
    Rectangle {
        id: dryDlg
        Accessible.role: Accessible.Dialog
        Accessible.name: qsTr("Dry run")
        anchors.fill: parent
        color: "#99000000"
        opacity: ed.dryOpen ? 1 : 0
        visible: opacity > 0
        Behavior on opacity { NumberAnimation { duration: Theme.fast; easing.type: Theme.easing } }
        MouseArea { anchors.fill: parent; onClicked: ed.dryOpen = false }
        Card {
            id: dryCard
            anchors.centerIn: parent
            width: Math.min(880, parent.width - 2 * Theme.s32)
            height: parent.height - 2 * Theme.s32
            color: Theme.raised
            transform: Translate { y: ed.dryOpen ? 0 : 8; Behavior on y { NumberAnimation { duration: Theme.mid; easing.type: Theme.easing } } }
            MouseArea { anchors.fill: parent }
            readonly property var r: ed.dr || ({ ok: false, errors: [], command: "", run_sh: "", game_sh: "", env: [], removed: [], files: [], text: "" })
            readonly property string body: {
                const r = dryCard.r
                if (ed.dryTab === "command") return r.command
                if (ed.dryTab === "run") return r.run_sh
                if (ed.dryTab === "game") return r.game_sh
                let t = r.env.map(e => e.k + "=" + e.v).join("\n") || qsTr("(no variables)")
                if (r.removed.length) t += "\n\n" + qsTr("# removed from the inherited environment") + "\n" + r.removed.join("\n")
                return t
            }
            Column {
                id: dTop
                x: Theme.s24; y: Theme.s24
                width: parent.width - 2 * Theme.s24
                spacing: Theme.s12
                Item {
                    width: parent.width; height: Theme.control
                    Column {
                        anchors.verticalCenter: parent.verticalCenter
                        Txt { text: qsTr("Dry run"); font.pixelSize: Theme.fs15; font.weight: Font.DemiBold }
                        Txt { text: ed.dirty || ed.isNew ? qsTr("%1 · with unsaved changes").arg(ed.has ? ed.d.name : "") : (ed.has ? ed.d.name : ""); color: Theme.muted; font.pixelSize: Theme.fs12 }
                    }
                    Chip {
                        anchors.right: parent.right; anchors.verticalCenter: parent.verticalCenter
                        text: dryCard.r.ok ? qsTr("Launch would start") : qsTr("Launch would be refused now")
                        tint: dryCard.r.ok ? Theme.green : Theme.red
                    }
                }
                Txt {
                    width: parent.width; wrapMode: Text.Wrap; color: Theme.sub; font.pixelSize: Theme.fs12
                    text: qsTr("Nothing starts and nothing is written. This is exactly what Launch would run right now; each launch makes a new run folder, shown here as <run folder>.")
                }
                Txt {
                    visible: dryCard.r.errors.length > 0
                    width: parent.width; wrapMode: Text.Wrap; color: Theme.red; font.pixelSize: Theme.fs12
                    text: dryCard.r.errors.join("\n")
                }
                Seg {
                    label: qsTr("Show")
                    options: [{ value: "command", label: qsTr("Command") }, { value: "env", label: qsTr("Variables") },
                              { value: "run", label: "run.sh" }, { value: "game", label: "game.sh" }]
                    value: ed.dryTab
                    onPicked: v => ed.dryTab = v
                }
            }
            Rectangle {
                id: codeBox
                x: Theme.s24; y: dTop.y + dTop.height + Theme.s12
                width: parent.width - 2 * Theme.s24
                height: parent.height - y - dFoot.height - 2 * Theme.s16
                radius: Theme.radiusSmall
                color: Theme.bg
                border.width: 1; border.color: Theme.line
                Flickable {
                    id: codeFlick
                    anchors.fill: parent; anchors.margins: Theme.s12
                    contentHeight: code.implicitHeight
                    clip: true
                    boundsBehavior: Flickable.StopAtBounds
                    TextEdit {
                        id: code
                        width: codeFlick.width
                        readOnly: true; selectByMouse: true
                        textFormat: TextEdit.PlainText
                        wrapMode: TextEdit.WrapAnywhere
                        font.family: Theme.mono; font.pixelSize: Theme.fs12
                        color: Theme.text
                        selectionColor: Theme.accent; selectedTextColor: Theme.accentText
                        text: dryCard.body || qsTr("(nothing: the launch could not be built)")
                        onTextChanged: codeFlick.contentY = 0
                    }
                }
            }
            Item {
                id: dFoot
                x: Theme.s24
                width: parent.width - 2 * Theme.s24; height: Theme.control
                anchors.bottom: parent.bottom; anchors.bottomMargin: Theme.s16
                Txt {
                    anchors.verticalCenter: parent.verticalCenter
                    width: parent.width - dryBtns.width - Theme.s16; wrapMode: Text.Wrap
                    text: qsTr("A launch writes %1").arg(dryCard.r.files.join(", "))
                    color: Theme.muted; font.pixelSize: Theme.fs12
                }
                Row {
                    id: dryBtns
                    anchors.right: parent.right
                    spacing: Theme.s8
                    Btn { text: qsTr("Copy all"); onClicked: app.copyText(dryCard.r.text) }
                    Btn { id: dryClose; text: qsTr("Close"); kind: "primary"; onClicked: ed.dryOpen = false }
                }
            }
        }
    }
}
