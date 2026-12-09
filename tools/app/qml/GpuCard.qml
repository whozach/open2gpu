// SPDX-License-Identifier: MIT
import QtQuick

// One GPU: load, VRAM, PCIe link and traffic, temperature and power. A GPU the app does not ask
// through NVML (gpu.nvml false: GPU1 by default, docs/nvml-policy.md) shows its PCIe link only.
Card {
    id: c
    property var gpu: ({})
    property real share: -1
    readonly property bool linkOnly: c.gpu.nvml === false
    readonly property bool unread: c.gpu.polled === false     // GPU1 by default: listed, never read (guard only)
    implicitHeight: col.height + 2 * Theme.s16

    function v(k) { return c.gpu && c.gpu[k] !== undefined ? c.gpu[k] : -1 }

    Column {
        id: col
        x: Theme.s16; y: Theme.s16
        width: c.width - 2 * Theme.s16
        spacing: Theme.s12
        Item {
            width: parent.width; height: 20
            Row {
                id: head
                spacing: Theme.s8
                anchors.verticalCenter: parent.verticalCenter
                Rectangle { id: dot; width: 8; height: 8; radius: 4; color: Theme.gpuColor(c.v("index")); anchors.verticalCenter: parent.verticalCenter }
                Txt { id: gpuLabel; text: qsTr("GPU%1").arg(c.v("index")); font.weight: Font.DemiBold }
                Txt { text: c.gpu.name || ""; color: Theme.muted; font.pixelSize: Theme.fs12; anchors.verticalCenter: parent.verticalCenter
                      width: Math.max(0, Math.min(implicitWidth, col.width - tail.width - dot.width - gpuLabel.width - 3 * Theme.s8))
                      elide: Text.ElideRight }
            }
            Row {
                id: tail
                anchors.right: parent.right; anchors.verticalCenter: parent.verticalCenter
                spacing: Theme.s8
                Chip { objectName: "linkOnlyChip"; visible: c.linkOnly && !c.gpu.down && !c.gpu.paused; text: c.unread ? qsTr("Not read") : qsTr("Link only")
                       tint: Theme.muted; anchors.verticalCenter: parent.verticalCenter }
                Chip { visible: !!c.gpu.down || !!c.gpu.paused; text: c.gpu.down ? qsTr("No answer") : qsTr("Paused")
                       tint: c.gpu.down ? Theme.red : Theme.amber; anchors.verticalCenter: parent.verticalCenter }
                Txt { text: c.gpu.pci || ""; color: Theme.muted; font.pixelSize: Theme.fs12; font.family: Theme.mono; anchors.verticalCenter: parent.verticalCenter }
            }
        }
        Row {
            spacing: Theme.s8
            Txt { objectName: "loadValue"; text: c.v("util_pct") >= 0 ? c.v("util_pct") : "—"; font.pixelSize: Theme.fs32; font.weight: Font.DemiBold; font.family: Theme.font }
            Txt { objectName: "loadLabel"; text: c.unread ? qsTr("load: not read") : c.linkOnly ? qsTr("load: not sampled by default") : qsTr("% load"); color: Theme.sub; anchors.baseline: parent.children[0].baseline }
        }
        Meter { width: parent.width; value: Math.max(0, c.v("util_pct")); tint: Theme.gpuColor(c.v("index")) }
        Grid {
            width: parent.width
            columns: 2
            rowSpacing: Theme.s8
            columnSpacing: Theme.s16
            Repeater {
                model: [
                    { k: qsTr("VRAM"), v: c.v("vram_total_mib") > 0 ? Theme.fmtMib(c.v("mem_used_mib")) + " / " + Theme.fmtMib(c.v("vram_total_mib")) : "—" },
                    { k: qsTr("PCIe link"), v: c.v("pcie_gen") > 0 ? qsTr("Gen%1 x%2").arg(c.v("pcie_gen")).arg(c.v("pcie_width"))
                            + (c.v("max_gen") > 0 ? (c.v("max_width") !== c.v("pcie_width") ? qsTr(" (max Gen%1 x%2)").arg(c.v("max_gen")).arg(c.v("max_width"))
                                                                                          : qsTr(" (max Gen%1)").arg(c.v("max_gen"))) : "") : "—" },
                    { k: qsTr("PCIe in / out"), v: Theme.fmtRate(c.v("pcie_rx_kbs")) + " / " + Theme.fmtRate(c.v("pcie_tx_kbs")) },
                    { k: qsTr("Temp, power"), v: qsTr("%1, %2").arg(c.v("temp_c") >= 0 ? qsTr("%1 °C").arg(c.v("temp_c")) : "—")
                                                  .arg(c.v("power_w") >= 0 ? qsTr("%1 W").arg(Math.round(c.v("power_w"))) : "—") }
                ]
                delegate: Column {
                    required property var modelData
                    width: (col.width - Theme.s16) / 2
                    spacing: 2
                    Txt { text: modelData.k; color: Theme.muted; font.pixelSize: Theme.fs12; width: parent.width; wrapMode: Text.Wrap }
                    Txt { text: modelData.v; font.family: Theme.mono; font.pixelSize: Theme.fs12; width: parent.width; wrapMode: Text.Wrap }
                }
            }
        }
        Txt {
            objectName: "linkOnlyNote"
            visible: c.linkOnly
            width: parent.width; wrapMode: Text.Wrap
            color: Theme.muted; font.pixelSize: Theme.fs12
            text: c.unread ? qsTr("By default the app does not read this GPU at all while it runs: no driver call and no device file, only its place in the GPU list. The GPU guard, if you set one, checks it before and after a game.")
                           : qsTr("The app reads only this GPU's PCIe link, from the system's device files, and asks the driver nothing about it: load, VRAM, temperature and power are not sampled.")
        }
    }
}
