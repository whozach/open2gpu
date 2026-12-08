// SPDX-License-Identifier: MIT
import QtQuick
import QtQuick.Dialogs

// Paths the launches need, and where the app keeps its files.
Item {
    id: sp
    property int replay: 0
    readonly property int keyW: Math.round(120 * Theme.textScale)     // the label column of the info rows
    property var s: Object.assign({}, app.settings)
    property var errs: []
    property bool savedOnce: false
    readonly property bool dirty: JSON.stringify(s) !== JSON.stringify(app.settings)
    readonly property var checks: app.checkSettings(s)
    readonly property var stopState: app.stopFileState(s)
    readonly property var sampling: app.samplingInfo(s, app.gpuState)   // read-only: docs/nvml-policy.md
    function tint(st) { return st === "ok" ? Theme.green : st === "error" ? Theme.red : st === "warn" ? Theme.amber : Theme.muted }
    function set(k, v) { const o = Object.assign({}, s); o[k] = v; s = o; savedOnce = false }
    function localPath(u) { return decodeURIComponent(u.toString().replace(/^file:\/\//, "")) }
    Connections { target: app; function onSettingsChanged() { sp.s = Object.assign({}, app.settings) } }

    FolderDialog { id: dllDialog; title: qsTr("Folder with d3d11.dll and dxgi.dll"); onAccepted: sp.set("dxvk_dlls", sp.localPath(selectedFolder)) }
    FileDialog { id: wineDialog; title: qsTr("Wine binary"); onAccepted: sp.set("wine", sp.localPath(selectedFile)) }
    FileDialog { id: smokeDialog; title: qsTr("d3d11smoke.exe"); nameFilters: [qsTr("d3d11smoke.exe (*.exe)")]; onAccepted: sp.set("smoke_exe", sp.localPath(selectedFile)) }

    Flickable {
        anchors.fill: parent
        contentHeight: body.height + 2 * Theme.s24
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        Column {
            id: body
            x: Theme.s32; y: Theme.s24
            width: Math.min(720, parent.width - 2 * Theme.s32)
            spacing: Theme.s24

            FadeIn {
                order: 0; replay: sp.replay
                width: body.width; height: Math.max(56, setHead.height)
                Column {
                    id: setHead
                    anchors.verticalCenter: parent.verticalCenter
                    width: parent.width
                    spacing: Theme.s4
                    Txt { text: qsTr("Settings"); font.pixelSize: Theme.fs20; font.weight: Font.DemiBold }
                    Txt { width: parent.width; wrapMode: Text.Wrap
                          text: qsTr("Used by every profile unless the profile sets its own."); color: Theme.muted; font.pixelSize: Theme.fs12 }
                }
            }

            FadeIn {
                order: 1; replay: sp.replay
                width: body.width; height: card.height
                Card {
                    id: card
                    width: parent.width
                    height: col.height + 2 * Theme.s16
                    Column {
                        id: col
                        x: Theme.s16; y: Theme.s16
                        width: parent.width - 2 * Theme.s16
                        spacing: Theme.s16
                        Column {                // GPUs: two (GPU0 + GPU1) or one (GPU0 only)
                            width: col.width
                            spacing: Theme.s4
                            Txt { text: qsTr("GPUs"); font.pixelSize: Theme.fs12; color: Theme.sub }
                            Seg {
                                objectName: "gpuModeSeg"
                                label: qsTr("GPUs")
                                options: [{ value: "two", label: qsTr("Two GPUs") }, { value: "one", label: qsTr("One GPU (GPU0 only)") }]
                                value: sp.s.gpu_mode || "two"
                                onPicked: v => sp.set("gpu_mode", v)
                            }
                            Txt {
                                width: parent.width; wrapMode: Text.Wrap; font.pixelSize: Theme.fs12
                                text: (sp.checks.gpu_mode || ({})).text || ""
                                color: (sp.checks.gpu_mode || ({})).state === "error" ? Theme.red : Theme.sub
                            }
                        }
                        Repeater {
                            model: [
                                { k: "dxvk_dlls", label: qsTr("DXVK build"), hint: qsTr("The folder with our d3d11.dll and dxgi.dll (the fork's out/win64/bin)."), ph: qsTr("/path/to/dxvk/out/win64/bin"), dlg: dllDialog },
                                { k: "wine", label: qsTr("Wine binary"), hint: qsTr("Wine or Proton's Wine, e.g. <Proton>/files/bin/wine. Used read-only."), ph: qsTr("/path/to/wine"), dlg: wineDialog },
                                { k: "smoke_exe", label: qsTr("Smoke test program"), hint: qsTr("d3d11smoke.exe, built with tools/d3d11smoke/build.sh win64."), ph: qsTr("/path/to/d3d11smoke.exe"), dlg: smokeDialog },
                                { k: "gamescope", label: qsTr("gamescope"), hint: qsTr("Used for hidden runs (headless back end)."), ph: qsTr("gamescope"), dlg: null },
                                { k: "gpu1_pci", label: qsTr("Second GPU (optional)"), hint: qsTr("PCI address for O2G_GPU1, e.g. 0000:03:00.0. Empty: the render build picks the other card."), ph: qsTr("auto"), dlg: null },
                                { k: "gpu_guard", label: qsTr("GPU guard (optional)"), hint: qsTr("A read-only health-check script of your own, run before and after every launch (guard pre|post <run folder>). If it refuses, the game does not start; exit 3 or more marks the run red. Empty: $O2G_GPU_GUARD, else no check."), ph: qsTr("none"), dlg: null }
                            ]
                            delegate: Column {
                                required property var modelData
                                readonly property var chk: sp.checks[modelData.k] || ({ state: "info", text: "" })
                                width: col.width
                                spacing: Theme.s4
                                Row {
                                    width: parent.width
                                    spacing: Theme.s8
                                    Field {
                                        id: fld
                                        width: parent.width - (modelData.dlg ? bb.width + Theme.s8 : 0)
                                        label: modelData.label; hint: modelData.hint; placeholder: modelData.ph; mono: true
                                        text: sp.s[modelData.k] || ""
                                        onEdited: sp.set(modelData.k, text)
                                    }
                                    Btn { id: bb; visible: modelData.dlg !== null; text: qsTr("Browse"); y: fld.inputY; onClicked: modelData.dlg.open() }
                                }
                                Row {
                                    visible: parent.chk.text !== ""
                                    width: parent.width
                                    spacing: Theme.s8
                                    // the dot sits on the first line; a long line wraps under itself
                                    Rectangle { width: 6; height: 6; radius: 3; y: Math.round((chkText.lineHeight0 - 6) / 2); color: sp.tint(parent.parent.chk.state)
                                        Behavior on color { ColorAnimation { duration: Theme.fast } } }
                                    Txt { id: chkText; readonly property real lineHeight0: Theme.fs12 * 1.4
                                          width: parent.width - 6 - Theme.s8; wrapMode: Text.Wrap
                                          text: parent.parent.chk.text; font.pixelSize: Theme.fs12; color: parent.parent.chk.state === "ok" ? Theme.sub : sp.tint(parent.parent.chk.state) }
                                }
                            }
                        }
                    }
                }
            }

            FadeIn {
                order: 2; replay: sp.replay
                width: body.width; height: actions.height
                Item {
                    id: actions
                    width: parent.width; height: Math.max(Theme.control, errText.height)
                    Txt {
                        id: errText
                        width: parent.width - saveBtn.width - Theme.s16
                        wrapMode: Text.Wrap; font.pixelSize: Theme.fs12
                        color: sp.errs.length ? Theme.amber : Theme.green
                        text: sp.errs.length ? qsTr("Saved, but: %1").arg(sp.errs.join(" ")) : (sp.savedOnce ? qsTr("Saved.") : "")
                    }
                    Btn { id: saveBtn; anchors.right: parent.right; kind: "primary"; text: qsTr("Save"); enabled: sp.dirty; onClicked: { sp.errs = app.saveSettings(sp.s); sp.savedOnce = true } }
                }
            }

            FadeIn {
                order: 3; replay: sp.replay
                width: body.width; height: safety.height
                Card {
                    id: safety
                    width: parent.width
                    height: sc.height + 2 * Theme.s16
                    Column {
                        id: sc
                        x: Theme.s16; y: Theme.s16
                        width: parent.width - 2 * Theme.s16
                        spacing: Theme.s8
                        SectionTitle { text: qsTr("GPU safety") }
                        Repeater {
                            model: [
                                { k: qsTr("GPU guard"), st: (sp.checks.gpu_guard || {}).state, v: (sp.checks.gpu_guard || {}).text },
                                { k: qsTr("Stop file"), st: sp.stopState.set ? "error" : (sp.stopState.path ? "ok" : "warn"),
                                  v: sp.stopState.text + (sp.stopState.path ? "  " + sp.stopState.path : "") },
                                { k: qsTr("GPUs now"), st: app.gpuState.state === "ok" ? "ok" : (app.gpuState.state === "nodata" || app.gpuState.state === "vm" ? "warn" : "error"),
                                  v: app.gpuState.state === "ok" ? (app.settings.gpu_mode === "one" ? qsTr("GPU0 answers (one-GPU mode).") : qsTr("Both GPUs answer."))
                                                                 : (app.gpuState.text || app.gpuError) },
                                { k: qsTr("Sampling"), st: sp.sampling.state, v: sp.sampling.text }
                            ]
                            delegate: Row {
                                required property var modelData
                                spacing: Theme.s12
                                width: sc.width
                                Row {
                                    width: sp.keyW; spacing: Theme.s8
                                    Rectangle { width: 6; height: 6; radius: 3; anchors.verticalCenter: parent.verticalCenter; color: sp.tint(modelData.st) }
                                    Txt { text: modelData.k; color: Theme.sub; font.pixelSize: Theme.fs12 }
                                }
                                Txt { width: sc.width - sp.keyW - Theme.s12; text: modelData.v; font.pixelSize: Theme.fs12; wrapMode: Text.Wrap }
                            }
                        }
                    }
                }
            }

            FadeIn {
                order: 4; replay: sp.replay
                width: body.width; height: files.height
                Card {
                    id: files
                    width: parent.width
                    height: fc.height + 2 * Theme.s16
                    Column {
                        id: fc
                        x: Theme.s16; y: Theme.s16
                        width: parent.width - 2 * Theme.s16
                        spacing: Theme.s8
                        SectionTitle { text: qsTr("Where files live") }
                        Repeater {
                            model: [{ k: qsTr("Profiles"), v: app.folders.profiles }, { k: qsTr("Settings"), v: app.folders.settings }, { k: qsTr("Runs"), v: app.folders.runs }, { k: qsTr("Wine prefixes"), v: app.folders.prefixes }]
                            delegate: Row {
                                required property var modelData
                                spacing: Theme.s12
                                Txt { width: sp.keyW; text: modelData.k; color: Theme.sub; font.pixelSize: Theme.fs12 }
                                Txt { width: fc.width - sp.keyW - Theme.s12; wrapMode: Text.WrapAnywhere     // a long path wraps
                                      text: modelData.v; font.family: Theme.mono; font.pixelSize: Theme.fs12 }
                            }
                        }
                    }
                }
            }

            FadeIn {
                order: 5; replay: sp.replay
                width: body.width; height: rules.height
                Card {
                    id: rules
                    width: parent.width
                    height: rc.height + 2 * Theme.s16
                    Column {
                        id: rc
                        x: Theme.s16; y: Theme.s16
                        width: parent.width - 2 * Theme.s16
                        spacing: Theme.s8
                        SectionTitle { text: qsTr("What the app never does") }
                        Repeater {
                            model: [qsTr("Change Steam's files or launch games from a Steam library."),
                                    qsTr("Launch games with anti-cheat (checked next to the game before every launch)."),
                                    qsTr("Touch processes it did not start, or kill anything by name."),
                                    qsTr("Need root, or send data anywhere.")]
                            delegate: Txt { required property string modelData; text: "·  " + modelData; color: Theme.sub; font.pixelSize: Theme.fs12; width: rc.width; wrapMode: Text.Wrap }
                        }
                    }
                }
            }
        }
    }
}
