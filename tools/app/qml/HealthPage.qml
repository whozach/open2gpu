// SPDX-License-Identifier: MIT
import QtQuick

// Health check: is this machine ready? Read-only (files and sysfs; no GPU call). First run opens the Setup guide instead.
Item {
    id: hp
    property int replay: 0
    property bool active: false
    property var res: app.healthCheck()
    function refresh() { res = app.healthCheck() }
    function word(st) {
        return st === "ok" ? qsTr("OK") : st === "error" ? qsTr("To fix") : st === "warn" ? qsTr("To check") : qsTr("Info")
    }
    function tint(st) { return st === "ok" ? Theme.green : st === "error" ? Theme.red : st === "warn" ? Theme.amber : Theme.muted }
    onActiveChanged: if (active) refresh()
    Connections { target: app; function onSettingsChanged() { hp.refresh() } }

    Flickable {
        anchors.fill: parent
        contentHeight: body.height + 2 * Theme.s24
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        Column {
            id: body
            x: Theme.s32; y: Theme.s24
            width: Math.min(760, parent.width - 2 * Theme.s32)
            spacing: Theme.s24

            FadeIn {
                order: 0; replay: hp.replay
                width: body.width; height: head.height
                Item {
                    id: head
                    width: parent.width; height: Math.max(56, headText.height, btns.height)
                    Column {
                        id: headText
                        anchors.verticalCenter: parent.verticalCenter
                        width: parent.width - btns.width - Theme.s16
                        spacing: Theme.s4
                        Txt { text: qsTr("Health check"); font.pixelSize: Theme.fs20; font.weight: Font.DemiBold }
                        Txt {
                            width: parent.width; wrapMode: Text.Wrap
                            text: qsTr("What Open2GPU needs on this machine. This page only reads system information; it starts nothing and changes nothing.")
                            color: Theme.muted; font.pixelSize: Theme.fs12
                        }
                    }
                    Row {
                        id: btns
                        anchors.right: parent.right; anchors.verticalCenter: parent.verticalCenter
                        spacing: Theme.s8
                        Btn { text: qsTr("Open Settings"); kind: "quiet"; onClicked: app.showPage("settings") }
                        Btn { objectName: "healthRefresh"; text: qsTr("Check again"); onClicked: hp.refresh() }
                    }
                }
            }

            // anti-cheat, as on the Setup guide: the one risk no check here can rule out
            FadeIn {
                order: 1; replay: hp.replay
                width: body.width; height: hpAc.height
                AntiCheatCard { id: hpAc; objectName: "healthAnticheat"; width: parent.width }
            }

            FadeIn {
                order: 1; replay: hp.replay
                width: body.width; height: sumCard.height
                Card {
                    id: sumCard
                    width: parent.width; height: 52
                    border.color: hp.res.state === "error" ? Theme.red : hp.res.state === "warn" ? Theme.amber : Theme.line
                    Behavior on border.color { ColorAnimation { duration: Theme.mid } }
                    Row {
                        x: Theme.s16; anchors.verticalCenter: parent.verticalCenter
                        spacing: Theme.s12
                        Rectangle { width: 8; height: 8; radius: 4; color: hp.tint(hp.res.state); anchors.verticalCenter: parent.verticalCenter }
                        Txt { text: hp.res.summary; font.weight: Font.Medium }
                    }
                }
            }

            FadeIn {
                order: 2; replay: hp.replay
                width: body.width; height: listCard.height
                Card {
                    id: listCard
                    width: parent.width
                    height: listCol.height + 2 * Theme.s8
                    Column {
                        id: listCol
                        y: Theme.s8
                        width: parent.width
                        Repeater {
                            model: hp.res.checks
                            delegate: Item {
                                id: row
                                required property var modelData
                                required property int index
                                width: listCol.width
                                height: rc.height + 2 * Theme.s12
                                Rectangle {
                                    visible: row.index > 0
                                    x: Theme.s16; width: parent.width - 2 * Theme.s16; height: 1; color: Theme.line
                                }
                                Rectangle {
                                    x: Theme.s16; y: Theme.s12 + 6
                                    width: 8; height: 8; radius: 4
                                    color: hp.tint(row.modelData.state)
                                }
                                Column {
                                    id: rc
                                    x: Theme.s16 + 8 + Theme.s12; y: Theme.s12
                                    width: parent.width - x - Theme.s16
                                    spacing: Theme.s4
                                    Row {                     // the state as a word too, not only the dot's colour
                                        width: parent.width; spacing: Theme.s8
                                        Txt { id: rowTitle; text: row.modelData.title; font.weight: Font.Medium; width: Math.min(implicitWidth, parent.width - rowWord.width - Theme.s8); elide: Text.ElideRight }
                                        Txt {
                                            id: rowWord
                                            text: hp.word(row.modelData.state)
                                            color: hp.tint(row.modelData.state); font.pixelSize: Theme.fs12
                                            anchors.baseline: rowTitle.baseline
                                        }
                                    }
                                    Txt {
                                        text: row.modelData.text; width: parent.width; wrapMode: Text.Wrap
                                        color: Theme.sub; font.pixelSize: Theme.fs12
                                    }
                                    Txt {
                                        visible: row.modelData.fix !== ""
                                        text: qsTr("What to do: %1").arg(row.modelData.fix)
                                        width: parent.width; wrapMode: Text.Wrap
                                        color: row.modelData.state === "error" ? Theme.red : Theme.amber
                                        font.pixelSize: Theme.fs12
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
