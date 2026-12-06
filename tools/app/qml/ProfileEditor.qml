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
    readonly property var envRows: has ? app.previewEnv(d) : []
    readonly property bool running: has && app.live.run && app.live.run.state === "running" && app.runs.length > 0
                                    && app.runs[0].profile_id === d.id && app.runs[0].state === "running"
    property var launchErrors: []

    function strip(p) {
        const o = Object.assign({}, p); delete o.last_run; delete o.last_ok; return o
    }
    function loadMap(p) { d = strip(p); orig = p.id ? JSON.stringify(d) : ""; launchErrors = []; bump++ }
    function loadId(id) {
        const p = app.profiles.find(x => x.id === id)
        if (p) loadMap(p)
    }
    function clear() { d = null; orig = "" }
    function set(k, v) { const o = Object.assign({}, d); o[k] = v; d = o }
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
        title: "Choose the game's .exe"
        nameFilters: ["Windows programs (*.exe)", "All files (*)"]
        onAccepted: ed.set("exe", ed.localPath(selectedFile))
    }
    FileDialog {
        id: wineDialog
        title: "Choose a Wine binary"
        onAccepted: ed.set("wine", ed.localPath(selectedFile))
    }
    FolderDialog {
        id: dirDialog
        property string key: "workdir"
        onAccepted: ed.set(key, ed.localPath(selectedFolder))
    }

    Txt {
        visible: !ed.has
        anchors.centerIn: parent
        text: "Select a game, or add one."
        color: Theme.muted
    }

    Flickable {
        id: flick
        visible: ed.has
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
                    width: parent.width; height: 56
                    Column {
                        width: parent.width - onBox.width - Theme.s24
                        spacing: Theme.s4
                        Txt { text: ed.isNew ? "New profile" : "Profile"; color: Theme.muted; font.pixelSize: Theme.fs12 }
                        Field {
                            width: parent.width
                            text: ed.has ? ed.d.name : ""
                            placeholder: "Game name"
                            invalid: ed.has && ed.d.name.trim() === ""
                            onEdited: ed.set("name", text)
                        }
                    }
                    Row {
                        id: onBox
                        anchors.right: parent.right; anchors.bottom: parent.bottom; anchors.bottomMargin: 6
                        spacing: Theme.s12
                        Txt { text: ed.has && ed.d.enabled ? "Open2GPU on" : "Open2GPU off"; color: ed.has && ed.d.enabled ? Theme.text : Theme.sub; anchors.verticalCenter: parent.verticalCenter }
                        Toggle { checked: ed.has && ed.d.enabled; onToggled: on => ed.set("enabled", on); anchors.verticalCenter: parent.verticalCenter }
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
                        Row {
                            width: parent.width
                            spacing: Theme.s16
                            SectionTitle { text: "Launch"; anchors.verticalCenter: parent.verticalCenter; width: 120 }
                            Seg {
                                options: [{ value: "wine", label: "Windows" }, { value: "native", label: "Linux" }, { value: "test", label: "Smoke test" }]
                                value: ed.has ? ed.d.kind : "wine"
                                onPicked: v => { ed.set("kind", v); if (v === "test") ed.set("hidden", true) }
                            }
                        }
                        // wine
                        Column {
                            visible: ed.has && ed.d.kind === "wine"
                            width: parent.width; spacing: Theme.s12
                            Row {
                                width: parent.width; spacing: Theme.s8
                                Field {
                                    width: parent.width - browse1.width - Theme.s8
                                    label: "Game .exe"; mono: true
                                    placeholder: "/path/to/Game/Game.exe"
                                    text: ed.has ? ed.d.exe : ""
                                    onEdited: ed.set("exe", text)
                                }
                                Btn { id: browse1; text: "Browse"; anchors.bottom: parent.bottom; onClicked: exeDialog.open() }
                            }
                            Field { width: parent.width; label: "Arguments"; mono: true; placeholder: "optional"; text: ed.has ? ed.d.args : ""; onEdited: ed.set("args", text) }
                            Row {
                                width: parent.width; spacing: Theme.s12
                                Field {
                                    width: (parent.width - Theme.s12) / 2
                                    label: "Wine binary"; mono: true
                                    placeholder: app.settings.wine ? "Settings: " + app.settings.wine.split("/").slice(-4).join("/") : "set in Settings"
                                    text: ed.has ? ed.d.wine : ""
                                    onEdited: ed.set("wine", text)
                                }
                                Field {
                                    width: (parent.width - Theme.s12) / 2
                                    label: "Wine prefix"; mono: true
                                    placeholder: "made by the app"
                                    text: ed.has ? ed.d.prefix : ""
                                    onEdited: ed.set("prefix", text)
                                }
                            }
                        }
                        // native
                        Column {
                            visible: ed.has && ed.d.kind === "native"
                            width: parent.width; spacing: Theme.s12
                            Field { width: parent.width; label: "Command"; mono: true; placeholder: "./game --flag"; text: ed.has ? ed.d.command : ""; onEdited: ed.set("command", text) }
                            Field { width: parent.width; label: "Arguments"; mono: true; placeholder: "optional"; text: ed.has ? ed.d.args : ""; onEdited: ed.set("args", text) }
                            Field { width: parent.width; label: "Working folder"; mono: true; placeholder: "home folder"; text: ed.has ? ed.d.workdir : ""; onEdited: ed.set("workdir", text) }
                        }
                        // test
                        Column {
                            visible: ed.has && ed.d.kind === "test"
                            width: parent.width; spacing: Theme.s12
                            Txt {
                                width: parent.width; wrapMode: Text.Wrap; color: Theme.sub; font.pixelSize: Theme.fs12
                                text: "Renders d3d11smoke through the DXVK build inside a headless gamescope. Nothing shows on any screen; the frame cap keeps the GPUs nearly idle."
                            }
                            Row {
                                spacing: Theme.s24
                                Column { spacing: Theme.s4
                                    Txt { text: "Frames"; color: Theme.sub; font.pixelSize: Theme.fs12 }
                                    Seg { options: [{ value: "300", label: "300" }, { value: "600", label: "600" }, { value: "1800", label: "1800" }]; value: ed.has ? String(ed.d.test_frames) : "600"; onPicked: v => ed.set("test_frames", parseInt(v)) }
                                }
                                Column { spacing: Theme.s4
                                    Txt { text: "Frame cap"; color: Theme.sub; font.pixelSize: Theme.fs12 }
                                    Seg { options: [{ value: "30", label: "30" }, { value: "60", label: "60" }, { value: "144", label: "144" }]; value: ed.has ? String(ed.d.test_fps) : "60"; onPicked: v => ed.set("test_fps", parseInt(v)) }
                                }
                            }
                        }
                        Row {
                            width: parent.width; spacing: Theme.s12
                            Toggle {
                                checked: ed.has && (ed.d.hidden || ed.d.kind === "test")
                                enabled: ed.has && ed.d.kind !== "test"
                                opacity: enabled ? 1 : 0.5
                                onToggled: on => ed.set("hidden", on)
                                anchors.verticalCenter: parent.verticalCenter
                            }
                            Txt { text: "Run hidden"; anchors.verticalCenter: parent.verticalCenter }
                            Txt { text: "headless gamescope, no window on any screen"; color: Theme.muted; font.pixelSize: Theme.fs12; anchors.verticalCenter: parent.verticalCenter }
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
                        SectionTitle { text: ed.has && ed.d.enabled ? "Two-GPU rendering" : "Two-GPU rendering · off for this game" }

                        // split
                        Item {
                            width: parent.width; height: Theme.control
                            Column {
                                anchors.verticalCenter: parent.verticalCenter
                                Txt { text: "Split ratio" }
                                Txt { text: "Frames per round, GPU0 : GPU1"; color: Theme.muted; font.pixelSize: Theme.fs12 }
                            }
                            Row {
                                anchors.right: parent.right
                                spacing: Theme.s8
                                Stepper { from: 1; to: 9; value: ed.splitPart(0); onMoved: v => ed.set("split", v + ":" + ed.splitPart(1)) }
                                Txt { text: ":"; anchors.verticalCenter: parent.verticalCenter; color: Theme.muted }
                                Stepper { from: 1; to: 9; value: ed.splitPart(1); onMoved: v => ed.set("split", ed.splitPart(0) + ":" + v) }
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
                            Toggle { checked: ed.has && ed.d.split_auto; onToggled: on => ed.set("split_auto", on); anchors.verticalCenter: parent.verticalCenter }
                            Txt { text: "Auto split"; anchors.verticalCenter: parent.verticalCenter }
                            Txt { text: "opt-in · saved, not sent: the render build has no auto split yet, so the fixed ratio runs"; color: Theme.muted; font.pixelSize: Theme.fs12; anchors.verticalCenter: parent.verticalCenter }
                        }
                        Rectangle { width: parent.width; height: 1; color: Theme.line }
                        Item {
                            width: parent.width; height: Theme.control
                            Column {
                                anchors.verticalCenter: parent.verticalCenter
                                Txt { text: "Pacer" }
                                Txt { text: ed.has ? app.pacerStatus(ed.d) : ""
                                      color: Theme.muted; font.pixelSize: Theme.fs12 }
                            }
                            Seg {
                                anchors.right: parent.right; anchors.verticalCenter: parent.verticalCenter
                                options: app.pacerOptions()
                                value: ed.has ? ed.d.pacer : "tick"
                                onPicked: v => ed.set("pacer", v)
                            }
                        }
                        Item {
                            visible: ed.has && ed.d.pacer === "tick" && app.pacerSent()
                            width: parent.width; height: visible ? Theme.control : 0
                            Column {
                                anchors.verticalCenter: parent.verticalCenter
                                Txt { text: "Tick rate" }
                                Txt { text: "Auto: the test's frame cap, else the display's refresh rate"; color: Theme.muted; font.pixelSize: Theme.fs12 }
                            }
                            Seg {
                                anchors.right: parent.right; anchors.verticalCenter: parent.verticalCenter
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
                        Item {
                            width: parent.width; height: Theme.control
                            Column {
                                anchors.verticalCenter: parent.verticalCenter
                                Txt { text: "Frames in flight" }
                                Txt { text: "DXVK frame latency (dxgi.maxFrameLatency), 1 to 4"; color: Theme.muted; font.pixelSize: Theme.fs12 }
                            }
                            Stepper { anchors.right: parent.right; from: 1; to: 4; value: ed.has ? ed.d.frames_in_flight : 2; onMoved: v => ed.set("frames_in_flight", v) }
                        }
                        Item {
                            width: parent.width; height: Theme.control
                            Column {
                                anchors.verticalCenter: parent.verticalCenter
                                Txt { text: "Frame copy" }
                                Txt { text: "How GPU1's frames reach GPU0"; color: Theme.muted; font.pixelSize: Theme.fs12 }
                            }
                            Seg { anchors.right: parent.right; options: [{ value: "link", label: "Link" }, { value: "staging", label: "Staging" }]; value: ed.has ? ed.d.cross : "link"; onPicked: v => ed.set("cross", v) }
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
                        SectionTitle { text: "What a launch sets" }
                        Txt { visible: ed.envRows.length === 0; text: "Nothing: Open2GPU is off and the game starts as usual."; color: Theme.muted; font.pixelSize: Theme.fs12 }
                        Repeater {
                            model: ed.envRows
                            delegate: Row {
                                required property var modelData
                                width: envCol.width
                                spacing: Theme.s12
                                Txt { width: 190; text: modelData.k; font.family: Theme.mono; font.pixelSize: Theme.fs12; color: modelData.reserved ? Theme.muted : Theme.sub; elide: Text.ElideRight }
                                Txt { width: parent.width - 190 - Theme.s12; text: modelData.v + (modelData.reserved ? "   (reserved)" : ""); font.family: Theme.mono; font.pixelSize: Theme.fs12; color: modelData.reserved ? Theme.muted : Theme.text; elide: Text.ElideMiddle }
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
        anchors.bottom: parent.bottom
        width: parent.width
        height: 64 + (msg.visible ? msg.height + Theme.s8 : 0)
        color: Theme.bg
        Behavior on height { NumberAnimation { duration: Theme.fast; easing.type: Theme.easing } }
        Rectangle { width: parent.width; height: 1; color: Theme.line }
        Txt {
            id: msg
            x: Theme.s32; y: Theme.s12
            width: body.width
            wrapMode: Text.Wrap
            font.pixelSize: Theme.fs12
            readonly property var lines: ed.launchErrors.length ? ed.launchErrors : (ed.dirty ? ed.errors : [])
            visible: lines.length > 0
            color: Theme.red
            text: lines.join("\n")
        }
        Row {
            x: Theme.s32
            anchors.bottom: parent.bottom; anchors.bottomMargin: Theme.s16
            spacing: Theme.s8
            Btn { text: "Delete"; kind: "danger"; visible: !ed.isNew; onClicked: confirmDel.open = true }
            Txt { visible: ed.dirty; text: ed.isNew ? "Not saved yet" : "Unsaved changes"; color: Theme.amber; font.pixelSize: Theme.fs12; anchors.verticalCenter: parent.verticalCenter; leftPadding: Theme.s8 }
        }
        Row {
            x: body.x + body.width - width                 // right edge of the form column
            anchors.bottom: parent.bottom; anchors.bottomMargin: Theme.s16
            spacing: Theme.s8
            Btn { text: "Revert"; kind: "quiet"; visible: ed.dirty && !ed.isNew; onClicked: ed.loadId(ed.d.id) }
            Btn { text: "Save"; enabled: ed.dirty || ed.isNew; onClicked: { const r = ed.save(); ed.launchErrors = r.errors } }
            Btn {
                kind: "primary"
                text: ed.has && ed.d.kind === "test" ? "Run test" : (ed.has && ed.d.hidden ? "Launch hidden" : "Launch")
                enabled: ed.errors.length === 0
                onClicked: ed.launch()
            }
        }
    }

    // delete confirmation
    Rectangle {
        id: confirmDel
        property bool open: false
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
                Txt { text: "Delete " + (ed.has ? ed.d.name : "") + "?"; font.pixelSize: Theme.fs15; font.weight: Font.DemiBold; width: parent.width; elide: Text.ElideRight }
                Txt { width: parent.width; wrapMode: Text.Wrap; color: Theme.sub; text: "This removes the profile file only. The game, its Wine prefix and past runs stay." }
                Row {
                    anchors.right: parent.right
                    spacing: Theme.s8
                    Btn { text: "Cancel"; kind: "quiet"; onClicked: confirmDel.open = false }
                    Btn { text: "Delete"; kind: "danger"; onClicked: { confirmDel.open = false; if (app.deleteProfile(ed.d.id)) ed.deleted() } }
                }
            }
        }
    }
}
