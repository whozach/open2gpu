// SPDX-License-Identifier: MIT
import QtQuick

// Live view: the current (or last) run, both GPUs, FPS and frame times.
Item {
    id: lp
    property int replay: 0
    signal stopRequested()
    readonly property var lv: app.live
    readonly property var rn: lv.run || ({})
    readonly property bool hasRun: rn.id !== undefined
    readonly property bool running: rn.state === "running"

    function shareOf(i) {
        const s = (lv.share || []).find(x => x.gpu === i)
        return s ? s.pct : 0
    }

    Flickable {
        anchors.fill: parent
        contentHeight: body.height + 2 * Theme.s24
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        Column {
            id: body
            x: Theme.s32; y: Theme.s24
            width: parent.width - 2 * Theme.s32
            spacing: Theme.s24

            // header
            FadeIn {
                order: 0; replay: lp.replay
                width: body.width; height: lp.hasRun && lp.rn.pacer ? 74 : 56
                Column {
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: Theme.s4
                    Txt { text: lp.hasRun ? lp.rn.name : qsTr("Live"); font.pixelSize: Theme.fs20; font.weight: Font.DemiBold }
                    Txt {
                        color: Theme.muted; font.pixelSize: Theme.fs12
                        text: !lp.hasRun ? qsTr("No game has run yet. GPU data below is live.")
                              : (lp.running ? qsTr("Running %1").arg(lp.rn.elapsed)
                                 : lp.rn.state === "stopped" ? qsTr("Last run · %1 · stopped").arg(lp.rn.elapsed)
                                 : qsTr("Last run · %1 · exit %2").arg(lp.rn.elapsed).arg(lp.rn.exit_code))
                                + (lp.rn.enabled ? qsTr(" · Open2GPU on, split %1").arg(lp.rn.split) : qsTr(" · Open2GPU off"))
                                + (lp.rn.hidden ? qsTr(" · hidden") : "")
                    }
                    Txt {
                        visible: lp.hasRun && !!lp.rn.pacer
                        text: lp.hasRun && lp.rn.pacer ? qsTr("Render build: %1").arg(lp.rn.pacer) : ""
                        color: Theme.muted; font.pixelSize: Theme.fs12; font.family: Theme.mono
                    }
                }
                Row {
                    anchors.right: parent.right; anchors.verticalCenter: parent.verticalCenter
                    spacing: Theme.s12
                    Chip {
                        visible: lp.hasRun
                        anchors.verticalCenter: parent.verticalCenter
                        text: lp.running ? qsTr("Running") : (lp.rn.state === "stopped" ? qsTr("Stopped") : (lp.rn.exit_code === 0 ? qsTr("Finished") : qsTr("Failed")))
                        tint: lp.running ? Theme.green : (lp.rn.exit_code === 0 || lp.rn.state === "stopped" ? Theme.muted : Theme.red)
                    }
                    Btn { visible: lp.running; text: qsTr("Stop"); kind: "danger"; onClicked: lp.stopRequested() }
                }
            }

            // GPU state: work stopped (GPU_STOP), GPU1 in a virtual machine (GPU1_IN_VM) or a GPU down
            Rectangle {
                id: gpuBanner
                objectName: "liveGpuBanner"
                readonly property string st: app.gpuState.state || "ok"
                readonly property bool shown: st === "stop" || st === "down" || st === "vm"
                width: body.width
                height: shown ? bannerRow.height + 2 * Theme.s12 : 0
                visible: height > 0
                clip: true
                radius: Theme.radius
                color: Theme.raised
                border.width: 1
                border.color: st === "down" ? Theme.red : Theme.amber
                opacity: shown ? 1 : 0
                Behavior on height { NumberAnimation { duration: Theme.mid; easing.type: Theme.easing } }
                Behavior on opacity { NumberAnimation { duration: Theme.mid; easing.type: Theme.easing } }
                Row {
                    id: bannerRow
                    x: Theme.s16; y: Theme.s12
                    width: parent.width - 2 * Theme.s16
                    spacing: Theme.s12
                    Chip {
                        id: bannerChip
                        anchors.verticalCenter: parent.verticalCenter
                        text: gpuBanner.st === "down" ? qsTr("GPU down") : gpuBanner.st === "vm" ? qsTr("GPU1 in a VM") : qsTr("GPU work stopped")
                        tint: gpuBanner.st === "down" ? Theme.red : Theme.amber
                    }
                    Txt {
                        width: parent.width - bannerChip.width - Theme.s12
                        anchors.verticalCenter: parent.verticalCenter
                        wrapMode: Text.WordWrap
                        text: app.gpuState.text || ""
                        color: Theme.sub
                    }
                }
            }

            // GPUs
            FadeIn {
                order: 1; replay: lp.replay
                width: body.width; height: Math.max(gpuRow.height, gpuErr.visible ? gpuErr.height : 0)
                Txt { id: gpuErr; visible: app.gpuState.state === "nodata"; text: app.gpuError; color: Theme.amber }
                Row {
                    id: gpuRow
                    width: parent.width
                    spacing: Theme.s16
                    // cards side by side share the tallest card's height (a link-only GPU1 has an extra note)
                    readonly property real cardHeight: {
                        let h = 0
                        for (let i = 0; i < children.length; ++i) h = Math.max(h, children[i].implicitHeight || 0)
                        return h
                    }
                    Repeater {
                        model: app.gpus
                        delegate: GpuCard {
                            required property var modelData
                            width: (gpuRow.width - Theme.s16 * (app.gpus.length - 1)) / Math.max(1, app.gpus.length)
                            height: gpuRow.cardHeight
                            gpu: modelData
                        }
                    }
                }
            }

            // frames
            FadeIn {
                order: 2; replay: lp.replay
                width: body.width; height: fCard.height
                Card {
                    id: fCard
                    width: parent.width
                    height: fCol.height + 2 * Theme.s16
                    Column {
                        id: fCol
                        x: Theme.s16; y: Theme.s16
                        width: parent.width - 2 * Theme.s16
                        spacing: Theme.s16
                        Item {
                            width: parent.width; height: 20
                            SectionTitle { text: qsTr("Frames"); anchors.verticalCenter: parent.verticalCenter }
                            Txt {
                                anchors.right: parent.right; anchors.verticalCenter: parent.verticalCenter
                                text: lp.lv.has_frames ? qsTr("%1 frames logged").arg(lp.lv.frames) : ""
                                color: Theme.muted; font.pixelSize: Theme.fs12
                            }
                        }
                        Txt {
                            visible: !lp.lv.has_frames
                            width: parent.width; wrapMode: Text.Wrap
                            color: Theme.muted
                            text: !lp.hasRun ? qsTr("FPS and frame times appear here while a game runs with Open2GPU on.")
                                  : (lp.rn.has_csv ? qsTr("Waiting for the first frames…") : qsTr("This run had Open2GPU off, so it logged no frames. GPU data above is still live."))
                        }
                        Row {
                            visible: lp.lv.has_frames
                            spacing: Theme.s32
                            Repeater {
                                model: [
                                    { k: qsTr("FPS"), v: (lp.lv.fps || 0).toFixed(0), big: true },
                                    { k: qsTr("Frame time"), v: qsTr("%1 ms").arg((lp.lv.avg_ms || 0).toFixed(2)) },
                                    { k: qsTr("1 % low"), v: qsTr("%1 fps").arg((lp.lv.low1_fps || 0).toFixed(0)) },
                                    { k: qsTr("Worst"), v: qsTr("%1 ms").arg((lp.lv.max_ms || 0).toFixed(1)) }
                                ]
                                delegate: Column {
                                    required property var modelData
                                    spacing: 2
                                    Txt { text: modelData.k; color: Theme.muted; font.pixelSize: Theme.fs12 }
                                    Txt { text: modelData.v; font.pixelSize: modelData.big ? Theme.fs32 : Theme.fs20; font.weight: Font.DemiBold; height: 40; verticalAlignment: Text.AlignBottom }
                                }
                            }
                        }
                        FrameGraph {
                            visible: lp.lv.has_frames
                            width: parent.width; height: 140
                            values: lp.lv.graph || []
                        }
                        // share of frames per GPU
                        Column {
                            visible: lp.lv.has_frames
                            width: parent.width
                            spacing: Theme.s8
                            Item {
                                width: parent.width; height: 8
                                Rectangle { width: Math.max(0, parent.width * lp.shareOf(0) / 100 - (lp.shareOf(1) > 0 ? 2 : 0)); height: 8; radius: 4; color: Theme.gpu0
                                    Behavior on width { NumberAnimation { duration: Theme.slow; easing.type: Theme.easing } } }
                                Rectangle { x: parent.width * lp.shareOf(0) / 100 + (lp.shareOf(0) > 0 ? 2 : 0); width: Math.max(0, parent.width - x); height: 8; radius: 4; color: Theme.gpu1; visible: lp.shareOf(1) > 0
                                    Behavior on x { NumberAnimation { duration: Theme.slow; easing.type: Theme.easing } } }
                            }
                            Row {
                                spacing: Theme.s24
                                Repeater {
                                    model: [0, 1]
                                    delegate: Row {
                                        required property int modelData
                                        spacing: Theme.s8
                                        Rectangle { width: 8; height: 8; radius: 4; color: Theme.gpuColor(modelData); anchors.verticalCenter: parent.verticalCenter }
                                        Txt { text: qsTr("GPU%1 rendered %2 % of the last 5 s").arg(modelData).arg(lp.shareOf(modelData).toFixed(0)); color: Theme.sub; font.pixelSize: Theme.fs12 }
                                    }
                                }
                            }
                        }
                    }
                }
            }

            // overlay view: the out-of-game panel from docs/overlay-design.md, fed by the same frame log
            FadeIn {
                order: 3; replay: lp.replay
                visible: lp.hasRun
                width: body.width; height: oRow.height
                Row {
                    id: oRow
                    width: parent.width
                    spacing: Theme.s24
                    OverlayPanel {
                        id: ovPanel
                        objectName: "liveOverlay"
                        width: 380
                        snap: app.overlay
                    }
                    Column {
                        width: parent.width - ovPanel.width - Theme.s24
                        spacing: Theme.s8
                        SectionTitle { text: qsTr("Overlay view") }
                        Txt {
                            width: parent.width; wrapMode: Text.Wrap
                            color: Theme.sub; font.pixelSize: Theme.fs12
                            text: qsTr("The compact panel a second screen would show during a game: frame times coloured by the GPU that rendered each frame, the split, and each GPU's load. It reads the run's frame log; nothing is drawn inside the game.")
                        }
                    }
                }
            }

            FadeIn {
                order: 4; replay: lp.replay
                width: body.width; height: note.height
                Txt {
                    id: note
                    width: parent.width; wrapMode: Text.Wrap
                    color: Theme.muted; font.pixelSize: Theme.fs12
                    text: qsTr("GPU data: GPU0 from NVML, every 0.5 s during a run. GPU1: listed, not read (no NVML call, no device file; the GPU guard checks it before and after a run; docs/nvml-policy.md). Frames: the run's frame log, written by the DXVK build. Overlay design: docs/overlay-design.md.")
                }
            }
        }
    }
}
