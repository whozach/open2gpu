// SPDX-License-Identifier: MIT
import QtQuick
import QtQuick.Window

Window {
    id: win
    title: app.appName
    width: windowState.w
    height: windowState.h
    minimumWidth: 1040
    minimumHeight: 620
    visible: true
    color: Theme.bg
    visibility: windowState.maximized ? Window.Maximized : Window.Windowed

    readonly property var pages: [
        { key: "games", label: qsTr("Games") },
        { key: "live", label: qsTr("Live") },
        { key: "runs", label: qsTr("Runs") },
        { key: "titles", label: qsTr("Titles") },
        { key: "settings", label: qsTr("Settings") },
        { key: "health", label: qsTr("Health check") },
        { key: "guide", label: qsTr("Setup guide") },
        { key: "results", label: qsTr("Results") }
    ]
    property int page: Math.max(0, pages.findIndex(p => p.key === startPage))
    property int replay: 0

    function go(i) {
        if (errorPanel.open) return       // the error panel waits for Keep using or Quit
        help.open = false
        if (i === page) return
        page = i
        replay++
        swap.restart()
    }
    function goKey(k) { const i = pages.findIndex(p => p.key === k); if (i >= 0) go(i) }

    // Ctrl+1 … Ctrl+8: pages, in rail order
    Shortcut { sequence: "Ctrl+1"; onActivated: win.go(0) }
    Shortcut { sequence: "Ctrl+2"; onActivated: win.go(1) }
    Shortcut { sequence: "Ctrl+3"; onActivated: win.go(2) }
    Shortcut { sequence: "Ctrl+4"; onActivated: win.go(3) }
    Shortcut { sequence: "Ctrl+5"; onActivated: win.go(4) }
    Shortcut { sequence: "Ctrl+6"; onActivated: win.go(5) }
    Shortcut { sequence: "Ctrl+7"; onActivated: win.go(6) }
    Shortcut { sequence: "Ctrl+8"; onActivated: win.go(7) }
    // F1 or Ctrl+/: keyboard shortcuts (HelpDialog.qml; the list is o2gapp/shortcuts.py)
    Shortcut { sequences: ["F1", "Ctrl+/"]; onActivated: if (!errorPanel.open) help.open = !help.open }

    Connections {
        target: app
        function onPageRequested(k) { win.goKey(k) }
        function onToast(text, kind) { toast.show(text, kind) }
        function onErrorRaised(title, details) { errorPanel.raise(title, details) }
    }
    // files set aside at start because they could not be read (the Health check lists them)
    Component.onCompleted: {
        const r = app.startupProblems()
        if (r.length)
            Qt.callLater(() => toast.show(r.length === 1 ? qsTr("%1 could not be read and was set aside. See Health check.").arg(r[0].file)
                                                         : qsTr("%1 files could not be read and were set aside. See Health check.").arg(r.length), "error"))
    }

    // ---------- rail ----------
    Rectangle {
        id: rail
        enabled: !help.open && !errorPanel.open && !games.modal && !titlesPage.modal     // Tab stays inside an open dialog
        readonly property bool o2gBox: true          // its texts stay inside it (test_backend TestTextScale)
        width: Math.round(200 * Math.min(Theme.textScale, 1.3))
        height: parent.height
        color: Theme.rail
        Rectangle { anchors.right: parent.right; width: 1; height: parent.height; color: Theme.line }

        Row {
            id: brand
            x: Theme.s16; y: Theme.s24
            spacing: Theme.s12
            Image {
                source: Qt.resolvedUrl("../packaging/open2gpu.svg")
                width: 28; height: 28
                sourceSize: Qt.size(56, 56)
                anchors.verticalCenter: parent.verticalCenter
            }
            Column {
                anchors.verticalCenter: parent.verticalCenter
                Txt { text: app.appName; font.pixelSize: Theme.fs15; font.weight: Font.DemiBold }
                Txt { text: qsTr("Version %1").arg(app.version); font.pixelSize: Theme.fs12; color: Theme.muted }
            }
        }

        Item {
            id: nav
            x: Theme.s8
            y: brand.y + brand.height + Theme.s32
            width: rail.width - 2 * Theme.s8
            height: win.pages.length * 40

            Rectangle {
                id: navSel
                width: nav.width; height: 36
                y: win.page * 40
                radius: Theme.radiusSmall
                color: Theme.raised
                Behavior on y { NumberAnimation { duration: Theme.mid; easing.type: Theme.easing } }
                Rectangle { x: 0; y: 10; width: 3; height: 16; radius: 1.5; color: Theme.accent }
            }
            Repeater {
                model: win.pages
                delegate: Item {
                    id: navItem
                    required property var modelData
                    required property int index
                    readonly property bool o2gControl: true
                    activeFocusOnTab: true
                    Accessible.role: Accessible.PageTab
                    Accessible.name: modelData.label
                    Accessible.description: qsTr("Ctrl+%1").arg(index + 1)
                        + (modelData.key === "live" && app.live.run && app.live.run.state === "running" ? qsTr(", a run is live") : "")
                        + (modelData.key === "games" && games.dirty ? qsTr(", unsaved changes") : "")
                    Accessible.selected: index === win.page
                    Accessible.focusable: true
                    Accessible.onPressAction: win.go(navItem.index)
                    Keys.onPressed: e => { if (e.key === Qt.Key_Return || e.key === Qt.Key_Enter || e.key === Qt.Key_Space) { win.go(navItem.index); e.accepted = true } }
                    FocusRing { target: navItem; inset: 0 }
                    y: index * 40
                    width: nav.width; height: 36
                    Rectangle {
                        anchors.fill: parent; radius: Theme.radiusSmall
                        color: Theme.hover
                        opacity: ma.containsMouse && index !== win.page ? 0.6 : 0
                        Behavior on opacity { NumberAnimation { duration: Theme.fast } }
                    }
                    Txt {
                        x: Theme.s16
                        anchors.verticalCenter: parent.verticalCenter
                        text: modelData.label
                        color: index === win.page ? Theme.text : Theme.sub
                        font.weight: index === win.page ? Font.Medium : Font.Normal
                        Behavior on color { ColorAnimation { duration: Theme.fast } }
                    }
                    Rectangle {
                        visible: modelData.key === "live" && app.live.run && app.live.run.state === "running"
                        anchors.right: parent.right; anchors.rightMargin: Theme.s12
                        anchors.verticalCenter: parent.verticalCenter
                        width: 8; height: 8; radius: 4; color: Theme.green
                    }
                    Rectangle {           // unsaved profile edits wait on the Games page
                        visible: modelData.key === "games" && games.dirty && index !== win.page
                        anchors.right: parent.right; anchors.rightMargin: Theme.s12
                        anchors.verticalCenter: parent.verticalCenter
                        width: 8; height: 8; radius: 4; color: Theme.amber
                    }
                    MouseArea {
                        id: ma
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: win.go(index)
                    }
                }
            }
        }

        // Help (F1): a quiet rail row above the GPU readings
        Item {
            id: keysItem
            objectName: "shortcutsButton"
            readonly property bool o2gControl: true
            readonly property string text: qsTr("Help and shortcuts")
            activeFocusOnTab: true
            Accessible.role: Accessible.Button
            Accessible.name: text
            Accessible.description: qsTr("F1")
            Accessible.focusable: true
            Accessible.onPressAction: help.open = true
            Keys.onPressed: e => { if (e.key === Qt.Key_Return || e.key === Qt.Key_Enter || e.key === Qt.Key_Space) { help.open = true; e.accepted = true } }
            x: Theme.s8
            anchors.bottom: gpuMini.top; anchors.bottomMargin: Theme.s12
            width: rail.width - 2 * Theme.s8; height: Math.max(32, keysLabel.height + Theme.s12)
            FocusRing { target: keysItem; inset: 0 }
            Rectangle {
                anchors.fill: parent; radius: Theme.radiusSmall
                color: Theme.hover
                opacity: keysMa.containsMouse ? 0.6 : 0
                Behavior on opacity { NumberAnimation { duration: Theme.fast } }
            }
            Txt { id: keysLabel; x: Theme.s16; anchors.verticalCenter: parent.verticalCenter; text: keysItem.text; font.pixelSize: Theme.fs12; color: Theme.sub
                  width: parent.width - x - keysHint.width - Theme.s12 - Theme.s8; wrapMode: Text.Wrap }
            Txt { id: keysHint; anchors.right: parent.right; anchors.rightMargin: Theme.s12; anchors.verticalCenter: parent.verticalCenter; text: qsTr("F1"); font.family: Theme.mono; font.pixelSize: Theme.fs12; color: Theme.muted }
            MouseArea { id: keysMa; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: help.open = true }
        }
        // One row per GPU. Each row sits at its own index (not placed by a Column): the list is replaced at every
        // sample, and a Column only places new rows at its next layout pass, so for a moment they overlapped.
        Item {
            id: gpuMini
            x: Theme.s16
            anchors.bottom: parent.bottom; anchors.bottomMargin: Theme.s16
            width: rail.width - 2 * Theme.s16
            readonly property int rowH: Math.ceil(miniFm.height)
            height: Math.max(0, app.gpus.length * (rowH + Theme.s4) - Theme.s4)
            FontMetrics { id: miniFm; font.family: Theme.mono; font.pixelSize: Theme.fs12 }
            Repeater {
                model: app.gpus
                delegate: Row {
                    required property var modelData
                    required property int index
                    y: index * (gpuMini.rowH + Theme.s4)
                    height: gpuMini.rowH
                    spacing: Theme.s8
                    Rectangle { width: 6; height: 6; radius: 3; color: Theme.gpuColor(modelData.index); anchors.verticalCenter: parent.verticalCenter }
                    Txt {
                        text: qsTr("GPU%1  %2").arg(modelData.index).arg(modelData.util_pct >= 0 ? qsTr("%1 %").arg(modelData.util_pct) : "—")
                        font.family: Theme.mono; font.pixelSize: Theme.fs12; color: Theme.muted
                    }
                }
            }
        }
    }

    // ---------- pages ----------
    Item {
        id: stage
        anchors.left: rail.right
        anchors.right: parent.right
        height: parent.height
        clip: true
        enabled: !help.open && !errorPanel.open

        property int shown: win.page
        opacity: 1
        SequentialAnimation {
            id: swap
            NumberAnimation { target: stage; property: "opacity"; to: 0; duration: Theme.reduced ? 0 : 90; easing.type: Theme.easing }
            ScriptAction { script: stage.shown = win.page }
            NumberAnimation { target: stage; property: "opacity"; to: 1; duration: Theme.mid; easing.type: Theme.easing }
        }

        GamesPage { id: games; anchors.fill: parent; visible: stage.shown === 0; replay: win.replay; active: stage.shown === 0; onLaunched: win.goKey("live") }
        LivePage { anchors.fill: parent; visible: stage.shown === 1; replay: win.replay; onStopRequested: app.stopRun() }
        RunsPage { anchors.fill: parent; visible: stage.shown === 2; replay: win.replay; onOpenLive: win.goKey("live") }
        TitlesPage { id: titlesPage; anchors.fill: parent; visible: stage.shown === 3; replay: win.replay }
        SettingsPage { anchors.fill: parent; visible: stage.shown === 4; replay: win.replay }
        HealthPage { anchors.fill: parent; visible: stage.shown === 5; replay: win.replay; active: stage.shown === 5 }
        GuidePage { anchors.fill: parent; visible: stage.shown === 6; replay: win.replay; active: stage.shown === 6 }
        ResultsPage { anchors.fill: parent; visible: stage.shown === 7; replay: win.replay }
    }

    HelpDialog { id: help; anchors.fill: parent; enabled: !errorPanel.open }
    ErrorPanel { id: errorPanel; anchors.fill: parent }
    Toast { id: toast; anchors.horizontalCenter: stage.horizontalCenter; y: win.height - height - Theme.s24 }
}
