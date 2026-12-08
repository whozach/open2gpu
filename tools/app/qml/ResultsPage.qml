// SPDX-License-Identifier: MIT
import QtQuick
import QtQuick.Dialogs

// Results: one test series folder (cost/g3|g5|c0/run) and the analyser's report on it (o2gapp/results.py).
// Read-only: files only, nothing starts. Each run's own files give a first look; the verdict is the analyser's.
Item {
    id: rp
    objectName: "resultsPage"
    property int replay: 0
    property string series: ""
    property string reportDir: ""
    property var res: ({})
    readonly property var words: app.resultsWords()     // test and stage names: strings.py res.*, one place
    readonly property bool open: series !== ""
    readonly property var reports: res.reports || []
    readonly property var costs: res.costs || []
    readonly property alias reportsView: reportsRep         // for the window tests
    readonly property alias costsView: costsRep
    readonly property alias scrollView: flick

    function load() { res = open ? app.readResults(series, reportDir) : ({}) }
    function openSeries(u) { series = u; reportDir = ""; load() }
    function openReport(u) { reportDir = u; load() }
    function num(v, d) { return (v === null || v === undefined) ? "-" : Number(v).toFixed(d) }
    function rc(v) { return (v === null || v === undefined) ? "-" : String(v) }
    function tint(word) {                       // a SIMULATED series has no results: nothing shows green or red
        if (res.simulated === true) return Theme.muted
        const w = String(word || "")
        return w.startsWith("PASS") ? Theme.green : w.startsWith("FAIL") ? Theme.red : w === "" ? Theme.muted : Theme.amber   // i18n: not text
    }

    FolderDialog { id: seriesDialog; title: qsTr("Test series folder"); onAccepted: rp.openSeries(selectedFolder.toString()) }
    FolderDialog { id: reportDialog; title: qsTr("Analyser output folder"); onAccepted: rp.openReport(selectedFolder.toString()) }

    Flickable {
        id: flick
        anchors.fill: parent
        contentHeight: body.height + 2 * Theme.s24
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        Column {
            id: body
            x: Theme.s32; y: Theme.s24
            width: Math.min(860, parent.width - 2 * Theme.s32)
            spacing: Theme.s16

            FadeIn {
                order: 0; replay: rp.replay
                width: body.width; height: head.height
                Item {
                    id: head
                    width: parent.width; height: Math.max(56, headCol.height)
                    Column {
                        id: headCol
                        anchors.verticalCenter: parent.verticalCenter
                        width: parent.width - btns.width - Theme.s16
                        spacing: Theme.s4
                        Txt { text: qsTr("Results"); font.pixelSize: Theme.fs20; font.weight: Font.DemiBold }
                        Txt {
                            width: parent.width; wrapMode: Text.Wrap
                            text: qsTr("A test series and the analyser's report on it. Read-only: files only, nothing starts.")
                            color: Theme.muted; font.pixelSize: Theme.fs12
                        }
                        Txt {
                            objectName: "resultsWho"
                            width: parent.width; wrapMode: Text.Wrap
                            text: qsTr("For the people who run the %1; its plan is not in this repository. The labels (%2, %3, %4, noise gate, margin, d(2) to d(9)) are explained in docs/glossary.md, \"Words on the Results page\".")
                                  .arg(rp.words.test).arg(rp.words.g3).arg(rp.words.g5).arg(rp.words.c0)
                            color: Theme.muted; font.pixelSize: Theme.fs12
                        }
                    }
                    Row {
                        id: btns
                        anchors.right: parent.right; anchors.verticalCenter: parent.verticalCenter
                        spacing: Theme.s8
                        Btn { objectName: "resultsOpenReport"; visible: rp.open; text: qsTr("Open analyser output"); kind: "quiet"; onClicked: reportDialog.open() }
                        Btn { objectName: "resultsRefresh"; visible: rp.open; text: qsTr("Check again"); kind: "quiet"; onClicked: rp.load() }
                        Btn { objectName: "resultsOpen"; text: qsTr("Open series"); onClicked: seriesDialog.open() }
                    }
                }
            }

            // nothing open yet: what the page reads
            FadeIn {
                order: 1; replay: rp.replay
                visible: !rp.open
                width: body.width; height: visible ? emptyCard.height : 0
                Card {
                    id: emptyCard
                    width: parent.width; height: emptyCol.height + 2 * Theme.s16
                    Column {
                        id: emptyCol
                        x: Theme.s16; y: Theme.s16
                        width: parent.width - 2 * Theme.s16
                        spacing: Theme.s8
                        SectionTitle { text: qsTr("No series open") }
                        Txt {
                            width: parent.width; wrapMode: Text.Wrap; color: Theme.sub; font.pixelSize: Theme.fs12
                            text: qsTr("Open the folder the %1 wrote: it holds one folder per scene cost (12ms), with %2 runs (g3/r01 …), %3 (g5/r01-a, r01-b …) and %4 runs (c0). One stage folder or one run folder opens too.")
                                  .arg(rp.words.runner).arg(rp.words.g3).arg(rp.words.g5).arg(rp.words.c0)
                        }
                        Txt {
                            width: parent.width; wrapMode: Text.Wrap; color: Theme.sub; font.pixelSize: Theme.fs12
                            text: qsTr("The verdict comes from the analyser, not from this page. Open its output folder as well (…-single-report.md, …-numbers.tsv); a report next to the runs (…-report.txt, numbers.tsv) is read by itself.")
                        }
                    }
                }
            }

            // the folder and what was found
            FadeIn {
                order: 1; replay: rp.replay
                visible: rp.open
                width: body.width; height: visible ? whereCard.height : 0
                Card {
                    id: whereCard
                    objectName: "resultsWhere"
                    width: parent.width; height: whereCol.height + 2 * Theme.s12
                    border.color: rp.res.error ? Theme.red : Theme.line
                    Column {
                        id: whereCol
                        x: Theme.s16; y: Theme.s12
                        width: parent.width - 2 * Theme.s16
                        spacing: Theme.s4
                        Txt { width: parent.width; wrapMode: Text.WrapAnywhere; text: rp.res.path || ""; font.family: Theme.mono; font.pixelSize: Theme.fs12 }
                        Txt {
                            width: parent.width; wrapMode: Text.Wrap; font.pixelSize: Theme.fs12
                            color: rp.res.error ? Theme.red : Theme.sub
                            text: rp.res.error ? rp.res.error
                                : (rp.res.runs === 1 ? qsTr("1 run, %1 with problems the files show.").arg(rp.res.problems || 0)
                                                     : qsTr("%1 runs, %2 with problems the files show.").arg(rp.res.runs || 0).arg(rp.res.problems || 0))
                                  + (rp.res.truncated ? " " + qsTr("Only the first %1 runs are read.").arg(rp.res.runs || 0) : "")
                        }
                        Txt {
                            objectName: "resultsGpu1"
                            visible: !rp.res.error && !!rp.res.gpu1_text
                            width: parent.width; wrapMode: Text.Wrap; font.pixelSize: Theme.fs12
                            color: rp.res.gpu1_state === "problem" ? Theme.red : Theme.sub
                            text: rp.res.gpu1_text || ""
                        }
                    }
                }
            }

            // SIMULATED: a rehearsal, never evidence
            FadeIn {
                order: 2; replay: rp.replay
                visible: rp.open && rp.res.simulated === true
                width: body.width; height: visible ? simCard.height : 0
                Card {
                    id: simCard
                    objectName: "resultsSimulated"
                    width: parent.width; height: simRow.height + 2 * Theme.s12
                    border.color: Theme.red
                    Accessible.role: Accessible.AlertMessage
                    Accessible.name: simChip.text
                    Row {
                        id: simRow
                        x: Theme.s16; y: Theme.s12
                        width: parent.width - 2 * Theme.s16
                        spacing: Theme.s12
                        Chip { id: simChip; text: qsTr("SIMULATED"); tint: Theme.red; anchors.verticalCenter: parent.verticalCenter }
                        Txt {
                            width: parent.width - simChip.width - Theme.s12; wrapMode: Text.Wrap
                            anchors.verticalCenter: parent.verticalCenter
                            text: qsTr("A rehearsal, not a measurement: nothing on this page is a result.")
                                  + (rp.res.simulated_why ? "\n" + rp.res.simulated_why : "")
                            color: Theme.sub; font.pixelSize: Theme.fs12
                        }
                    }
                }
            }

            // the analyser's reports
            FadeIn {
                order: 3; replay: rp.replay
                visible: rp.open && !rp.res.error && rp.reports.length === 0
                width: body.width; height: visible ? noRep.height : 0
                Card {
                    id: noRep
                    objectName: "resultsNoReport"
                    width: parent.width; height: noRepCol.height + 2 * Theme.s12
                    border.color: Theme.amber
                    Column {
                        id: noRepCol
                        x: Theme.s16; y: Theme.s12
                        width: parent.width - 2 * Theme.s16
                        spacing: Theme.s4
                        Txt { text: qsTr("No analyser report found"); font.weight: Font.Medium; width: parent.width; wrapMode: Text.Wrap }
                        Txt {
                            width: parent.width; wrapMode: Text.Wrap; color: Theme.sub; font.pixelSize: Theme.fs12
                            text: qsTr("No verdict without it. Run the analyser on this folder, then use Open analyser output.")
                        }
                    }
                }
            }
            Repeater {
                id: reportsRep
                model: rp.reports
                delegate: FadeIn {
                    id: repItem
                    required property var modelData
                    required property int index
                    order: 3 + index; replay: rp.replay
                    width: body.width; height: repCard.height
                    Card {
                        id: repCard
                        objectName: "resultsReport_" + repItem.modelData.who
                        width: parent.width; height: repCol.height + 2 * Theme.s16
                        Column {
                            id: repCol
                            x: Theme.s16; y: Theme.s16
                            width: parent.width - 2 * Theme.s16
                            spacing: Theme.s8
                            SectionTitle { text: repItem.modelData.title }
                            Txt {
                                width: parent.width; wrapMode: Text.WrapAnywhere; color: Theme.muted; font.pixelSize: Theme.fs12; font.family: Theme.mono
                                text: [repItem.modelData.text_file, repItem.modelData.numbers_file].filter(x => x).join("  ")
                            }
                            Txt {
                                width: parent.width; wrapMode: Text.Wrap; font.weight: Font.Medium
                                text: repItem.modelData.verdict || qsTr("No verdict line in the report.")
                                color: repItem.modelData.simulated ? Theme.red : rp.tint(String(repItem.modelData.verdict).replace(/^Verdict:\s*/, ""))
                            }
                            Flow {
                                width: parent.width; spacing: Theme.s8
                                visible: repItem.modelData.costs.length > 0
                                Repeater {
                                    model: repItem.modelData.costs
                                    delegate: Chip {
                                        required property var modelData
                                        text: modelData.cost + ": " + modelData.result
                                        tint: rp.tint(modelData.result)
                                        maxWidth: repCol.width
                                    }
                                }
                            }
                            Column {
                                width: parent.width
                                visible: repItem.modelData.numbers.length > 0
                                spacing: 2
                                Row {
                                    width: parent.width; spacing: Theme.s8
                                    Repeater {
                                        model: [[qsTr("Cost"), 64], [qsTr("Metric"), 64], [qsTr("Range [d(2), d(9)] %"), 170], [qsTr("Margin %"), 76], [qsTr("Noise gate"), 82]]
                                        delegate: Txt { required property var modelData; width: modelData[1]; text: modelData[0]; color: Theme.muted; font.pixelSize: Theme.fs12; wrapMode: Text.Wrap }
                                    }
                                    Txt { width: parent.width - 64 - 64 - 170 - 76 - 82 - 5 * Theme.s8; text: qsTr("Decision"); color: Theme.muted; font.pixelSize: Theme.fs12; wrapMode: Text.Wrap }
                                }
                                Repeater {
                                    model: repItem.modelData.numbers
                                    delegate: Row {
                                        required property var modelData
                                        width: repCol.width; spacing: Theme.s8
                                        Txt { width: 64; text: modelData.cost; font.family: Theme.mono; font.pixelSize: Theme.fs12 }
                                        Txt { width: 64; text: modelData.metric; font.family: Theme.mono; font.pixelSize: Theme.fs12 }
                                        Txt { width: 170; text: "[" + rp.num(Number(modelData.d2), 3) + ", " + rp.num(Number(modelData.d9), 3) + "]"; font.family: Theme.mono; font.pixelSize: Theme.fs12 }
                                        Txt { width: 76; text: rp.num(Number(modelData.margin), 1); font.family: Theme.mono; font.pixelSize: Theme.fs12 }
                                        Txt { width: 82; text: modelData.n0; font.family: Theme.mono; font.pixelSize: Theme.fs12; color: modelData.n0 === "pass" ? Theme.text : Theme.amber }
                                        Txt { width: repCol.width - 64 - 64 - 170 - 76 - 82 - 5 * Theme.s8; text: modelData.decision; font.pixelSize: Theme.fs12; wrapMode: Text.Wrap; color: rp.tint(modelData.decision) }
                                    }
                                }
                            }
                        }
                    }
                }
            }
            FadeIn {
                order: 5; replay: rp.replay
                visible: rp.open && rp.res.agree !== null && rp.res.agree !== undefined
                width: body.width; height: visible ? agreeTxt.height : 0
                Txt {
                    id: agreeTxt
                    objectName: "resultsAgree"
                    width: parent.width; wrapMode: Text.Wrap; font.pixelSize: Theme.fs12
                    color: rp.res.simulated === true ? Theme.sub : rp.res.agree ? Theme.green : Theme.red
                    text: rp.res.agree ? qsTr("The two reports' numbers agree (every pair difference, the cost band, the noise spreads, the noise gate and the margin).")
                                       : qsTr("The two reports' numbers differ. Neither is a verdict until they agree.")
                }
            }

            // runs, per cost and stage
            Txt {
                visible: rp.costs.length > 0
                width: body.width; wrapMode: Text.Wrap; color: Theme.muted; font.pixelSize: Theme.fs12
                text: qsTr("What each run's own files say (frames, fps and times from its summary). Whether a run counts is the analyser's call.")
            }
            Repeater {
                id: costsRep
                model: rp.costs
                delegate: Column {
                    id: costItem
                    required property var modelData
                    width: body.width
                    spacing: Theme.s12
                    Repeater {
                        model: costItem.modelData.stages
                        delegate: Card {
                            id: stCard
                            required property var modelData
                            objectName: "resultsStage_" + costItem.modelData.cost + "_" + modelData.stage
                            width: costItem.width; height: stCol.height + 2 * Theme.s16
                            border.color: modelData.problems > 0 ? Theme.amber : Theme.line
                            Column {
                                id: stCol
                                x: Theme.s16; y: Theme.s16
                                width: parent.width - 2 * Theme.s16
                                spacing: Theme.s4
                                Txt {
                                    width: parent.width; wrapMode: Text.Wrap; font.weight: Font.Medium
                                    text: (costItem.modelData.cost ? costItem.modelData.cost + " · " : "") + stCard.modelData.title
                                }
                                Txt {
                                    width: parent.width; wrapMode: Text.Wrap; color: Theme.sub; font.pixelSize: Theme.fs12
                                    text: stCard.modelData.count === 1 ? qsTr("1 run, %1 with problems").arg(stCard.modelData.problems)
                                                                       : qsTr("%1 runs, %2 with problems").arg(stCard.modelData.count).arg(stCard.modelData.problems)
                                }
                                Item { width: 1; height: Theme.s4 }
                                Row {
                                    width: parent.width; spacing: Theme.s8
                                    Repeater {
                                        model: [[qsTr("Run"), 64], [qsTr("Frames"), 56], [qsTr("Avg fps"), 64], [qsTr("p99 ms"), 64], [qsTr("1% low fps"), 72], [qsTr("Guard"), 56], [qsTr("VM"), 52]]
                                        delegate: Txt { required property var modelData; width: modelData[1]; text: modelData[0]; color: Theme.muted; font.pixelSize: Theme.fs12; wrapMode: Text.Wrap }
                                    }
                                    Txt { width: parent.width - 428 - 7 * Theme.s8; text: qsTr("What the files show"); color: Theme.muted; font.pixelSize: Theme.fs12; wrapMode: Text.Wrap }
                                }
                                Repeater {
                                    model: stCard.modelData.runs
                                    delegate: Row {
                                        required property var modelData
                                        width: stCol.width; spacing: Theme.s8
                                        Txt { width: 64; text: modelData.name; font.family: Theme.mono; font.pixelSize: Theme.fs12 }
                                        Txt { width: 56; text: rp.rc(modelData.frames); font.family: Theme.mono; font.pixelSize: Theme.fs12 }
                                        Txt { width: 64; text: rp.num(modelData.avg_fps, 1); font.family: Theme.mono; font.pixelSize: Theme.fs12 }
                                        Txt { width: 64; text: rp.num(modelData.p99_ms, 2); font.family: Theme.mono; font.pixelSize: Theme.fs12 }
                                        Txt { width: 72; text: rp.num(modelData.low1_fps, 1); font.family: Theme.mono; font.pixelSize: Theme.fs12 }
                                        Txt { width: 56; text: rp.rc(modelData.guard_pre) + "/" + rp.rc(modelData.guard_post); font.family: Theme.mono; font.pixelSize: Theme.fs12 }
                                        Txt { width: 52; text: (modelData.vm || "-"); font.family: Theme.mono; font.pixelSize: Theme.fs12 }
                                        Txt {
                                            width: stCol.width - 428 - 7 * Theme.s8; wrapMode: Text.Wrap; font.pixelSize: Theme.fs12
                                            text: modelData.problems.length ? modelData.problems.join(" ") : qsTr("No problem seen in its files (not a result)")
                                            color: modelData.problems.length ? Theme.amber : Theme.sub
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
}
