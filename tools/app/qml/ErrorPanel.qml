// SPDX-License-Identifier: MIT
import QtQuick

// Shown over the window when an uncaught Python or QML error happens (o2gapp/errors.py logs it):
// what happened in one line, the details on request, Save diagnostics, Copy details, Keep using, Quit.
// Saved profiles and settings are written whole or not at all, so an error never leaves half a file.
Rectangle {
    id: ep
    objectName: "errorPanel"
    property bool open: false
    property string title: ""
    property string details: ""
    property int count: 0                 // errors since the panel was last closed
    property bool showDetails: false
    property var diag: ({})
    property Item back: null

    function raise(t, d) {
        count++
        if (!open) {
            title = t; details = d; showDetails = false; diag = ({})
            open = true
        }
    }
    function close() { open = false; count = 0 }

    onOpenChanged: {
        if (open) {
            back = Window.activeFocusItem
            saveBtn.forceActiveFocus()
        } else {
            const b = back
            back = null
            if (b) Qt.callLater(() => { if (b.visible && b.enabled) b.forceActiveFocus() })
        }
    }
    // Escape from any control in the panel: Keep using (it wins over Escape handlers behind it)
    Keys.onShortcutOverride: e => { e.accepted = ep.open && e.key === Qt.Key_Escape }
    Keys.onEscapePressed: ep.close()
    Accessible.role: Accessible.AlertMessage
    Accessible.name: qsTr("Error: %1").arg(title)
    color: "#b3000000"
    opacity: open ? 1 : 0
    visible: opacity > 0
    Behavior on opacity { NumberAnimation { duration: Theme.fast; easing.type: Theme.easing } }
    MouseArea { anchors.fill: parent }    // the window behind waits until Keep using

    Card {
        id: card
        anchors.centerIn: parent
        width: Math.min(600, parent.width - 2 * Theme.s32)
        height: Math.min(col.height + 2 * Theme.s24, parent.height - 2 * Theme.s32)
        color: Theme.raised
        border.color: Theme.red
        clip: true
        transform: Translate { y: ep.open ? 0 : 8; Behavior on y { NumberAnimation { duration: Theme.mid; easing.type: Theme.easing } } }
        Flickable {
            anchors.fill: parent
            contentHeight: col.height + 2 * Theme.s24
            boundsBehavior: Flickable.StopAtBounds
            Column {
                id: col
                x: Theme.s24; y: Theme.s24
                width: card.width - 2 * Theme.s24
                spacing: Theme.s12
                Row {
                    spacing: Theme.s8
                    Rectangle { width: 8; height: 8; radius: 4; color: Theme.red; anchors.verticalCenter: parent.verticalCenter }
                    Txt { text: qsTr("Something went wrong"); font.pixelSize: Theme.fs15; font.weight: Font.DemiBold }
                }
                Txt {
                    width: parent.width; wrapMode: Text.Wrap
                    color: Theme.sub; font.pixelSize: Theme.fs12
                    text: qsTr("Open2GPU hit an error it did not expect. Your saved profiles and settings are not affected: they are written whole or not at all. You can keep using the app, or save diagnostics and attach the zip to an issue.")
                }
                Rectangle {
                    width: parent.width; height: sumTxt.height + 2 * Theme.s8
                    radius: Theme.radiusSmall; color: Theme.surface
                    Txt {
                        id: sumTxt
                        objectName: "errorTitle"
                        x: Theme.s12; y: Theme.s8; width: parent.width - 2 * Theme.s12
                        wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                        text: ep.title + (ep.count > 1 ? qsTr("   (+%1 more)").arg(ep.count - 1) : "")
                        font.family: Theme.mono; font.pixelSize: Theme.fs12
                    }
                }
                Btn {
                    objectName: "errorDetailsToggle"
                    kind: "quiet"
                    text: ep.showDetails ? qsTr("Hide details") : qsTr("Show details")
                    Accessible.description: qsTr("The full error text, as it is in the error log")
                    onClicked: ep.showDetails = !ep.showDetails
                }
                Rectangle {
                    visible: ep.showDetails
                    width: parent.width; height: Math.min(detTxt.contentHeight + 2 * Theme.s8, 220)
                    radius: Theme.radiusSmall; color: Theme.surface
                    clip: true
                    Flickable {
                        anchors.fill: parent; anchors.margins: Theme.s8
                        contentHeight: detTxt.contentHeight
                        boundsBehavior: Flickable.StopAtBounds
                        Txt {
                            id: detTxt
                            width: parent.width
                            wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                            text: ep.details
                            font.family: Theme.mono; font.pixelSize: Theme.fs12; color: Theme.sub
                        }
                    }
                }
                Txt {
                    visible: ep.diag.ok === true || !!ep.diag.error
                    width: parent.width; wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                    color: ep.diag.error ? Theme.red : Theme.sub; font.pixelSize: Theme.fs12
                    text: ep.diag.ok ? qsTr("Saved. Attach the zip to an issue: %1").arg(ep.diag.name)
                                     : qsTr("Not saved: %1").arg(ep.diag.error || "")
                }
                Item {
                    id: epButtons
                    // Quit and Keep using go under the others when one row would run them into each other
                    readonly property bool stacked: epLeft.width + epRight.width + Theme.s16 > width
                    width: parent.width; height: stacked ? 2 * Theme.control + Theme.s8 : Theme.control
                    Row {
                        id: epLeft
                        spacing: Theme.s8
                        Btn { id: saveBtn; objectName: "errorSaveDiag"; text: qsTr("Save diagnostics"); kind: "primary"; onClicked: ep.diag = app.saveDiagnostics() }
                        Btn { visible: ep.diag.ok === true; text: qsTr("Open folder"); kind: "quiet"; onClicked: app.openFolder(ep.diag.folder) }
                        Btn { text: qsTr("Copy details"); onClicked: app.copyText(ep.title + "\n\n" + ep.details) }
                    }
                    Row {
                        id: epRight
                        anchors.right: parent.right; anchors.bottom: parent.bottom
                        spacing: Theme.s8
                        Btn { objectName: "errorQuit"; text: qsTr("Quit"); kind: "quiet"; onClicked: Qt.quit() }
                        Btn {
                            objectName: "errorKeep"; text: qsTr("Keep using")
                            onClicked: ep.close()
                        }
                    }
                }
            }
        }
    }
}
