// SPDX-License-Identifier: MIT
pragma Singleton
import QtQuick

// One place for colours, type, spacing and motion. Flat surfaces, one accent.
QtObject {
    id: theme

    // colours
    readonly property color bg: "#0f1012"
    readonly property color rail: "#121316"
    readonly property color surface: "#16171a"
    readonly property color raised: "#1b1c20"
    readonly property color hover: "#202227"
    readonly property color line: "#25272c"
    readonly property color lineStrong: "#30333a"
    readonly property color lineInput: "#666a72"   // outline of fields, choices, steppers, switches: 3:1 on every surface (WCAG 1.4.11)
    readonly property color text: "#e7e8eb"
    readonly property color sub: "#a1a5ae"
    readonly property color muted: "#858992"       // 4.5:1 on every surface, hover included (test_backend TestContrast)
    readonly property color accent: "#5b8def"
    readonly property color accentText: "#0f1012"
    readonly property color green: "#58b37c"
    readonly property color amber: "#d4a04c"
    readonly property color red: "#de625a"
    readonly property color gpu0: "#5b8def"
    readonly property color gpu1: "#4fb3a9"
    function gpuColor(i) { return i === 1 ? gpu1 : gpu0 }

    // type
    readonly property string font: "Inter"
    readonly property string mono: (typeof monoFamily !== "undefined" && monoFamily) ? monoFamily : "monospace"
    // larger text (OPEN2GPU_TEXT_SCALE, 1 to 2; main.py): every type size and the height of controls follow it
    readonly property real textScale: (typeof textScaleFactor === "number" && textScaleFactor >= 1 && textScaleFactor <= 2)
                                      ? textScaleFactor : 1
    readonly property int fs12: Math.round(12 * textScale)
    readonly property int fs13: Math.round(13 * textScale)
    readonly property int fs15: Math.round(15 * textScale)
    readonly property int fs20: Math.round(20 * textScale)
    readonly property int fs32: Math.round(32 * textScale)

    // spacing (4 px steps) and shape
    readonly property int s4: 4
    readonly property int s8: 8
    readonly property int s12: 12
    readonly property int s16: 16
    readonly property int s24: 24
    readonly property int s32: 32
    readonly property int radius: 8
    readonly property int radiusSmall: 6
    readonly property int control: Math.round(32 * textScale)     // height of buttons and fields

    // motion: one curve, three durations; instant with reduced motion
    readonly property bool reduced: typeof app !== "undefined" && app.reducedMotion
    readonly property int easing: Easing.OutCubic
    readonly property int fast: reduced ? 0 : 150
    readonly property int mid: reduced ? 0 : 200
    readonly property int slow: reduced ? 0 : 240

    function kindLabel(k) {
        return k === "wine" ? qsTr("Windows · Wine") : (k === "native" ? qsTr("Linux") : qsTr("Smoke test"))
    }
    // the graphics API of a title profile (titles.py APIS)
    function apiLabel(a) {
        return a === "d3d9" ? qsTr("Direct3D 9") : a === "d3d10" ? qsTr("Direct3D 10") : a === "d3d11" ? qsTr("Direct3D 11")
             : a === "d3d12" ? qsTr("Direct3D 12") : a === "vulkan" ? qsTr("Vulkan") : a === "opengl" ? qsTr("OpenGL") : a
    }
    // a title profile's "afr" decision (titles.py AFR). Refused is amber, not red: the game still starts, on one GPU.
    function titleWord(st) {
        return st === "allowed" ? qsTr("Two GPUs allowed") : st === "refused" ? qsTr("Two GPUs refused") : qsTr("Untested")
    }
    function titleTint(st) { return st === "allowed" ? green : st === "refused" ? amber : muted }
    // one line about a title profile entry: API, copy budget, rules, the detection run behind it
    function titleDetails(e) {
        const parts = [apiLabel(e.api)]
        if (e.afr === "allowed")
            parts.push(e.copy_budget_mib === null || e.copy_budget_mib === undefined ? qsTr("copy budget: build default (0 MiB)")
                       : qsTr("copy budget %1 MiB per frame").arg(e.copy_budget_mib))
        const r = Object.keys(e.rules || {})
        if (r.length) parts.push(qsTr("rules: %1").arg(r.map(k => k + " " + e.rules[k]).join(", ")))
        if (e.evidence)
            parts.push(qsTr("checked over %1 frames, %2 MiB copied per frame").arg(e.evidence.frames).arg(e.evidence.mib_per_frame))
        parts.push(e.tested ? qsTr("tested %1").arg(e.tested) : qsTr("not tested yet"))
        return parts.join(" · ")
    }
    function fmtMib(m) {
        if (m === undefined || m < 0) return "—"
        return m >= 1024 ? qsTr("%1 GB").arg((m / 1024).toFixed(1)) : qsTr("%1 MB").arg(Math.round(m))
    }
    function fmtRate(kbs) {
        if (kbs === undefined || kbs < 0) return "—"
        if (kbs >= 1048576) return qsTr("%1 GB/s").arg((kbs / 1048576).toFixed(1))
        if (kbs >= 1024) return qsTr("%1 MB/s").arg((kbs / 1024).toFixed(0))
        return qsTr("%1 KB/s").arg(Math.round(kbs))
    }
}
