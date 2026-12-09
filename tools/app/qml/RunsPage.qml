// SPDX-License-Identifier: MIT
import QtQuick
import QtQuick.Controls.Basic

// Past launches and the selected run's log.
Item {
    id: rp
    property int replay: 0
    property string sel: app.runs.length ? app.runs[0].id : ""
    property string logText: ""
    signal openLive()
    readonly property var cur: app.runs.find(r => r.id === sel) || null

    function reload() {
        logText = sel ? app.runLog(sel) : ""
        Qt.callLater(() => { const b = logView.ScrollBar.vertical; b.position = Math.max(0, 1 - b.size) })   // newest lines
    }
    onSelChanged: reload()
    onVisibleChanged: if (visible) reload()
    property string seenState: ""
    // reload the log when the selected run changes state (not every refresh, so scrolling stays put)
    Connections {
        target: app
        function onRunsChanged() {
            const st = rp.cur ? rp.cur.state + ":" + rp.cur.exit_code : ""
            if (rp.visible && st !== rp.seenState) { rp.seenState = st; rp.reload() }
        }
    }

    Item {
        id: listPane
        readonly property bool o2gBox: true
        width: 360; height: parent.height
        Txt { x: Theme.s24; y: Theme.s24; height: Theme.control; text: qsTr("Runs"); font.pixelSize: Theme.fs20; font.weight: Font.DemiBold }
        Txt {
            visible: app.runs.length === 0
            x: Theme.s24; y: 88; width: parent.width - 2 * Theme.s24; wrapMode: Text.Wrap
            text: qsTr("No runs yet. Each launch gets a folder with its command, variables, log and frame log.")
            color: Theme.muted; font.pixelSize: Theme.fs12
        }
        Flickable {
            id: fl
            y: 80; width: parent.width; height: parent.height - y
            contentHeight: col.height + Theme.s24
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            Column {
                id: col
                width: fl.width
                Repeater {
                    model: app.runs
                    delegate: FadeIn {
                        id: row
                        required property var modelData
                        required property int index
                        order: index; replay: rp.replay
                        width: col.width; height: Math.max(60, runCol.height + 24)      // grows when the subtitle wraps
                        readonly property bool on: rp.sel === modelData.id
                        readonly property bool o2gControl: true
                        activeFocusOnTab: true
                        Accessible.role: Accessible.ListItem
                        Accessible.name: modelData.profile_name
                        Accessible.description: runSub.text
                        Accessible.selected: row.on
                        Accessible.focusable: true
                        Accessible.onPressAction: rp.sel = row.modelData.id
                        Keys.onPressed: e => { if (e.key === Qt.Key_Return || e.key === Qt.Key_Enter || e.key === Qt.Key_Space) { rp.sel = row.modelData.id; e.accepted = true } }
                        FocusRing { target: row; inset: 6 }
                        Rectangle {
                            x: Theme.s8; width: parent.width - 2 * Theme.s8; height: parent.height - Theme.s4
                            radius: Theme.radiusSmall
                            color: row.on ? Theme.raised : (ma.containsMouse ? Theme.surface : "transparent")
                            Behavior on color { ColorAnimation { duration: Theme.fast } }
                        }
                        MouseArea { id: ma; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: rp.sel = row.modelData.id }
                        Rectangle {
                            x: Theme.s24; anchors.verticalCenter: parent.verticalCenter; anchors.verticalCenterOffset: -2
                            width: 8; height: 8; radius: 4
                            color: row.modelData.state === "running" ? Theme.green : ((row.modelData.guard_rc || 0) < 3 && (row.modelData.exit_code === 0 || row.modelData.state === "stopped") ? Theme.muted : Theme.red)
                        }
                        Column {
                            id: runCol
                            x: Theme.s24 + 20; anchors.verticalCenter: parent.verticalCenter; anchors.verticalCenterOffset: -2
                            width: parent.width - x - Theme.s24
                            spacing: Theme.s4
                            Txt { text: row.modelData.profile_name; font.weight: Font.Medium; width: parent.width; elide: Text.ElideRight }
                            Txt {
                                id: runSub
                                width: parent.width; wrapMode: Text.Wrap
                                color: Theme.muted; font.pixelSize: Theme.fs12
                                text: row.modelData.when + " · " + row.modelData.duration + " · "
                                      + (row.modelData.state === "running" ? qsTr("running") : row.modelData.state === "stopped" ? qsTr("stopped") : row.modelData.state === "refused" ? qsTr("not started") : qsTr("exit %1").arg(row.modelData.exit_code))
                                      + (row.modelData.guard_rc !== undefined && row.modelData.guard_rc !== null ? qsTr(" · guard %1").arg(row.modelData.guard_rc) : "")
                                      + (row.modelData.enabled ? qsTr(" · on") : qsTr(" · off"))
                            }
                        }
                    }
                }
            }
        }
    }
    Rectangle { x: listPane.width; width: 1; height: parent.height; color: Theme.line }

    Txt {
        visible: app.runs.length === 0
        x: listPane.width + 1 + (parent.width - listPane.width - 1 - width) / 2
        anchors.verticalCenter: parent.verticalCenter
        width: Math.min(implicitWidth, parent.width - listPane.width - 1 - 2 * Theme.s24)    // wraps in a narrow window
        wrapMode: Text.Wrap; horizontalAlignment: Text.AlignHCenter
        text: qsTr("A run's result and log show here after the first launch.")
        color: Theme.muted
    }
    Txt {
        visible: rp.cur === null && app.runs.length > 0
        x: listPane.width + 1 + (parent.width - listPane.width - 1 - width) / 2
        anchors.verticalCenter: parent.verticalCenter
        text: qsTr("Select a run to see its log.")
        color: Theme.muted
    }
    Item {
        x: listPane.width + 1
        width: parent.width - x; height: parent.height
        visible: rp.cur !== null
        Item {
            id: head
            x: Theme.s24; y: Theme.s24
            width: parent.width - 2 * Theme.s24; height: Math.max(Theme.control, btns.height)
            // the run id sits here when it fits, else first in the result strip below
            readonly property bool idFits: runId.implicitWidth <= width - btns.width - Theme.s16
            Txt { id: runId; visible: head.idFits; text: rp.cur ? rp.cur.id : ""; font.family: Theme.mono; font.pixelSize: Theme.fs12; color: Theme.sub; anchors.verticalCenter: parent.verticalCenter }
            Flow {
                // one row at the right; on two or more rows when the buttons are wider than the column (larger text)
                id: btns
                anchors.right: parent.right
                spacing: Theme.s8
                width: Math.min(head.width, oneRow)
                readonly property real oneRow: {
                    let w = 0, n = 0
                    for (let i = 0; i < children.length; i++)
                        if (children[i].visible && children[i].implicitWidth > 0) { w += children[i].implicitWidth; n++ }
                    return w + Math.max(0, n - 1) * spacing
                }
                Btn { text: qsTr("Show in Live"); kind: "quiet"; onClicked: { app.showRun(rp.sel); rp.openLive() } }
                Btn {
                    text: qsTr("Export report"); kind: "quiet"
                    enabled: rp.cur !== null && rp.cur.state !== "running"
                    onClicked: app.exportReport(rp.sel)
                }
                Btn { text: qsTr("Open folder"); onClicked: app.openFolder(rp.cur.dir) }
            }
        }
        // result of the selected run
        Flow {
            id: facts
            readonly property var fs: rp.cur && rp.cur.frame_summary ? rp.cur.frame_summary : ({})
            readonly property bool stopRc: rp.cur !== null && (rp.cur.guard_rc || 0) >= 3
            x: Theme.s24; y: head.y + head.height + Theme.s12
            width: parent.width - 2 * Theme.s24
            spacing: Theme.s8
            Txt { visible: !head.idFits; width: facts.width; height: 22; verticalAlignment: Text.AlignVCenter
                  text: rp.cur ? rp.cur.id : ""; font.family: Theme.mono; font.pixelSize: Theme.fs12; color: Theme.sub; elide: Text.ElideMiddle }
            Chip {
                maxWidth: facts.width
                text: !rp.cur ? "" : rp.cur.state === "running" ? qsTr("Running") : rp.cur.state === "stopped" ? qsTr("Stopped")
                      : rp.cur.state === "refused" ? qsTr("Not started") : (rp.cur.exit_code === 0 ? qsTr("Finished") : qsTr("Failed · exit %1").arg(rp.cur.exit_code))
                tint: !rp.cur ? Theme.muted : rp.cur.state === "running" ? Theme.green
                      : (rp.cur.state === "refused" || (rp.cur.state !== "stopped" && rp.cur.exit_code !== 0)) ? Theme.red : Theme.muted
            }
            Chip { maxWidth: facts.width; visible: !!rp.cur && rp.cur.state !== "refused"; text: rp.cur ? rp.cur.duration : ""; tint: Theme.muted }
            Chip { maxWidth: facts.width; visible: !!rp.cur && rp.cur.guard_rc !== undefined && rp.cur.guard_rc !== null
                   text: rp.cur ? (facts.stopRc ? qsTr("GPU guard STOP (rc %1)").arg(rp.cur.guard_rc) : qsTr("guard rc %1").arg(rp.cur.guard_rc)) : ""
                   tint: facts.stopRc ? Theme.red : (rp.cur && rp.cur.guard_rc === 2 ? Theme.amber : Theme.green) }
            Chip { maxWidth: facts.width; visible: !!rp.cur && !!rp.cur.refused; text: rp.cur && rp.cur.refused ? rp.cur.refused : ""; tint: Theme.red }
            Chip { maxWidth: facts.width; visible: facts.fs.avg_fps !== undefined
                   text: facts.fs.avg_fps !== undefined ? qsTr("%1 frames · %2 FPS avg · 1% low %3 · worst %4 ms").arg(facts.fs.frames)
                         .arg(facts.fs.avg_fps.toFixed(1)).arg(facts.fs.low1_fps.toFixed(1)).arg(facts.fs.max_ms.toFixed(1)) : ""
                   tint: Theme.accent }
            Chip { maxWidth: facts.width; visible: (facts.fs.share || []).length > 1
                   text: (facts.fs.share || []).map(x => qsTr("GPU%1 %2%").arg(x.gpu).arg(Math.round(x.pct))).join(" / ")
                   tint: Theme.gpu1 }
            Txt { visible: !!rp.cur && !!rp.cur.pacer_result; width: facts.width; height: 22; verticalAlignment: Text.AlignVCenter
                  text: rp.cur && rp.cur.pacer_result ? qsTr("Render build: %1").arg(rp.cur.pacer_result) : ""
                  font.family: Theme.mono; font.pixelSize: Theme.fs12; color: Theme.sub; elide: Text.ElideRight }
        }
        Rectangle {
            x: Theme.s24; y: facts.y + facts.height + Theme.s16
            width: parent.width - 2 * Theme.s24
            height: parent.height - y - Theme.s24
            radius: Theme.radius
            color: Theme.surface
            border.width: 1; border.color: logArea.activeFocus ? Theme.accent : Theme.line     // keyboard focus shows here
            ScrollView {
                id: logView
                anchors.fill: parent
                anchors.margins: 1
                TextArea {
                    id: logArea
                    // reachable with Tab, so the log can be read and scrolled with the keyboard (arrows, Page Up/Down)
                    readonly property bool o2gControl: true
                    readonly property bool o2gOwnFocusBorder: true
                    Accessible.name: qsTr("Run log")
                    Accessible.description: qsTr("Read-only. Arrow keys and Page Up or Page Down scroll it.")
                    readOnly: true
                    text: rp.logText
                    // long lines (paths) wrap: nothing is cut off at the right edge
                    width: logView.availableWidth
                    wrapMode: TextEdit.Wrap
                    font.family: Theme.mono
                    font.pixelSize: Theme.fs12
                    color: Theme.sub
                    selectByMouse: true
                    selectionColor: Theme.accent
                    padding: Theme.s16
                    background: null
                }
            }
        }
    }
}
