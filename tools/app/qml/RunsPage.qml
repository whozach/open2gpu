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
                                width: parent.width; elide: Text.ElideRight
                                color: Theme.muted; font.pixelSize: Theme.fs12
                                text: row.modelData.when + " · " + row.modelData.duration + " · "
                                      + (row.modelData.state === "running" ? "running" : row.modelData.state === "stopped" ? "stopped" : row.modelData.state === "refused" ? "guard refused" : "exit " + row.modelData.exit_code)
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
            Txt { text: rp.cur ? rp.cur.id : ""; font.family: Theme.mono; font.pixelSize: Theme.fs12; color: Theme.sub; anchors.verticalCenter: parent.verticalCenter; width: parent.width - btns.width - Theme.s16; elide: Text.ElideMiddle }
            Row {
                id: btns
                anchors.right: parent.right
                spacing: Theme.s8
                Btn { text: "Show in Live"; kind: "quiet"; onClicked: { app.showRun(rp.sel); rp.openLive() } }
                Btn { text: "Open folder"; onClicked: app.openFolder(rp.cur.dir) }
            }
        }
        Rectangle {
            x: Theme.s24; y: head.y + head.height + Theme.s16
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
                    wrapMode: TextEdit.NoWrap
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
