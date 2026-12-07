// SPDX-License-Identifier: MIT
import QtQuick

// Keyboard focus outline. Shown only while the target has active focus; mouse clicks on these
// controls do not take focus, so it appears for keyboard use only. When the target gets focus inside
// a scrolled page, the page scrolls so the target is in view. `showRing: false` keeps only the
// scrolling (for text fields, which draw their own focus border).
Rectangle {
    id: ring
    property Item target: parent
    property real inset: -3
    property bool showRing: true
    anchors.fill: parent
    anchors.margins: inset
    radius: Math.max(0, (target && target.radius !== undefined ? target.radius : Theme.radiusSmall) - inset)
    color: "transparent"
    border.width: 2
    border.color: Theme.accent
    opacity: ring.showRing && target && target.activeFocus ? 1 : 0
    visible: opacity > 0
    z: 50
    Behavior on opacity { NumberAnimation { duration: Theme.fast; easing.type: Theme.easing } }

    function reveal() {
        let f = ring.target ? ring.target.parent : null
        while (f && !(f.contentY !== undefined && f.contentHeight !== undefined && f.flicking !== undefined)) f = f.parent
        if (!f || f.contentHeight <= f.height) return
        const pos = ring.target.mapToItem(f.contentItem, 0, 0)
        const m = Theme.s24
        if (pos.y - m < f.contentY)
            f.contentY = Math.max(0, pos.y - m)
        else if (pos.y + ring.target.height + m > f.contentY + f.height)
            f.contentY = Math.min(f.contentHeight - f.height, pos.y + ring.target.height + m - f.height)
    }
    Connections {
        target: ring.target
        function onActiveFocusChanged() { if (ring.target.activeFocus) ring.reveal() }
    }
}
