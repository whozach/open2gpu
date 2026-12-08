// SPDX-License-Identifier: MIT
import QtQuick

// Setup guide (first start): the steps to get Open2GPU running and what the app sees for each, now.
// Read-only: files and sysfs, no GPU call. What it cannot know says "not measured".
Item {
    id: gp
    objectName: "guide"
    property int replay: 0
    property bool active: false
    property var res: app.setupGuide()
    function refresh() { res = app.setupGuide() }
    function tint(st) {
        return st === "ok" ? Theme.green : st === "error" ? Theme.red : st === "warn" || st === "paused" ? Theme.amber : Theme.muted
    }
    function word(st) {
        return st === "ok" ? qsTr("Done") : st === "error" ? qsTr("To fix") : st === "warn" ? qsTr("To check") : st === "paused" ? qsTr("Paused") : qsTr("Info")
    }
    onActiveChanged: if (active) refresh()
    Connections { target: app; function onSettingsChanged() { gp.refresh() } function onProfilesChanged() { gp.refresh() } }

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
                order: 0; replay: gp.replay
                width: body.width; height: head.height
                Item {
                    id: head
                    width: parent.width; height: 56
                    Column {
                        anchors.verticalCenter: parent.verticalCenter
                        width: parent.width - btns.width - Theme.s16
                        spacing: Theme.s4
                        Txt { text: qsTr("Setup guide"); font.pixelSize: Theme.fs20; font.weight: Font.DemiBold }
                        Txt {
                            width: parent.width; wrapMode: Text.Wrap
                            text: qsTr("What Open2GPU needs, step by step. This page only reads system information; it starts nothing and changes nothing.")
                            color: Theme.muted; font.pixelSize: Theme.fs12
                        }
                    }
                    Row {
                        id: btns
                        anchors.right: parent.right; anchors.verticalCenter: parent.verticalCenter
                        spacing: Theme.s8
                        Btn { text: qsTr("Health check"); kind: "quiet"; onClicked: app.showPage("health") }
                        Btn { objectName: "guideRefresh"; text: qsTr("Check again"); onClicked: gp.refresh() }
                    }
                }
            }

            // anti-cheat first: the README's warning, before any step (first start opens this page)
            FadeIn {
                order: 1; replay: gp.replay
                width: body.width; height: acCard.height
                Card {
                    id: acCard
                    objectName: "guideAnticheat"
                    width: parent.width; height: acCol.height + 2 * Theme.s12
                    border.color: Theme.amber
                    Column {
                        id: acCol
                        x: Theme.s16; y: Theme.s12
                        width: parent.width - 2 * Theme.s16
                        spacing: Theme.s4
                        Txt { text: qsTr("Do not use Open2GPU with games that have anti-cheat"); color: Theme.amber; font.weight: Font.Medium }
                        Txt {
                            width: parent.width; wrapMode: Text.Wrap
                            text: qsTr("Anti-cheat systems may treat modified graphics DLLs or extra Vulkan layers as tampering. The game may refuse to start, remove you from a match, or your account may be banned. Open2GPU does not hide from, spoof or bypass anti-cheat.")
                            color: Theme.sub; font.pixelSize: Theme.fs12
                        }
                        Txt {
                            width: parent.width; wrapMode: Text.Wrap
                            text: qsTr("The app refuses a game when it finds known anti-cheat files next to it, but it goes by file and folder names and can miss one: a game that is not refused is not known to be safe.")
                            color: Theme.sub; font.pixelSize: Theme.fs12
                        }
                    }
                }
            }

            // GPU_STOP: everything that would touch a GPU is paused
            FadeIn {
                order: 1; replay: gp.replay
                visible: gp.res.paused === true
                width: body.width; height: visible ? stopCard.height : 0
                Card {
                    id: stopCard
                    objectName: "guidePaused"
                    width: parent.width; height: stopRow.height + 2 * Theme.s12
                    border.color: Theme.amber
                    Row {
                        id: stopRow
                        x: Theme.s16; y: Theme.s12
                        width: parent.width - 2 * Theme.s16
                        spacing: Theme.s12
                        Chip { text: qsTr("GPU work paused"); tint: Theme.amber; anchors.verticalCenter: parent.verticalCenter }
                        Txt {
                            width: parent.width - 150 - Theme.s12; wrapMode: Text.Wrap
                            anchors.verticalCenter: parent.verticalCenter
                            text: qsTr("A stop file exists: no run starts and this page does not read the GPU links. The other steps still show.")
                            color: Theme.sub; font.pixelSize: Theme.fs12
                        }
                    }
                }
            }

            // GPU1_IN_VM: GPU1 belongs to a virtual machine; nothing of it is read
            FadeIn {
                order: 1; replay: gp.replay
                visible: gp.res.gpu1_in_vm === true
                width: body.width; height: visible ? vmCard.height : 0
                Card {
                    id: vmCard
                    objectName: "guideGpu1Vm"
                    width: parent.width; height: vmRow.height + 2 * Theme.s12
                    border.color: Theme.amber
                    Row {
                        id: vmRow
                        x: Theme.s16; y: Theme.s12
                        width: parent.width - 2 * Theme.s16
                        spacing: Theme.s12
                        Chip { id: vmChip; text: qsTr("GPU1 in a VM"); tint: Theme.amber; anchors.verticalCenter: parent.verticalCenter }
                        Txt {
                            width: parent.width - vmChip.width - Theme.s12; wrapMode: Text.Wrap
                            anchors.verticalCenter: parent.verticalCenter
                            text: qsTr("The second card is marked as used by a virtual machine. No game starts, and this page reads nothing of that card until the marker file is deleted.")
                            color: Theme.sub; font.pixelSize: Theme.fs12
                        }
                    }
                }
            }

            Column {
              width: body.width
              spacing: Theme.s12
              Repeater {
                model: gp.res.steps
                delegate: FadeIn {
                    id: step
                    required property var modelData
                    required property int index
                    order: index + 2; replay: gp.replay
                    width: body.width; height: card.height
                    Card {
                        id: card
                        width: parent.width
                        height: sc.height + 2 * Theme.s16
                        // step number in a ring tinted by the state
                        Rectangle {
                            x: Theme.s16; y: Theme.s16
                            width: 24; height: 24; radius: 12
                            color: "transparent"
                            border.width: 1.5; border.color: gp.tint(step.modelData.state)
                            Txt { anchors.centerIn: parent; text: step.index + 1; font.pixelSize: Theme.fs12; color: gp.tint(step.modelData.state) }
                        }
                        Column {
                            id: sc
                            x: Theme.s16 + 24 + Theme.s16; y: Theme.s16
                            width: parent.width - x - Theme.s16 - (act.visible ? act.width + Theme.s12 : 0)
                            spacing: Theme.s4
                            Row {
                                spacing: Theme.s8
                                Txt { id: stepTitle; text: step.modelData.title; font.weight: Font.Medium }
                                Txt { text: gp.word(step.modelData.state); color: gp.tint(step.modelData.state); font.pixelSize: Theme.fs12; anchors.baseline: stepTitle.baseline }
                            }
                            Txt { width: parent.width; wrapMode: Text.Wrap; text: step.modelData.text; color: Theme.sub; font.pixelSize: Theme.fs12 }
                            Txt {
                                visible: step.modelData.fix !== ""
                                width: parent.width; wrapMode: Text.Wrap
                                text: qsTr("What to do: %1").arg(step.modelData.fix)
                                color: step.modelData.state === "error" ? Theme.red : Theme.amber; font.pixelSize: Theme.fs12
                            }
                        }
                        Btn {
                            id: act
                            visible: step.modelData.action !== "" && (step.modelData.state !== "ok" || step.modelData.action === "games")
                            anchors.right: parent.right; anchors.rightMargin: Theme.s16; y: Theme.s12
                            kind: "quiet"
                            text: step.modelData.action === "games" ? qsTr("Go to Games") : qsTr("Open Settings")
                            onClicked: app.showPage(step.modelData.action)
                        }
                    }
                }
              }
            }
        }
    }
}
