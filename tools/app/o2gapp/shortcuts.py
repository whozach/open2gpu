"""Keyboard shortcuts: one list for the in-app Help (F1) and docs/app-design.md.

A test checks that every `Shortcut { sequence: ... }` in the QML files is listed here and that the
table in docs/app-design.md is the one `markdown()` makes, so the app, its Help and the docs agree.
"""

# (group, keys, what it does). `keys` is shown as written; " or " separates alternatives.
SHORTCUTS = [
    ("Anywhere", "Ctrl+1 … Ctrl+6", "Go to Games, Live, Runs, Settings, Health check, Setup guide"),
    ("Anywhere", "F1 or Ctrl+/", "Show or hide Help (keyboard shortcuts, Save diagnostics)"),
    ("Anywhere", "Tab or Shift+Tab", "Next or previous control (a blue outline shows keyboard focus)"),
    ("Anywhere", "Escape", "Close a dialog, Help or the Add menu"),
    ("Controls", "Enter or Space", "Press a button, open a list row or rail item, flip a switch"),
    ("Controls", "Left or Up", "Choices (such as Windows, Linux, Smoke test): previous option"),
    ("Controls", "Right or Down", "Choices: next option"),
    ("Controls", "Home or End", "Choices: first or last option"),
    ("Controls", "Left, Down or -", "Number steppers: one smaller"),
    ("Controls", "Right, Up or +", "Number steppers: one larger"),
    ("Games", "Ctrl+S", "Save the profile being edited (when it has changes)"),
]

# The sequences the QML Shortcut items use, mapped to the row that documents them.
SEQUENCES = {
    "Ctrl+1": "Ctrl+1 … Ctrl+6", "Ctrl+2": "Ctrl+1 … Ctrl+6", "Ctrl+3": "Ctrl+1 … Ctrl+6",
    "Ctrl+4": "Ctrl+1 … Ctrl+6", "Ctrl+5": "Ctrl+1 … Ctrl+6", "Ctrl+6": "Ctrl+1 … Ctrl+6",
    "F1": "F1 or Ctrl+/", "Ctrl+/": "F1 or Ctrl+/",
    "Escape": "Escape", "Ctrl+S": "Ctrl+S",
}


def groups():
    """[{title, rows: [{keys, what}]}] in list order, for the Help dialog."""
    from .strings import text
    out = []
    for g, keys, what in SHORTCUTS:
        if not out or out[-1]["title"] != text(g):
            out.append({"title": text(g), "rows": []})
        out[-1]["rows"].append({"keys": keys, "what": text(what)})
    return out


def markdown():
    """The shortcut table for docs/app-design.md."""
    lines = ["| Where | Keys | What it does |", "|---|---|---|"]
    lines += [f"| {g} | {keys} | {what} |" for g, keys, what in SHORTCUTS]
    return "\n".join(lines)
