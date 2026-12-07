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
        width: 360; height: parent.height
        Txt { x: Theme.s24; y: Theme.s24; height: Theme.control; text: "Runs"; font.pixelSize: Theme.fs20; font.weight: Font.DemiBold }
        Txt {
            visible: app.runs.length === 0
            x: Theme.s24; y: 88; width: parent.width - 2 * Theme.s24; wrapMode: Text.Wrap
            text: "No runs yet. Each launch gets a folder with its command, variables, log and frame log."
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
                        width: col.width; height: 60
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
                            x: Theme.s24 + 20; anchors.verticalCenter: parent.verticalCenter; anchors.verticalCenterOffset: -2
                            width: parent.width - x - Theme.s24
                            spacing: Theme.s4
                            Txt { text: row.modelData.profile_name; font.weight: Font.Medium; width: parent.width; elide: Text.ElideRight }
                            Txt {
                                id: runSub
                                width: parent.width; elide: Text.ElideRight
                                color: Theme.muted; font.pixelSize: Theme.fs12
                                text: row.modelData.when + " · " + row.modelData.duration + " · "
                                      + (row.modelData.state === "running" ? "running" : row.modelData.state === "stopped" ? "stopped" : row.modelData.state === "refused" ? "not started" : "exit " + row.modelData.exit_code)
                                      + (row.modelData.guard_rc !== undefined && row.modelData.guard_rc !== null ? " · guard " + row.modelData.guard_rc : "")
                                      + (row.modelData.enabled ? " · on" : " · off")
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
        text: "A run's result and log show here after the first launch."
        color: Theme.muted
    }
    Txt {
        visible: rp.cur === null && app.runs.length > 0
        x: listPane.width + 1 + (parent.width - listPane.width - 1 - width) / 2
        anchors.verticalCenter: parent.verticalCenter
        text: "Select a run to see its log."
        color: Theme.muted
    }
    Item {
        x: listPane.width + 1
        width: parent.width - x; height: parent.height
        visible: rp.cur !== null
        Item {
            id: head
            x: Theme.s24; y: Theme.s24
            width: parent.width - 2 * Theme.s24; height: Theme.control
            // the run id sits here when it fits, else first in the result strip below
            readonly property bool idFits: runId.implicitWidth <= width - btns.width - Theme.s16
            Txt { id: runId; visible: head.idFits; text: rp.cur ? rp.cur.id : ""; font.family: Theme.mono; font.pixelSize: Theme.fs12; color: Theme.sub; anchors.verticalCenter: parent.verticalCenter }
            Row {
                id: btns
                anchors.right: parent.right
                spacing: Theme.s8
                Btn { text: "Show in Live"; kind: "quiet"; onClicked: { app.showRun(rp.sel); rp.openLive() } }
                Btn {
                    text: "Export report"; kind: "quiet"
                    enabled: rp.cur !== null && rp.cur.state !== "running"
                    onClicked: app.exportReport(rp.sel)
                }
                Btn { text: "Open folder"; onClicked: app.openFolder(rp.cur.dir) }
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
                text: !rp.cur ? "" : rp.cur.state === "running" ? "Running" : rp.cur.state === "stopped" ? "Stopped"
                      : rp.cur.state === "refused" ? "Not started" : (rp.cur.exit_code === 0 ? "Finished" : "Failed · exit " + rp.cur.exit_code)
                tint: !rp.cur ? Theme.muted : rp.cur.state === "running" ? Theme.green
                      : (rp.cur.state === "refused" || (rp.cur.state !== "stopped" && rp.cur.exit_code !== 0)) ? Theme.red : Theme.muted
            }
            Chip { visible: !!rp.cur && rp.cur.state !== "refused"; text: rp.cur ? rp.cur.duration : ""; tint: Theme.muted }
            Chip { visible: !!rp.cur && rp.cur.guard_rc !== undefined && rp.cur.guard_rc !== null
                   text: rp.cur ? (facts.stopRc ? "GPU guard STOP (rc " + rp.cur.guard_rc + ")" : "guard rc " + rp.cur.guard_rc) : ""
                   tint: facts.stopRc ? Theme.red : (rp.cur && rp.cur.guard_rc === 2 ? Theme.amber : Theme.green) }
            Chip { visible: !!rp.cur && !!rp.cur.refused; text: rp.cur && rp.cur.refused ? rp.cur.refused : ""; tint: Theme.red }
            Chip { visible: facts.fs.avg_fps !== undefined
                   text: facts.fs.avg_fps !== undefined ? facts.fs.frames + " frames · " + facts.fs.avg_fps.toFixed(1) + " FPS avg · 1% low "
                         + facts.fs.low1_fps.toFixed(1) + " · worst " + facts.fs.max_ms.toFixed(1) + " ms" : ""
                   tint: Theme.accent }
            Chip { visible: (facts.fs.share || []).length > 1
                   text: (facts.fs.share || []).map(x => "GPU" + x.gpu + " " + Math.round(x.pct) + "%").join(" / ")
                   tint: Theme.gpu1 }
            Txt { visible: !!rp.cur && !!rp.cur.pacer_result; width: facts.width; height: 22; verticalAlignment: Text.AlignVCenter
                  text: rp.cur && rp.cur.pacer_result ? "Render build: " + rp.cur.pacer_result : ""
                  font.family: Theme.mono; font.pixelSize: Theme.fs12; color: Theme.sub; elide: Text.ElideRight }
        }
        Rectangle {
            x: Theme.s24; y: facts.y + facts.height + Theme.s16
            width: parent.width - 2 * Theme.s24
            height: parent.height - y - Theme.s24
            radius: Theme.radius
            color: Theme.surface
            border.width: 1; border.color: Theme.line
            ScrollView {
                id: logView
                anchors.fill: parent
                anchors.margins: 1
                TextArea {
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
