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
    readonly property int fs12: 12
    readonly property int fs13: 13
    readonly property int fs15: 15
    readonly property int fs20: 20
    readonly property int fs32: 32

    // spacing (4 px steps) and shape
    readonly property int s4: 4
    readonly property int s8: 8
    readonly property int s12: 12
    readonly property int s16: 16
    readonly property int s24: 24
    readonly property int s32: 32
    readonly property int radius: 8
    readonly property int radiusSmall: 6
    readonly property int control: 32     // height of buttons and fields

    // motion: one curve, three durations; instant with reduced motion
    readonly property bool reduced: typeof app !== "undefined" && app.reducedMotion
    readonly property int easing: Easing.OutCubic
    readonly property int fast: reduced ? 0 : 150
    readonly property int mid: reduced ? 0 : 200
    readonly property int slow: reduced ? 0 : 240

    function kindLabel(k) {
        return k === "wine" ? qsTr("Windows · Wine") : (k === "native" ? qsTr("Linux") : qsTr("Smoke test"))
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
