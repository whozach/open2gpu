// SPDX-License-Identifier: MIT
import QtQuick

// Slides 8 px and fades in when created and whenever `replay` changes. `order` staggers rows.
Item {
    id: root
    property int order: 0
    property int replay: 0
    property real dx: 0
    property real dy: 8
    opacity: 0
    transform: Translate { id: shift; x: root.dx; y: root.dy }

    function play() {
        intro.stop()
        root.opacity = 0
        shift.x = root.dx
        shift.y = root.dy
        intro.start()
    }
    Component.onCompleted: play()
    onReplayChanged: play()

    SequentialAnimation {
        id: intro
        PauseAnimation { duration: Theme.reduced ? 0 : Math.max(0, Math.min(root.order, 12)) * 24 }
        ParallelAnimation {
            NumberAnimation { target: root; property: "opacity"; to: 1; duration: Theme.slow; easing.type: Theme.easing }
            NumberAnimation { target: shift; property: "x"; to: 0; duration: Theme.slow; easing.type: Theme.easing }
            NumberAnimation { target: shift; property: "y"; to: 0; duration: Theme.slow; easing.type: Theme.easing }
        }
    }
}
