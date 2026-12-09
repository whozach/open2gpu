// SPDX-License-Identifier: MIT
import QtQuick

// The anti-cheat warning (the README's words), shown at the top of the Setup guide and the Health check.
Card {
    id: ac
    height: acCol.height + 2 * Theme.s12
    border.color: Theme.amber
    Accessible.role: Accessible.StaticText
    Accessible.name: acTitle.text
    Column {
        id: acCol
        x: Theme.s16; y: Theme.s12
        width: parent.width - 2 * Theme.s16
        spacing: Theme.s4
        Txt { id: acTitle; width: parent.width; wrapMode: Text.Wrap; text: qsTr("Do not use Open2GPU with games that have anti-cheat"); color: Theme.amber; font.weight: Font.Medium }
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
