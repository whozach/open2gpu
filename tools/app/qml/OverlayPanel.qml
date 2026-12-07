// SPDX-License-Identifier: MIT
import QtQuick

// Overlay panel (docs/overlay-design.md, option C): a compact out-of-game view of one run, drawn from an
// overlay.OverlayModel snapshot. Not drawn inside the game. Fields the feed does not carry say so.
Rectangle {
    id: ov
    property var snap: ({})
    readonly property var s: snap || ({})
    // as many of the newest frame intervals as fit at 3 px a bar (2 px bar, 1 px gap)
    readonly property var graph: (s.graph || []).slice(-Math.max(1, Math.floor((width - 2 * Theme.s12) / 3)))
    readonly property var share: s.share || []
    // fmt: a translated "%1 ms"-style pattern for the number, or none for the bare number
    function num(v, digits, fmt) { return v === null || v === undefined ? "—" : fmt ? fmt.arg(Number(v).toFixed(digits)) : Number(v).toFixed(digits) }
    implicitWidth: 380
    implicitHeight: col.implicitHeight + 2 * Theme.s12
    radius: Theme.radius
    color: Theme.surface
    border.width: 1
    border.color: s.stale && s.running !== false ? Theme.amber : Theme.line
    onGraphChanged: bars.requestPaint()

    Column {
        id: col
        x: Theme.s12; y: Theme.s12
        width: parent.width - 2 * Theme.s12
        spacing: Theme.s8

        Item {
            width: parent.width; height: 20
            Row {
                spacing: Theme.s8
                anchors.verticalCenter: parent.verticalCenter
                Txt { text: qsTr("Open2GPU"); font.pixelSize: Theme.fs12; color: Theme.muted; anchors.verticalCenter: parent.verticalCenter }
                Chip {
                    objectName: "modeChip"
                    text: ov.s.mode === "afr" ? (ov.s.split ? qsTr("AFR %1").arg(ov.s.split) : qsTr("AFR"))
                          : ov.s.mode === "single" ? qsTr("One GPU") : ov.s.mode === "waiting" ? qsTr("On") : qsTr("Off")
                    tint: ov.s.mode === "afr" ? Theme.green : ov.s.mode === "single" ? Theme.amber : Theme.muted
                }
            }
            Txt {
                anchors.right: parent.right; anchors.verticalCenter: parent.verticalCenter
                text: ov.s.running === false ? (ov.s.frames_total ? qsTr("Run ended") : qsTr("No run"))
                      : ov.s.stale ? (ov.s.frames_total ? qsTr("No new frames") : qsTr("Waiting for frames"))
                      : (ov.s.pacer ? qsTr("pacer %1").arg(ov.s.pacer) : "")
                color: ov.s.stale && ov.s.running !== false ? Theme.amber : Theme.muted; font.pixelSize: Theme.fs12
            }
        }

        Row {
            spacing: Theme.s16
            Column {
                Txt { text: qsTr("FPS"); font.pixelSize: Theme.fs12; color: Theme.muted }
                Txt { objectName: "fpsText"; text: ov.num(ov.s.fps, 0); font.pixelSize: Theme.fs32; font.weight: Font.DemiBold }
            }
            Grid {
                columns: 2; columnSpacing: Theme.s12; rowSpacing: 2
                anchors.bottom: parent.bottom; anchors.bottomMargin: 4
                Txt { text: qsTr("frame"); font.pixelSize: Theme.fs12; color: Theme.muted }
                Txt { text: ov.num(ov.s.frame_ms, 2, qsTr("%1 ms")); font.family: Theme.mono; font.pixelSize: Theme.fs12 }
                Txt { text: qsTr("1 % low"); font.pixelSize: Theme.fs12; color: Theme.muted }
                Txt { text: ov.num(ov.s.low1_fps, 0, qsTr("%1 fps")); font.family: Theme.mono; font.pixelSize: Theme.fs12 }
                Txt { text: qsTr("worst"); font.pixelSize: Theme.fs12; color: Theme.muted }
                Txt { text: ov.num(ov.s.worst_ms, 1, qsTr("%1 ms")); font.family: Theme.mono; font.pixelSize: Theme.fs12 }
            }
        }

        // one bar per frame interval, coloured by the GPU that rendered the frame
        Item {
            id: graphBox
            width: parent.width; height: 56
            readonly property real ceiling: {
                let m = 0
                for (let i = 0; i < ov.graph.length; i++) m = Math.max(m, ov.graph[i].ms)
                for (let c of [16.7, 33.3, 50, 100, 250, 1000]) if (m <= c) return c
                return m
            }
            Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: Theme.lineStrong }
            Rectangle {
                visible: graphBox.ceiling > 16.7
                y: graphBox.height - 16.7 / graphBox.ceiling * graphBox.height
                width: parent.width; height: 1; color: Theme.line
            }
            Canvas {
                id: bars
                objectName: "overlayBars"
                anchors.fill: parent
                renderStrategy: Canvas.Immediate
                onPaint: {
                    const ctx = getContext("2d")
                    ctx.clearRect(0, 0, width, height)
                    const g = ov.graph
                    if (!g.length) return
                    const w = width / g.length
                    for (let i = 0; i < g.length; i++) {
                        // whole pixels: bars stay crisp and keep their GPU's exact colour
                        const x = Math.floor(i * w)
                        const bw = Math.max(1, Math.floor((i + 1) * w) - x - (w >= 3 ? 1 : 0))
                        const h = Math.max(1, Math.round(Math.min(1, g[i].ms / graphBox.ceiling) * height))
                        ctx.fillStyle = g[i].gpu === 1 ? Theme.gpu1 : g[i].gpu === 0 ? Theme.gpu0 : Theme.muted
                        ctx.fillRect(x, height - h, bw, h)
                    }
                }
            }
            Txt {
                visible: ov.graph.length === 0
                anchors.centerIn: parent
                text: qsTr("No frame times yet")
                color: Theme.muted; font.pixelSize: Theme.fs12
            }
        }

        // share of frames per GPU
        Item {
            width: parent.width; height: 6
            visible: ov.share.length > 0
            Row {
                anchors.fill: parent
                spacing: 2
                Repeater {
                    model: ov.share
                    delegate: Rectangle {
                        required property var modelData
                        width: Math.max(0, (graphBox.width - 2 * (ov.share.length - 1)) * modelData.pct / 100)
                        height: 6; radius: 3
                        color: Theme.gpuColor(modelData.gpu)
                    }
                }
            }
        }
        Txt {
            width: parent.width; elide: Text.ElideRight
            font.pixelSize: Theme.fs12; color: Theme.sub
            text: (ov.share.length ? ov.share.map(x => qsTr("GPU%1 %2 %").arg(x.gpu).arg(Math.round(x.pct))).join("  ·  ") : qsTr("GPU share: not measured"))
        }
        Txt {
            width: parent.width; elide: Text.ElideRight
            font.pixelSize: Theme.fs12; color: Theme.muted
            text: ov.s.copy_ms ? qsTr("copy %1 avg, %2 max").arg(ov.num(ov.s.copy_ms.avg, 2, qsTr("%1 ms"))).arg(ov.num(ov.s.copy_ms.max, 2, qsTr("%1 ms")))
                               : qsTr("copy time: not measured")
        }
        Txt {
            objectName: "gpuLine"
            width: parent.width; wrapMode: Text.Wrap
            font.pixelSize: Theme.fs12
            color: ov.s.gpu_note && !(ov.s.gpus || []).length ? Theme.amber : Theme.muted
            text: (ov.s.gpus || []).length ? ov.s.gpus.map(g => qsTr("GPU%1 load %2").arg(g.index).arg(g.util_pct === null || g.util_pct === undefined || g.util_pct < 0 ? "—" : qsTr("%1 %").arg(g.util_pct))).join("  ·  ")
                                           : (ov.s.gpu_note ? ov.s.gpu_note : qsTr("GPU load: not measured"))
        }
    }
}
