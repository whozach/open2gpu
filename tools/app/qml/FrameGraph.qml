// SPDX-License-Identifier: MIT
import QtQuick

// Frame-time graph: one line per frame interval (ms), newest on the right, with 16.7 / 33.3 ms guides.
// The guide labels sit in a gutter on the right, so the newest frames never draw over them.
Item {
    id: g
    property var values: []
    TextMetrics { id: gm; text: qsTr("%1 ms").arg(1000); font.pixelSize: Theme.fs12; font.family: Theme.mono }
    readonly property real gutter: Math.ceil(gm.width) + Theme.s8
    property real ceiling: {
        let m = 0
        for (let i = 0; i < values.length; i++) m = Math.max(m, values[i])
        const steps = [8.3, 16.7, 33.3, 50, 100, 200, 500, 1000]
        for (let s of steps) if (m <= s) return s
        return m
    }
    onValuesChanged: canvas.requestPaint()
    onCeilingChanged: canvas.requestPaint()
    onWidthChanged: canvas.requestPaint()

    Repeater {
        model: [16.7, 33.3].filter(v => v < g.ceiling)
        delegate: Item {
            required property real modelData
            width: g.width; height: 1
            y: g.height - modelData / g.ceiling * g.height
            Rectangle { width: parent.width - g.gutter; height: 1; color: Theme.line }
            Txt { anchors.right: parent.right; anchors.verticalCenter: parent.verticalCenter; text: qsTr("%1 ms").arg(modelData); font.pixelSize: Theme.fs12; color: Theme.muted; font.family: Theme.mono }
        }
    }
    Rectangle { anchors.bottom: parent.bottom; width: parent.width - g.gutter; height: 1; color: Theme.lineStrong }
    Txt { anchors.right: parent.right; y: 0; text: qsTr("%1 ms").arg(g.ceiling); font.pixelSize: Theme.fs12; color: Theme.muted; font.family: Theme.mono }

    Canvas {
        id: canvas
        width: parent.width - g.gutter; height: parent.height
        renderStrategy: Canvas.Immediate
        onPaint: {
            const ctx = getContext("2d")
            ctx.clearRect(0, 0, width, height)
            const v = g.values
            if (!v || v.length < 2) return
            const n = v.length, dx = width / (n - 1)
            ctx.lineWidth = 1.5
            ctx.strokeStyle = Theme.accent
            ctx.beginPath()
            for (let i = 0; i < n; i++) {
                const y = height - Math.min(1, v[i] / g.ceiling) * (height - 1)
                if (i === 0) ctx.moveTo(0, y); else ctx.lineTo(i * dx, y)
            }
            ctx.stroke()
        }
    }
}
