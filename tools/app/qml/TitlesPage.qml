// SPDX-License-Identifier: MIT
import QtQuick
import QtQuick.Dialogs

// Title profiles: the render build's per-game decision (two GPUs allowed, refused or untested; copy budget; rules;
// the detection run behind it). Read-only list (o2gapp/titles.py, format: docs/title-profiles.md). Import replaces
// the app's copy only after the user confirms; nothing starts.
Item {
    id: tp
    property int replay: 0
    readonly property var tl: app.titles
    readonly property var list: tl.titles || []
    readonly property var sum: tl.summary || ({})
    readonly property bool modal: importDlg.open

    function line(e) { return e.match.exe + " · " + Theme.titleDetails(e) }

    FileDialog {
        id: openDialog
        title: qsTr("Import title profiles")
        nameFilters: [qsTr("Open2GPU title profiles (*.json)"), qsTr("All files (*)")]
        onAccepted: importDlg.show(selectedFile.toString())
    }
    FileDialog {
        id: saveDialog
        title: qsTr("Export the title profiles")
        fileMode: FileDialog.SaveFile
        nameFilters: [qsTr("Open2GPU title profiles (*.json)")]
        onAccepted: app.exportTitles(selectedFile.toString())
    }

    Flickable {
        id: flick
        anchors.fill: parent
        enabled: !importDlg.open                 // keeps Tab inside the dialog
        contentHeight: body.height + 2 * Theme.s24
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        Column {
            id: body
            x: Theme.s32; y: Theme.s24
            width: Math.min(760, parent.width - 2 * Theme.s32)
            spacing: Theme.s24

            FadeIn {
                order: 0; replay: tp.replay
                width: body.width; height: head.height
                Item {
                    id: head
                    width: parent.width; height: Math.max(56, headCol.height)
                    Column {
                        id: headCol
                        anchors.verticalCenter: parent.verticalCenter
                        width: parent.width - btns.width - Theme.s16
                        spacing: Theme.s4
                        Txt { text: qsTr("Title profiles"); width: parent.width; wrapMode: Text.Wrap; font.pixelSize: Theme.fs20; font.weight: Font.DemiBold }
                        Txt {
                            width: parent.width; wrapMode: Text.Wrap
                            text: qsTr("Which games the render build may split across both GPUs. A refused or untested game still starts, on one GPU. Read-only: the app never changes an entry and has no override.")
                            color: Theme.muted; font.pixelSize: Theme.fs12
                        }
                    }
                    Row {
                        id: btns
                        anchors.right: parent.right; anchors.verticalCenter: parent.verticalCenter
                        spacing: Theme.s8
                        Btn {
                            objectName: "titlesExport"
                            text: qsTr("Export"); kind: "quiet"
                            enabled: tp.list.length > 0
                            hint: qsTr("Save the title profiles as a file")
                            onClicked: { saveDialog.selectedFile = app.titlesExportSuggestion(); saveDialog.open() }
                        }
                        Btn {
                            objectName: "titlesImport"
                            text: qsTr("Import"); kind: "primary"
                            hint: qsTr("Check a title profile file, then replace this list with it")
                            onClicked: openDialog.open()
                        }
                    }
                }
            }

            // the saved copy cannot be read
            FadeIn {
                order: 1; replay: tp.replay
                visible: !!tp.tl.error
                width: body.width; height: errCard.height
                Card {
                    id: errCard
                    width: parent.width; height: errTxt.height + 2 * Theme.s16
                    border.color: Theme.red
                    Txt {
                        id: errTxt
                        objectName: "titlesError"
                        x: Theme.s16; y: Theme.s16; width: parent.width - 2 * Theme.s16; wrapMode: Text.Wrap
                        text: tp.tl.error || ""; color: Theme.red
                    }
                }
            }

            // summary, or how to get the file
            FadeIn {
                order: 1; replay: tp.replay
                width: body.width; height: sumCard.height
                Card {
                    id: sumCard
                    width: parent.width; height: sumCol.height + 2 * Theme.s16
                    Column {
                        id: sumCol
                        x: Theme.s16; y: Theme.s16; width: parent.width - 2 * Theme.s16
                        spacing: Theme.s8
                        Txt {
                            objectName: "titlesSummary"
                            width: parent.width; wrapMode: Text.Wrap; font.weight: Font.Medium
                            text: tp.list.length === 0 ? qsTr("No title profiles yet")
                                  : (tp.list.length === 1 ? qsTr("1 title") : qsTr("%1 titles").arg(tp.list.length))
                                    + " · " + qsTr("%1 allowed").arg(tp.sum.allowed || 0)
                                    + " · " + qsTr("%1 refused").arg(tp.sum.refused || 0)
                                    + " · " + qsTr("%1 untested").arg(tp.sum.untested || 0)
                        }
                        Txt {
                            width: parent.width; wrapMode: Text.Wrap; color: Theme.sub; font.pixelSize: Theme.fs12
                            text: tp.list.length === 0
                                  ? qsTr("Import the title profile file that comes with the render build. Until then every game counts as untested and starts on one GPU.")
                                  : qsTr("Games match an entry by their .exe file name (case ignored). A two-GPU launch gets only this file's path; the render build reads the entries itself.")
                        }
                    }
                }
            }

            FadeIn {
                order: 2; replay: tp.replay
                visible: tp.list.length > 0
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
                            model: tp.list
                            delegate: Item {
                                id: row
                                required property var modelData
                                required property int index
                                readonly property bool o2gControl: true
                                width: listCol.width
                                height: rc.height + 2 * Theme.s12
                                activeFocusOnTab: true
                                Accessible.role: Accessible.ListItem
                                Accessible.name: modelData.name + ": " + Theme.titleWord(modelData.afr)
                                Accessible.description: tp.line(modelData) + (modelData.reason ? ". " + modelData.reason : "")
                                                        + (modelData.notes ? ". " + modelData.notes : "")
                                Accessible.focusable: true
                                FocusRing { target: row; inset: 4 }
                                Rectangle {
                                    visible: row.index > 0
                                    x: Theme.s16; width: parent.width - 2 * Theme.s16; height: 1; color: Theme.line
                                }
                                Rectangle {
                                    x: Theme.s16; y: Theme.s12 + 6
                                    width: 8; height: 8; radius: 4
                                    color: Theme.titleTint(row.modelData.afr)
                                }
                                Column {
                                    id: rc
                                    x: Theme.s16 + 8 + Theme.s12; y: Theme.s12
                                    width: parent.width - x - Theme.s16
                                    spacing: Theme.s4
                                    Row {                 // the state as a word too, not only the dot's colour
                                        width: parent.width; spacing: Theme.s8
                                        Txt { id: rowName; text: row.modelData.name; font.weight: Font.Medium; width: Math.min(implicitWidth, parent.width - rowWord.width - Theme.s8); elide: Text.ElideRight }
                                        Txt {
                                            id: rowWord
                                            text: Theme.titleWord(row.modelData.afr)
                                            color: Theme.titleTint(row.modelData.afr); font.pixelSize: Theme.fs12
                                            anchors.baseline: rowName.baseline
                                        }
                                    }
                                    Txt { text: tp.line(row.modelData); width: parent.width; wrapMode: Text.Wrap; color: Theme.sub; font.pixelSize: Theme.fs12 }
                                    Txt {
                                        visible: !!row.modelData.reason
                                        text: qsTr("Starts on one GPU: %1").arg(row.modelData.reason)
                                        width: parent.width; wrapMode: Text.Wrap
                                        color: Theme.amber; font.pixelSize: Theme.fs12
                                    }
                                    Txt {
                                        visible: !!row.modelData.notes
                                        text: row.modelData.notes; width: parent.width; wrapMode: Text.Wrap
                                        color: Theme.muted; font.pixelSize: Theme.fs12
                                    }
                                }
                            }
                        }
                    }
                }
            }

            FadeIn {
                order: 3; replay: tp.replay
                visible: !!tp.tl.file
                width: body.width; height: fileTxt.height
                Txt {
                    id: fileTxt
                    width: parent.width; elide: Text.ElideMiddle
                    text: qsTr("Saved in %1").arg(tp.tl.file || ""); color: Theme.muted; font.pixelSize: Theme.fs12
                }
            }
        }
    }

    TitlesImportDialog { id: importDlg; anchors.fill: parent }
}
