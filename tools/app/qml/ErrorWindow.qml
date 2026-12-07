// SPDX-License-Identifier: MIT
import QtQuick
import QtQuick.Window

// Fallback window when the main window could not be built (a QML file failed to load, or the app
// failed while starting). Self-contained on purpose: no Theme, no app components, so it still opens
// when one of those is what broke. Context: `failure` {title, details}, `helper` (o2gapp/errorui.py).
Window {
    id: w
    objectName: "errorWindow"
    title: qsTr("Open2GPU: could not start")
    width: 680; height: 480
    minimumWidth: 480; minimumHeight: 360
    visible: true
    color: "#0f1012"

    readonly property color fg: "#e7e8eb"
    readonly property color sub: "#a1a5ae"
    readonly property color red: "#de625a"
    readonly property color box: "#16171a"
    readonly property color line: "#30333a"
    readonly property color accent: "#5b8def"
    property var diag: ({})

    component Button: Rectangle {
        id: b
        property string text
        property bool primary: false
        signal clicked()
        activeFocusOnTab: visible
        Accessible.role: Accessible.Button
        Accessible.name: text
        Accessible.onPressAction: clicked()
        Keys.onPressed: e => { if (e.key === Qt.Key_Return || e.key === Qt.Key_Enter || e.key === Qt.Key_Space) { b.clicked(); e.accepted = true } }
        width: Math.max(96, lbl.implicitWidth + 32); height: 32; radius: 6
        color: primary ? (ma.pressed ? Qt.darker(w.accent, 1.15) : w.accent) : (ma.containsMouse ? "#202227" : "transparent")
        border.width: primary ? 0 : 1; border.color: w.line
        Text { id: lbl; anchors.centerIn: parent; text: b.text; color: b.primary ? "#0f1012" : w.fg; font.pixelSize: 13; font.weight: Font.Medium }
        Rectangle { anchors.fill: parent; anchors.margins: -3; radius: 8; color: "transparent"; border.width: 2; border.color: w.accent; visible: b.activeFocus }
        MouseArea { id: ma; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: b.clicked() }
    }

    Column {
        id: col
        x: 24; y: 24
        width: w.width - 48
        spacing: 12
        Row {
            spacing: 8
            Rectangle { width: 8; height: 8; radius: 4; color: w.red; anchors.verticalCenter: parent.verticalCenter }
            Text { text: qsTr("Open2GPU could not start"); color: w.fg; font.pixelSize: 15; font.weight: Font.DemiBold }
        }
        Text {
            width: parent.width; wrapMode: Text.Wrap; color: w.sub; font.pixelSize: 12
            text: qsTr("The main window could not be built. Your saved profiles and settings are not affected. Save diagnostics and attach the zip to an issue; the details below are in it too.")
        }
        Text {
            objectName: "errorWindowTitle"
            width: parent.width; wrapMode: Text.WrapAtWordBoundaryOrAnywhere
            text: failure.title; color: w.fg; font.family: "monospace"; font.pixelSize: 12
        }
    }
    Rectangle {
        id: detBox
        x: 24; y: col.y + col.height + 12
        width: w.width - 48
        height: w.height - y - btns.height - 24 - 12 - (note.visible ? note.height + 8 : 0)
        radius: 6; color: w.box; clip: true
        Flickable {
            anchors.fill: parent; anchors.margins: 8
            contentHeight: det.contentHeight
            boundsBehavior: Flickable.StopAtBounds
            Text {
                id: det
                width: parent.width; wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                text: failure.details; color: w.sub; font.family: "monospace"; font.pixelSize: 12
            }
        }
    }
    Text {
        id: note
        objectName: "errorWindowNote"
        visible: w.diag.ok === true || !!w.diag.error
        x: 24; y: detBox.y + detBox.height + 8
        width: w.width - 48; wrapMode: Text.WrapAtWordBoundaryOrAnywhere
        color: w.diag.error ? w.red : w.sub; font.pixelSize: 12
        text: w.diag.ok ? qsTr("Saved. Attach the zip to an issue: %1").arg(w.diag.name) : qsTr("Not saved: %1").arg(w.diag.error || "")
    }
    Flow {                                     // wraps to two lines in a narrow window
        id: btns
        x: 24; y: w.height - height - 24
        width: w.width - 48
        spacing: 8
        Button { id: save; objectName: "errorWindowSave"; text: qsTr("Save diagnostics"); primary: true; onClicked: w.diag = helper.saveDiagnostics() }
        Button { visible: w.diag.ok === true; text: qsTr("Open folder"); onClicked: helper.openFolder(w.diag.folder) }
        Button { text: qsTr("Copy details"); onClicked: helper.copyText(failure.title + "\n\n" + failure.details) }
        Button { text: qsTr("Quit"); onClicked: Qt.quit() }
    }
    Component.onCompleted: save.forceActiveFocus()
}
