#!/usr/bin/env python3
"""End-to-end headless MCP session test for Rethinkify: exercises open, document_read, document_edit, search_files,
symbols, references, review, projects and git_status."""

import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True


def check_navigation(session, check, source, markdown):
    session.call("open", {"path": markdown, "wait_s": 2}, check=True)
    session.call("press", {"view": "status", "name": "Edit"}, check=True)
    state = session.call("status", {}, check=True)["structuredContent"]
    check(state.get("view") == "text" and state.get("mode") == "edit", "Edit shows Markdown source")
    session.call("press", {"view": "status", "name": "Read"}, check=True)
    bar = session.call("snapshot", {"view": "status"}, check=True)["structuredContent"]["nodes"]
    if any(n["name"].startswith("Changes: ") for n in bar):
        session.call("run_command", {"command": "view_changes_markers"}, check=True)
    session.call("wait_until_idle", {"timeout_ms": 5000}, check=True)
    state = session.call("status", {}, check=True)["structuredContent"]
    check(state.get("view") == "markdown" and state.get("mode") == "read",
          f"Read renders Markdown ({state.get('view')}, {state.get('mode')})")

    def follow(line, column):
        session.call("open", {"path": source, "line": line, "column": column, "wait_s": 2}, timeout=10, check=True)
        session.call("keys", {"keys": ["enter"]}, timeout=10, check=True)
        session.call("wait_until_idle", {"timeout_ms": 3000}, timeout=10, check=True)
        return session.call("document_read", {}, timeout=10, check=True)["structuredContent"]

    def sidebar_selected():
        nodes = session.call("snapshot", {"view": "sidebar"}, check=True)["structuredContent"]["nodes"]
        return [n["name"] for n in nodes if n["role"] == "tree_item" and (n["state"] & 0x40)]

    side = session.call("snapshot", {"view": "sidebar"}, check=True)["structuredContent"]["nodes"]
    files_tab = next((n for n in side if n["role"] == "tab" and n["name"] == "Files"), None)
    tabs = next((n for n in side if n["role"] == "tab_list"), None)
    if files_tab and tabs and not (files_tab["state"] & 0x40):
        session.call("act", {"action": "select", "view": "sidebar", "id": tabs["id"], "value": files_tab["value"]},
                     check=True)

    definition = follow(2, 26)
    jumped = definition["path"].endswith("scale.c") and definition["cursor"]["line"] == 2
    check(jumped, f"Enter follows the C call across files ({definition['path']}, {definition['cursor']})")
    if jumped:
        check(sidebar_selected() == ["scale.c"],
              f"Following a call selects the opened file in Files ({sidebar_selected()})")
        session.call("run_command", {"command": "nav_back"}, check=True)
        back = session.call("document_read", {}, check=True)["structuredContent"]
        check(back["path"].endswith("navigate.c") and back["cursor"] == {"line": 2, "column": 26},
              f"Back returns to the call ({back['cursor']})")
        check(sidebar_selected() == ["navigate.c"],
              f"Back selects the returned file in Files ({sidebar_selected()})")
    include = follow(1, 14)
    check(include["path"].endswith("navigate.h"), "Enter opens the C include")
    check(sidebar_selected() == ["navigate.h"],
          f"Opening an include selects it in Files ({sidebar_selected()})")
    comment = follow(4, 2)
    check(comment["path"].endswith("navigate.c") and comment["cursor"] == {"line": 4, "column": 2},
          "An identifier inside a continued block comment is not a link")
    string = follow(6, 24)
    check(string["path"].endswith("navigate.c") and string["cursor"] == {"line": 6, "column": 24},
          "An identifier inside a string is not a link")

    # Following a declaration (or Shift+F12) opens Search in Refs mode and shows references.
    session.call("open", {"path": source, "line": 2, "column": 5, "wait_s": 2}, timeout=10, check=True)
    session.call("keys", {"keys": ["enter"]}, timeout=10, check=True)
    session.call("wait_until_idle", {"timeout_ms": 5000}, timeout=10, check=True)
    side = session.call("snapshot", {"view": "sidebar"}, check=True)["structuredContent"]["nodes"]
    refs_tab = next((n for n in side if n["role"] == "tab" and n["name"] == "Refs"), None)
    query_box = next((n for n in side if n["role"] == "edit" and n["name"] == "Search in files"), None)
    check(refs_tab is not None and bool(refs_tab["state"] & 0x40) and query_box is not None and query_box.get("text") == "run",
          f"Enter on a declaration opens Search in Refs mode for 'run' ({query_box})")

    # Ctrl+Shift+F from the editor seeds Search in Files from the word under the cursor.
    session.call("open", {"path": source, "line": 2, "column": 26, "wait_s": 2}, timeout=10, check=True)
    session.call("run_command", {"command": "edit_search_files"}, check=True)
    session.call("wait_until_idle", {"timeout_ms": 5000}, timeout=10, check=True)
    side = session.call("snapshot", {"view": "sidebar"}, check=True)["structuredContent"]["nodes"]
    text_tab = next((n for n in side if n["role"] == "tab" and n["name"] == "Text"), None)
    query_box = next((n for n in side if n["role"] == "edit" and n["name"] == "Search in files"), None)
    check(text_tab is not None and bool(text_tab["state"] & 0x40) and query_box is not None and query_box.get("text") == "scale",
          f"Find in Files seeds the query from the word under the cursor ({query_box})")


def check_document_views(session, check, scope_file, csv_file, malformed_csv):
    def snapshot(view):
        return session.call("snapshot", {"view": view}, check=True)["structuredContent"]["nodes"]

    session.call("open", {"path": csv_file, "wait_s": 2}, check=True)
    nodes = snapshot("documents")
    headings = {n["name"] for n in nodes if n["role"] == "column_header"}
    rows = [n for n in nodes if n["role"] == "row"]
    check({"Name", "Note", "Column 3"} <= headings, f"CSV binds the native table's headers ({headings})")
    check(len(rows) == 2 and 'a,b and "quotes"' in rows[0].get("text", ""),
          "CSV shows a quoted multiline record as one table row")
    session.call("keys", {"keys": ["ctrl+a"]}, check=True)
    rows = [n for n in snapshot("documents") if n["role"] == "row"]
    check(len(rows) == 2 and all(n["state"] & 0x40 for n in rows), "Select All selects the CSV rows")
    session.call("press", {"view": "status", "name": "Edit"}, check=True)
    nodes = snapshot("documents")
    check(any(n["name"] == "Document" and 'one,"a,b' in n.get("text", "") for n in nodes),
          "Edit shows the original CSV source")
    session.call("press", {"view": "status", "name": "Read"}, check=True)
    session.call("open", {"path": malformed_csv, "wait_s": 2}, check=True)
    nodes = snapshot("documents")
    status_text = " ".join(n.get("text", "") + n.get("name", "") for n in snapshot("status"))
    check(any(n["name"] == "Document" for n in nodes) and "Malformed CSV record at line 2" in status_text,
          f"Malformed CSV shows the source and explains why ({status_text})")

    session.call("open", {"path": scope_file, "line": 1, "wait_s": 2}, check=True)

    def visible_code():
        return next(n for n in snapshot("documents") if n["name"] == "Document")["text"].splitlines()

    before = visible_code()
    state = session.call("status", {}, check=True)["structuredContent"]
    check("sticky_scope" not in state, "Sticky scope stays hidden when the declaration is visible")
    session.call("act", {"action": "scroll", "view": "documents", "name": "Document", "key": 65}, check=True)
    state = session.call("status", {}, check=True)["structuredContent"]
    scope = state.get("sticky_scope", "")
    check("scope_example" in scope and "(line 1)" in scope, f"Scrolling shows the enclosing declaration ({scope})")
    during = visible_code()
    check(during != before and len(during) == len(before),
          f"Showing scope while scrolling keeps the editor viewport height ({len(before)} to {len(during)} lines)")
    if scope:
        session.call("press", {"view": "documents", "name": scope}, check=True)
        read = session.call("document_read", {}, check=True)["structuredContent"]
        state = session.call("status", {}, check=True)["structuredContent"]
        check(read["cursor"]["line"] == 1 and "sticky_scope" not in state,
              "Pressing the sticky declaration jumps to its source and hides the strip")
        check(visible_code() == before, "Hiding scope restores the same view of the top of the file")


def check_folder_changes(session, check, second):
    def nodes(view):
        return session.call("snapshot", {"view": view}, check=True)["structuredContent"]["nodes"]

    def first(view, role):
        control = next(n for n in nodes(view) if n["role"] == role)
        session.call("act", {"action": "focus", "view": view, "id": control["id"]}, check=True)
        session.call("keys", {"keys": ["home"]}, check=True)
        session.call("wait_until_idle", {"timeout_ms": 5000}, check=True)

    if session.call("status", {}, check=True)["structuredContent"]["mode"] != "read":
        session.call("run_command", {"command": "view_read_mode"}, check=True)
    side = nodes("sidebar")
    tabs = next(n for n in side if n["role"] == "tab_list")
    files = next(n for n in side if n["role"] == "tab" and n["name"] == "Files")
    session.call("act", {"action": "select", "view": "sidebar", "id": tabs["id"], "value": files["value"]},
                 check=True)
    first("sidebar", "tree")
    items = [n for n in nodes("documents") if n["role"] == "list_item"]
    check([n["name"] for n in items] == [second.name] and "+1" in items[0]["text"] and "−1" in items[0]["text"],
          "The project root lists only changed files with both line counts")
    if items:
        first("documents", "list")
        check(session.call("status", {}, check=True)["structuredContent"]["document"] == str(second),
              "Selecting a changed file opens the working document")
        commands = {"Inline": "view_changes_inline", "Side by side": "view_changes_side_by_side",
                    "Edit": None, "Read": None, "Markers": "view_changes_markers"}
        for button, command in commands.items():
            if command:
                session.call("run_command", {"command": command}, check=True)
            else:
                session.call("press", {"view": "status", "name": button}, check=True)
            session.call("wait_until_idle", {"timeout_ms": 5000}, check=True)
            bar = nodes("status")
            state = session.call("status", {}, check=True)["structuredContent"]
            layouts = [n["name"] for n in bar if n["name"].startswith("Changes: ")]
            if button == "Edit":
                check(state["mode"] == "edit" and not layouts and state["view"] != "changes",
                      "Edit keeps the source and hides the change layouts")
                continue
            wanted = "Side by side" if button == "Read" else button
            check(state["mode"] == "read" and layouts == [f"Changes: {wanted}"],
                  f"Read keeps the selected layout ({layouts})")
            if button != "Markers":
                check(any("against HEAD" in n.get("text", "") + n["name"] for n in bar),
                      f"{button} shows the working document against HEAD")
            else:
                check(state["view"] != "changes", "Markers restores the normal source view")
        session.call("run_command", {"command": "nav_back"}, check=True)
        check(session.call("status", {}, check=True)["structuredContent"]["view"] == "folder changes",
              "Back restores the folder changes")


def check_changes_place(session, check, source):
    path = Path(source)
    lines = path.read_text(encoding="utf-8").splitlines()

    def change(line):
        lines[line - 1] = f"    n += {line};"
        path.write_text("\n".join(lines) + "\n", encoding="utf-8")

    def shown():
        session.call("wait_until_idle", {"timeout_ms": 5000}, check=True)
        nodes = session.call("snapshot", {"view": "documents"}, check=True)["structuredContent"]["nodes"]
        return next((n["text"] for n in nodes if n["role"] == "document" and n.get("text")), "")

    change(90)
    session.call("run_command", {"command": "view_refresh_folder"}, check=True)
    session.call("run_command", {"command": "view_changes_inline"}, check=True)
    session.call("open", {"path": source, "line": 88, "wait_s": 2}, check=True)
    text = shown()
    check("+     n += 90;" in text and "scope_example" not in text, "Opening a changed file at a line shows the line")
    change(89)
    session.call("run_command", {"command": "view_refresh_folder"}, check=True)
    text = shown()
    check("+     n += 89;" in text and "scope_example" not in text, "Refreshing a changed file keeps the reader's place")
    session.call("open", {"path": source, "line": 1, "wait_s": 2}, check=True)
    check("scope_example" in shown(), "Opening the same file at another line goes there")
    session.call("keys", {"keys": ["ctrl+g"]}, check=True)
    session.call("type_text", {"text": "91"}, check=True)
    session.call("keys", {"keys": ["enter"]}, check=True)
    text = shown()
    check("+     n += 90;" in text and "scope_example" not in text, "Go to line moves the changes to the line")

    def layout(command):
        session.call("run_command", {"command": command}, check=True)
        return shown()

    for command in ("view_changes_markers", "view_changes_side_by_side", "view_changes_markers", "view_changes_inline"):
        text = layout(command)
        check("n += 90;" in text and "scope_example" not in text, f"{command} keeps the reader's place")
    layout("view_changes_markers")
    session.call("act", {"action": "scroll", "view": "documents", "name": "Document", "key": 1}, check=True)
    check("scope_example" in shown(), "The source scrolls to its top")
    text = layout("view_changes_inline")
    check("scope_example" in text, "Changes open on the lines the source showed")
    layout("view_changes_markers")


def check_address_list(session, check, scope_file):
    expanded = 0x100  # UI_STATE_EXPANDED

    def listed():
        session.call("wait_until_idle", {"timeout_ms": 5000}, check=True)
        nodes = session.call("snapshot", {"view": "title"}, check=True)["structuredContent"]["nodes"]
        return any(n["role"] in ("edit", "text_box", "combo_box") and n["state"] & expanded for n in nodes)

    session.call("open", {"path": scope_file, "wait_s": 2}, check=True)
    for keys in ("ctrl+shift+p", "ctrl+shift+o", "ctrl+shift+p"):
        session.call("keys", {"keys": [keys]}, check=True)
        check(listed(), f"{keys} opens the address box with its list")
        session.call("keys", {"keys": ["escape"]}, check=True)
        check(not listed(), "One Escape closes the address box and its list")

    session.call("keys", {"keys": ["ctrl+shift+p"]}, check=True)
    session.call("type_text", {"text": "zzqqxx"}, check=True)
    session.call("wait_until_idle", {"timeout_ms": 5000}, check=True)
    nodes = session.call("snapshot", {}, check=True)["structuredContent"]["nodes"]
    check(any("no " in n["name"].lower() and "match" in n["name"].lower() for n in nodes),
          "The address box's list says when nothing matches")
    session.call("keys", {"keys": ["escape"]}, check=True)


def check_title_navigation(session, check, root, c_file):
    def nodes(view):
        session.call("wait_until_idle", {"timeout_ms": 5000}, check=True)
        return session.call("snapshot", {"view": view}, check=True)["structuredContent"]["nodes"]

    def address():
        return next(n["text"] for n in nodes("title") if n["name"] == "Type to search")

    place = str(Path(c_file).resolve().relative_to(Path(root).resolve().parent))
    check(address() == place, f"The address box shows the document from the workspace's folder on ({address()})")
    session.call("act", {"action": "focus", "view": "title", "name": "Type to search"}, check=True)
    keyboard = session.call("status", {}, check=True)["structuredContent"]["keyboard"]
    check(keyboard == "address box", f"Entering the address box begins a session ({keyboard})")
    session.call("type_text", {"text": ":1"}, check=True)
    check(address() == ":1", f"Typing replaces the whole path ({address()})")
    session.call("keys", {"keys": ["escape"]}, check=True)
    session.call("keys", {"keys": ["escape"]}, check=True)
    check(address() == place, f"Escape puts the path back ({address()})")
    session.call("run_command", {"command": "nav_parent"}, check=True)
    parent = Path(c_file).resolve().parent
    selected = [n["name"] for n in nodes("sidebar") if n["state"] & 0x40]
    check(parent == Path(root).resolve() or parent.name in selected, f"Up selects the document's folder ({selected})")
    focused = [n["role"] for n in nodes("sidebar") if n["state"] & 0x4]
    check("tree" in focused, f"Up gives the keyboard to the folder list ({focused})")
    if shutil.which("git"):
        deadline = time.monotonic() + 15
        while not any(n["name"] == "Next Change" for n in nodes("title")) and time.monotonic() < deadline:
            time.sleep(0.2)
        check(any(n["name"] == "Next Change" for n in nodes("title")),
              "The title bar steps through the changes without Review being shown")
        before = address()
        session.call("run_command", {"command": "git_next_changed_file"}, check=True)
        check(address() != before, f"Next Changed File goes to another file ({address()})")
        for command in ("git_next_change", "git_previous_change"):
            session.call("run_command", {"command": command}, check=True)
            session.call("wait_until_idle", {"timeout_ms": 5000}, check=True)
            state = session.call("status", {}, check=True)["structuredContent"]
            check(state["keyboard"] == "changes" and state["view"] == "changes",
                  f"{command} shows a change and gives it the keyboard ({state['keyboard']}, {state['view']})")
    status = nodes("status")
    check(any(Path(root).name in n["name"] for n in status if n["role"] == "menu_button"),
          "The status bar's folder button names the open folder")


def check_tree_question(session, check, name, path):
    def nodes():
        session.call("wait_until_idle", {"timeout_ms": 5000}, check=True)
        return session.call("snapshot", {}, check=True)["structuredContent"]["nodes"]

    def asked():
        return any(n["role"] == "button" and n["name"].replace("&", "") == "Yes" for n in nodes())

    shown = nodes()
    tabs = next(n for n in shown if n["role"] == "tab_list" and n["view"] == 2)
    files = next(n for n in shown if n["role"] == "tab" and n["name"] == "Files")
    session.call("act", {"action": "select", "view": "sidebar", "id": tabs["id"], "value": files["value"]}, check=True)
    row = next((n for n in nodes() if n["role"] == "tree_item" and n["name"] == name), None)
    if not row:
        check(False, f"{name} is in the Files tree")
        return
    # The key is a hash of the row's path, past what a double holds exactly
    session.call("act", {"action": "select", "view": "sidebar", "id": row["id"], "key": row["key"]}, check=True)
    row = next(n for n in nodes() if n["role"] == "tree_item" and n["name"] == name)
    check(row["state"] & 0x40, "A tree row is selected by the key the snapshot gives")
    session.call("run_command", {"command": "edit_delete"}, check=True)
    check(asked(), "Delete asks before it moves a file")
    session.call("keys", {"keys": ["escape"]}, check=True)
    check(not asked() and Path(path).exists(), "Escape closes the question and keeps the file")


def check_leaving_history(session, check, source):
    def focused():
        nodes = session.call("snapshot", {}, check=True)["structuredContent"]["nodes"]
        return {n["name"] for n in nodes if n["state"] & 0x4}

    def run(command):
        session.call("run_command", {"command": command}, check=True)
        session.call("wait_until_idle", {"timeout_ms": 5000}, timeout=10, check=True)

    session.call("open", {"path": source, "wait_s": 2}, check=True)
    run("view_history")
    keyboard = session.call("status", {}, check=True)["structuredContent"]["keyboard"]
    check(keyboard == "history", f"History takes the keyboard ({keyboard})")
    run("view_history")
    check("Document" in focused(), f"Leaving History gives the keyboard back to the document ({focused()})")
    for turn in ("first", "second"):
        run("view_history")
        run("edit_search_files")
        check("Search in files" in focused(), f"Find in Files from History takes the keyboard, the {turn} time ({focused()})")
    run("view_history")
    run("view_history")
    check("Search in files" in focused(), f"Leaving History gives the keyboard back to the search box ({focused()})")
    run("edit_search_files")
    check("Files" in focused(), f"Closing Search gives the keyboard to the folder browser ({focused()})")
    run("view_toggle_changes")
    check("Review" in focused(), f"Showing Review gives it the keyboard ({focused()})")
    run("view_toggle_changes")
    check("Files" in focused(), f"Closing Review gives the keyboard back ({focused()})")


# Hiding History, which had the keyboard, with no document to give it to: commands still have a view to run in
def check_leaving_history_with_no_document(session, check):
    for command in ("view_history", "view_history", "edit_search_files"):
        session.call("run_command", {"command": command}, check=True)
        session.call("wait_until_idle", {"timeout_ms": 5000}, timeout=10, check=True)
    nodes = session.call("snapshot", {}, check=True)["structuredContent"]["nodes"]
    focused = {n["name"] for n in nodes if n["state"] & 0x4}
    check("Search in files" in focused, f"Find in Files works after History with no document ({focused})")
    session.call("run_command", {"command": "edit_search_files"}, check=True)


# Tab reaches Load older commits, and Enter goes on to the first of them with the keyboard in the list
def check_older_commits(session, check):
    def nodes(view="commits"):
        return session.call("snapshot", {"view": view}, check=True)["structuredContent"]["nodes"]

    def wait(done):
        end = time.time() + 20
        while time.time() < end and not done():
            time.sleep(0.05)
        return done()

    def focused(role, name):
        return any(n["state"] & 0x4 and n["role"] == role and n["name"] == name for n in nodes())

    session.call("run_command", {"command": "view_history"}, check=True)
    check(wait(lambda: any(n["name"] == "Load older commits" for n in nodes())), "A long History offers older commits")
    session.call("keys", {"keys": ["tab"]}, check=True)
    check(focused("button", "Load older commits"), "Tab reaches Load older commits")
    session.call("keys", {"keys": ["enter"]}, check=True)
    check(wait(lambda: focused("list_item", "Change 5")), "Loading older commits goes to the first of them")
    session.call("keys", {"keys": ["down"]}, check=True)
    check(wait(lambda: focused("list_item", "Change 4")), "The arrow keys go on from there")


# The command palette runs what was chosen, by a press or by Enter, and holds an agent to the session's tiers
def check_palette(session, check, source, markdown):
    def text(result):
        return " ".join(c.get("text", "") for c in result["content"])

    def nodes(view=None):
        return session.call("snapshot", {"view": view} if view else {}, check=True)["structuredContent"]["nodes"]

    def choose(query, enter):
        session.call("run_command", {"command": "nav_command_palette"}, check=True)
        session.call("type_text", {"text": query}, check=True)
        session.call("wait_until_idle", {"timeout_ms": 5000}, timeout=10, check=True)
        row = next(n for n in nodes() if n["role"] == "menu_item")
        if enter:
            result = session.call("keys", {"keys": ["enter"]})
        else:
            result = session.call("press", {"view": str(row["view"]), "id": row["id"], "key": row["key"]})
        session.call("wait_until_idle", {"timeout_ms": 5000}, timeout=10, check=True)
        return row["name"], result

    session.call("open", {"path": source, "wait_s": 2}, check=True)
    for enter in (False, True):
        how = "Enter" if enter else "a press"
        for query, command in (("exit", "app_exit"), ("open console", "project_console"),
                               ("check for updates", "help_check_updates")):
            name, result = choose(query, enter)
            check(command in text(result), f"The palette's {name} is refused by {how} ({text(result)})")
        for query, label in (("go to file", "Go: Go to File..."), ("go to line", "Go: Go to Line...")):
            name, result = choose(query, enter)
            keyboard = session.call("status", {}, check=True)["structuredContent"]["keyboard"]
            check(name == label and keyboard == "address box", f"{name} opens its box by {how} ({keyboard})")
            session.call("keys", {"keys": ["escape"]}, check=True)

    # Undo and Select All act on the document, not on the box they were chosen in
    def content():
        return session.call("document_read", {}, check=True)["structuredContent"]["text"]

    if session.call("status", {}, check=True)["structuredContent"].get("mode") != "edit":
        session.call("run_command", {"command": "view_read_mode"}, check=True)
        session.call("wait_until_idle", {"timeout_ms": 5000}, timeout=10, check=True)
    before = content()
    for enter in (False, True):
        how = "Enter" if enter else "a press"
        session.call("keys", {"keys": ["ctrl+home"]}, check=True)
        session.call("type_text", {"text": "Z"}, check=True)
        typed = content()
        name, _ = choose("undo", enter)
        check(typed != before and content() == before, f"The palette's {name} undoes the typing by {how}")
        name, _ = choose("select all", enter)
        session.call("keys", {"keys": ["delete"]}, check=True)
        emptied = content()
        session.call("keys", {"keys": ["ctrl+z"]}, check=True)
        check(emptied == "" and content() == before, f"The palette's {name} selects the document by {how}")

    # The box gives the keyboard back to the control that had it, in every part of the window
    def focused():
        # A list and its current row share the list's id
        return sorted({(n["view"], n["id"]) for n in nodes() if n["state"] & 4})

    def palette_and_back(part, home):
        had = focused()
        session.call("run_command", {"command": "nav_command_palette"}, check=True)
        boxed = focused()
        session.call("keys", {"keys": ["escape"]}, check=True)
        session.call("wait_until_idle", {"timeout_ms": 5000}, timeout=10, check=True)
        check(len(had) == 1 and boxed != had and focused() == (home or had),
              f"Escape gives the keyboard back from the palette to {part} ({had}, {focused()})")

    def run(command):
        session.call("run_command", {"command": command}, check=True)
        session.call("wait_until_idle", {"timeout_ms": 5000}, timeout=10, check=True)

    palette_and_back("the document", None)
    run("edit_search_files")
    palette_and_back("Search", None)
    run("edit_search_files")
    # The palette leaves History for Code, whose control takes the keyboard
    before_history = focused()
    run("view_history")
    palette_and_back("Code", before_history)

    session.call("open", {"path": markdown, "wait_s": 2}, check=True)
    session.call("run_command", {"command": "view_read_mode"}, check=True)
    session.call("wait_until_idle", {"timeout_ms": 5000}, timeout=10, check=True)
    if session.call("status", {}, check=True)["structuredContent"].get("mode") != "read":
        session.call("run_command", {"command": "view_read_mode"}, check=True)
        session.call("wait_until_idle", {"timeout_ms": 5000}, timeout=10, check=True)
    link = next((n for n in nodes("documents") if n["role"] == "link"), None)
    if link:
        session.call("press", {"view": "documents", "id": link["id"], "key": link["key"]})
        messages = " ".join(n["name"] for n in nodes("status"))
        check("launch tier" in messages, f"A web link needs the launch tier ({messages})")
    else:
        check(False, "The Markdown page lists its link")


def check_sidebar_scroll(session, check, folder):
    folder.mkdir()
    (folder / "package.json").write_text('{"name": "scroll-test", "scripts": {"start": "node index.js"}}\n',
                                         encoding="utf-8")
    for i in range(80):
        (folder / f"file-{i:02}.txt").write_text("file\n", encoding="utf-8")
    session.call("open", {"path": str(folder), "wait_s": 2}, check=True)
    session.call("wait_until_idle", {"timeout_ms": 10000}, check=True)

    def sidebar():
        return session.call("snapshot", {"view": "sidebar"}, check=True)["structuredContent"]["nodes"]

    nodes = sidebar()
    tabs = next(n for n in nodes if n["role"] == "tab_list")
    files = next(n for n in nodes if n["role"] == "tab" and n["name"] == "Files")
    session.call("act", {"action": "select", "view": "sidebar", "id": tabs["id"], "value": files["value"]},
                 check=True)
    nodes = sidebar()
    check({n["name"] for n in nodes if n["role"] == "tab"} == {"Files", "Search"}, "Two navigation tabs")
    collections = [n for n in nodes if (n["role"], n["name"]) == ("tree", "Files")]
    scrollable = [n for n in nodes if n["role"] in {"list", "tree", "scroll_pane"} and n["actions"] & 0x0100]
    one_panel = len(collections) == 1 and len(scrollable) == 1 and scrollable[0]["role"] == "scroll_pane"
    check(one_panel, "The Files tree has one scrollable sidebar panel")
    if one_panel:
        offscreen = 0x20000  # UI_STATE_OFFSCREEN

        def root_shown(nodes):
            return any(n["role"] == "tree_item" and n["name"] == "scroll-test" and not n["state"] & offscreen
                       for n in nodes)

        # Project detection runs on a worker: the root row appears once its result is applied
        deadline = time.monotonic() + 10
        while not root_shown(nodes) and time.monotonic() < deadline:
            time.sleep(0.2)
            nodes = sidebar()
        scroll = {"action": "scroll", "view": "sidebar", "id": scrollable[0]["id"]}
        session.call("act", {**scroll, "dy": -10000}, check=True)
        top = sidebar()
        session.call("act", {**scroll, "dy": 10000}, check=True)
        bottom = sidebar()
        # The tree exposes only the rows in view, so the root is absent from the bottom rather than off screen
        check(root_shown(top) and not root_shown(bottom)
              and any(n["name"] == "file-79.txt" and not n["state"] & offscreen for n in bottom),
              "The same sidebar scrollbar moves past the project's root to the last file")


def check_format_document(session, check, source, bad_style):
    def read():
        return session.call("document_read", {}, check=True)["structuredContent"]["text"]

    def format_now():
        session.call("run_command", {"command": "edit_format_document"}, check=True)
        session.call("wait_until_idle", {"timeout_ms": 12000}, check=True)
        nodes = session.call("snapshot", {"view": "status"}, check=True)["structuredContent"]["nodes"]
        return " ".join(n.get("text", "") + n.get("name", "") for n in nodes)

    session.call("open", {"path": source, "wait_s": 2}, check=True)
    session.call("press", {"view": "status", "name": "Edit"}, check=True)
    original = read()
    message = format_now()
    if shutil.which("clang-format"):
        check("int format_example(void) {\n   return 42;\n}" in read() and "Document formatted." in message,
              f"Format Document uses the file's project style ({message})")
        check(Path(source).read_text(encoding="utf-8") == "int format_example(void){return  42;}\n",
              "Formatting leaves the file on disk untouched")
        session.call("keys", {"keys": ["ctrl+z"]}, check=True)
        check(read() == original, "Undo restores the entire unformatted document in one step")
        session.call("open", {"path": bad_style, "wait_s": 2}, check=True)
        original = read()
        message = format_now()
        check(read() == original and "clang-format rejected" in message,
              f"A failed formatter leaves the buffer unchanged and reports why ({message})")
    else:
        check(read() == original and "put it on PATH" in message,
              f"A missing formatter leaves the buffer unchanged and explains how to enable it ({message})")
    session.call("press", {"view": "status", "name": "Read"}, check=True)


def check_changes_without_text(session, check, root, names):
    """Next and Previous Change visit every changed file, those with no changes to show included."""
    def settled():
        session.call("wait_until_idle", {"timeout_ms": 5000}, check=True)
        return session.call("status", {}, check=True)["structuredContent"]

    def text_of(view, name):
        nodes = session.call("snapshot", {"view": view}, check=True)["structuredContent"]["nodes"]
        return next((n.get("text", "") for n in nodes if n["name"] == name), None)

    deadline = time.monotonic() + 15
    while text_of("title", "Next Change") is None and time.monotonic() < deadline:
        time.sleep(0.2)
    for command in ("git_next_change", "git_previous_change"):
        visited = []
        for _ in range(3 * len(names)):
            session.call("run_command", {"command": command}, check=True)
            state = settled()
            name = Path(state["document"]).name
            visited.append(name)
            place = text_of("title", "Type to search")
            check(place.endswith(name), f"The address box names the changed file shown ({place}, {name})")
            check(name != "gone.c" or state["view"] == "changes", f"A deleted file shows its removal ({state['view']})")
            if name in ("blob", "wide.txt", "large.txt"):
                check(state["view"] != "changes", f"{name} shows the file, not an empty comparison ({state['view']})")
        check(set(visited) == set(names), f"{command} visits every changed file ({visited})")
        check(visited[:len(names)] == visited[len(names):2 * len(names)], f"{command} goes round them ({visited})")

    session.call("review", {"action": "note", "path": str(Path(root, "data.bin")), "line": 1, "text": "Replace this"},
                 check=True)
    prompt = session.call("review", {"action": "prompt"}, check=True)["structuredContent"]["prompt"]
    check("Replace this" in prompt and all(c in "\n\t" or c.isprintable() for c in prompt),
          "A note on a binary file quotes none of its bytes")


def main():
    if len(sys.argv) < 3:
        print("usage: test_mcp_session.py <libdesktop_tools_dir> <rethinkify_exe>", file=sys.stderr)
        return 2

    tools_dir, exe = sys.argv[1], sys.argv[2]
    sys.path.insert(0, tools_dir)
    from mcp_client import McpError, Session, ToolError  # noqa: E402

    failures = []

    def check(ok, what):
        print(("PASS  " if ok else "FAIL  ") + what, flush=True)
        if not ok:
            failures.append(what)

    with tempfile.TemporaryDirectory() as temp:
        root, other, captures = (os.path.join(temp, name) for name in ("workspace", "second", "captures"))
        for folder in (root, other, captures):
            os.mkdir(folder)
        cpp_file = os.path.join(root, "sample.cpp")
        md_file = os.path.join(root, "notes.md")
        with open(cpp_file, "w", encoding="utf-8") as f:
            f.write("struct Widget {\n\tint value = 0;\n};\n\nint compute_answer() {\n\treturn 42;\n}\n")
        with open(md_file, "w", encoding="utf-8") as f:
            f.write("# Overview\n\n  RETHINKIFY_MCP_MARKER\n" + "x" * 500 + " RETHINKIFY_MCP_MARKER\n\n## Details\n\nMore text.\n")
        sources = os.path.join(root, "sources")
        os.mkdir(sources)
        c_file = os.path.join(sources, "navigate.c")
        header = os.path.join(sources, "navigate.h")
        implementation = os.path.join(sources, "scale.c")
        with open(c_file, "w", encoding="utf-8") as f:
            f.write('#include "navigate.h"\n'
                    "int run(void) { return scale(21); }\n"
                    "/* comment\nscale(21);\n*/\n"
                    'const char *label = "scale";\n')
        with open(header, "w", encoding="utf-8") as f:
            f.write("int scale(int value);\n")
        with open(implementation, "w", encoding="utf-8") as f:
            f.write('#include "navigate.h"\nint scale(int value) { return value * 2; }\n')
        link_file = os.path.join(root, "links.md")
        with open(link_file, "w", encoding="utf-8") as f:
            f.write("# Links\n\n[A page](https://example.invalid/page)\n")
        csv_file = os.path.join(root, "table.csv")
        malformed_csv = os.path.join(root, "malformed.csv")
        scope_file = os.path.join(root, "scope.c")
        format_file = os.path.join(root, "format source.c")
        bad_style = os.path.join(root, "format-error", "example.c")
        os.mkdir(os.path.dirname(bad_style))
        Path(csv_file).write_text('Name,Note\none,"a,b\nand ""quotes""",\ntwo\n', encoding="utf-8")
        Path(malformed_csv).write_text('Name\n"unterminated\n', encoding="utf-8")
        Path(scope_file).write_text("int scope_example(void)\n{\n    int n = 0;\n" + "    n++;\n" * 100
                                    + "    return n;\n}\n", encoding="utf-8")
        Path(format_file).write_text("int format_example(void){return  42;}\n", encoding="utf-8")
        Path(bad_style).write_text("int format_error(void){return  1;}\n", encoding="utf-8")
        Path(root, ".clang-format").write_text("BasedOnStyle: LLVM\nIndentWidth: 3\n"
                                               "AllowShortFunctionsOnASingleLine: None\n", encoding="utf-8")
        Path(bad_style).with_name(".clang-format").write_text("NotAClangFormatOption: true\n", encoding="utf-8")
        build_tree = Path(root, "output")
        build_tree.mkdir()
        (build_tree / "CMakeCache.txt").write_text("CMAKE_PROJECT_NAME:STATIC=sample\n", encoding="utf-8")
        (build_tree / "generated.c").write_text("/* RETHINKIFY_MCP_MARKER */\n", encoding="utf-8")
        with open(os.path.join(root, "package.json"), "w", encoding="utf-8") as f:
            f.write('{"name": "sample", "scripts": {"start": "node index.js", "test": "node test.js"}}\n')

        # A repository whose last commit the agent's change is read against: the test's own git, never Rethinkify's
        git = shutil.which("git")
        if git:
            def run_git(folder, *args):
                subprocess.run([git, "-c", "user.name=test", "-c", "user.email=test@example.com", *args],
                               cwd=folder, check=True, capture_output=True)
            deleted = Path(root, "deleted.c")
            emptied = Path(root, "emptied.c")
            original = "int restored_file(void) { return 42; }\n"
            deleted.write_text(original, encoding="utf-8")
            emptied.write_text(original, encoding="utf-8")
            run_git(root, "init", "-q")
            run_git(root, "add", "-A")
            run_git(root, "commit", "-qm", "start")
            deleted.unlink()
            emptied.write_text("", encoding="utf-8")
            second = Path(other, "second.c")
            Path(other, "dd.ps1").write_text("# project\n", encoding="utf-8")
            Path(other, "dd").write_text("# project\n", encoding="utf-8")
            second.write_text("int second;\n", encoding="utf-8")
            run_git(other, "init", "-q")
            run_git(other, "add", "-A")
            run_git(other, "commit", "-qm", "start")
            second.write_text("int changed_second;\n", encoding="utf-8")
            with open(cpp_file, "w", encoding="utf-8") as f:
                f.write("struct Widget {\n\tint value = 0;\n};\n\nint compute_answer() {\n\ttry\n\t{\n"
                        "\t\treturn 42;\n\t}\n\tcatch (...)\n\t{\n\t}\n\treturn 0;\n}\n")

        try:
            with Session(exe, args=[root], allow="write,capture", timeout=60) as session:
                info = session.server.get("serverInfo", {})
                check(info.get("name") == "rethinkify", f"serverInfo names rethinkify ({info.get('name')})")
                check("document_read" in session.server.get("instructions", ""), "instructions describe rethinkify tools")

                tools = set(session.tools())
                expected = {"open", "document_read", "document_edit", "search_files", "symbols", "git_status",
                            "review", "projects", "references"}
                check(expected.issubset(tools), f"rethinkify tools offered ({sorted(expected & tools)})")

                empty = session.call("snapshot", {"view": "documents"}, check=True)["structuredContent"]["nodes"]
                texts = [n["name"] + n.get("text", "") for n in empty]
                check(any("No file is open" in t for t in texts) and any("Open Folder" in t for t in texts),
                      f"An empty view says so and offers Open Folder ({texts})")
                for folder in (other, root):
                    session.call("open", {"path": folder, "wait_s": 5}, check=True)
                empty = session.call("snapshot", {"view": "documents"}, check=True)["structuredContent"]["nodes"]
                recent = [n for n in empty if n["role"] == "list_item"]
                names = [n["name"] for n in recent]
                check(names[:1] == [other] and root not in names,
                      f"An empty view lists the other recent folders ({names})")
                session.call("act", {"action": "focus", "view": "documents", "id": recent[0]["id"]}, check=True)
                session.call("keys", {"keys": ["home", "enter"]}, check=True)
                session.call("wait_until_idle", check=True)
                folder = session.call("status", check=True)["structuredContent"].get("folder")
                check(folder == other, f"A recent folder opens from the empty view ({folder})")
                check_leaving_history_with_no_document(session, check)
                session.call("open", {"path": root, "wait_s": 5}, check=True)

                title = session.call("snapshot", {"view": "title"}, check=True)["structuredContent"]["nodes"]
                check(any(n["role"] == "image" and n["name"] == "Rethinkify: Recent workspaces" for n in title),
                      "The title bar exposes Rethinkify's icon")
                title_tabs = {n["name"]: n for n in title if n["role"] == "tab"}
                check(set(title_tabs) == {"Code", "History"} and title_tabs["Code"]["state"] & 0x40,
                      "The title bar starts in Code")
                for name in ("History", "Code"):
                    session.call("act", {"action": "select", "view": "title", "name": "Show",
                                         "value": title_tabs[name]["value"]}, check=True)
                    if name == "History":
                        session.call("wait_until_idle", {"timeout_ms": 20000}, check=True)
                        def history_names(view):
                            return [n["name"] for n in session.call("snapshot", {"view": view}, check=True)["structuredContent"]["nodes"]]
                        if git:
                            check("start" in history_names("commits"), "History lists the fixture commit")
                            check("deleted.c" in history_names("changed-files"), "History lists the committed files")
                            check("start" in history_names("patch"), "The diff identifies the selected commit")
                            rows = session.call("snapshot", {"view": "changed-files"}, check=True)["structuredContent"]["nodes"]
                            sample = next(n for n in rows if n["name"] == "sample.cpp")
                            session.call("act", {"action": "select", "view": "changed-files",
                                                 "id": sample["id"], "key": sample["key"]}, check=True)
                            session.call("wait_until_idle", {"timeout_ms": 20000}, check=True)
                            check(any(n.endswith("sample.cpp") for n in history_names("patch")),
                                  "Selecting another changed file replaces the diff")
                            session.call("keys", {"keys": ["f5"]}, check=True)
                            session.call("wait_until_idle", {"timeout_ms": 20000}, check=True)
                            check("deleted.c" in history_names("changed-files") and
                                  any(n.endswith("sample.cpp") for n in history_names("patch")),
                                  "F5 reloads History and preserves the selected file")
                            session.call("act", {"action": "focus", "view": "title", "name": "Type to search"},
                                         check=True)
                            session.call("type_text", {"text": "start"}, check=True)
                            session.call("keys", {"keys": ["enter"]}, check=True)
                            session.call("run_command", {"command": "git_next_change"}, check=True)
                            session.call("wait_until_idle", {"timeout_ms": 5000}, check=True)
                            keyboard = session.call("status", {}, check=True)["structuredContent"]["keyboard"]
                            check("start" in history_names("patch") and keyboard == "history",
                                  f"The address box finds a commit, and Next Change steps through it ({keyboard})")
                check_navigation(session, check, c_file, md_file)
                check_document_views(session, check, scope_file, csv_file, malformed_csv)
                check_address_list(session, check, scope_file)
                check_leaving_history(session, check, c_file)
                check_palette(session, check, c_file, link_file)
                check_tree_question(session, check, "table.csv", csv_file)
                check_format_document(session, check, format_file, bad_style)

                # 1. Open C++ file at line 5 and read it.
                opened = session.call("open", {"path": cpp_file, "line": 5}, check=True)["structuredContent"]
                check("sample.cpp" in (opened.get("document") or ""), f"open loads sample.cpp ({opened.get('document')})")

                read = session.call("document_read", {"start_line": 1, "line_count": 10}, check=True)["structuredContent"]
                check("compute_answer" in read.get("text", "") and read.get("total_lines", 0) >= 6,
                      "document_read returns file text and line count")

                # 2. Query file & workspace C++ symbols.
                file_syms = session.call("symbols", {"scope": "file"}, check=True)["structuredContent"]
                names = {s["name"] for s in file_syms.get("symbols", [])}
                check("Widget" in names and "compute_answer" in names, f"symbols(file) finds C++ declarations ({names})")

                ws_syms = session.call("symbols", {"scope": "workspace", "query": "compute"},
                                       check=True)["structuredContent"]
                ws_names = {s["name"] for s in ws_syms.get("symbols", [])}
                check("compute_answer" in ws_names, f"symbols(workspace) finds compute_answer ({ws_names})")

                # 3. Edit a line via document_edit and save to a new copy, then verify on disk.
                saved_copy = os.path.join(root, "saved.cpp")
                edited = session.call("document_edit", {
                    "start_line": 1,
                    "end_line": 1,
                    "text": "struct Gadget {",
                    "save_as": saved_copy,
                }, check=True)["structuredContent"]
                check(edited.get("saved") is True and os.path.exists(saved_copy), "document_edit edits and saves copy")
                with open(saved_copy, "r", encoding="utf-8") as f:
                    check("struct Gadget {" in f.read(), "saved copy contains edited line")

                # 4. Search across workspace files.
                found = session.call("search_files", {"query": "RETHINKIFY_MCP_MARKER"}, check=True)["structuredContent"]
                check(found["settled"], "Search settles once the results arrive")
                positions = [(m["line"], m["column"]) for m in found["matches"] if Path(m["file"]).name == "notes.md"]
                check(positions == [(3, 3), (4, 502)], f"Trimmed and clipped previews keep source positions ({positions})")
                check(all(Path(m["file"]).name != "generated.c" for m in found["matches"]),
                      "A CMake build tree is not searched")

                # 5. git status, and the review of what changed since HEAD.
                gs = session.call("git_status", {}, check=True)["structuredContent"]
                check(isinstance(gs.get("repositories"), list), "git_status returns repositories list")

                if git:
                    repo = gs["repositories"][0]
                    # The compact status bar hides the repository label first.
                    session.call("resize_window", {"width": 1440, "height": 800}, check=True)
                    status_nodes = session.call("snapshot", {"view": "status"}, check=True)["structuredContent"]["nodes"]
                    check(any(n["role"] == "text" and repo["branch"] in n["name"] for n in status_nodes)
                          and any(n["role"] == "menu_button" and repo["name"] in n["name"] for n in status_nodes),
                          "The status bar names the folder in its button and the branch beside it")
                    rv = session.call("review", {}, check=True)["structuredContent"]
                    files = {f["rel_path"]: f for f in rv.get("files", [])}
                    sample = files.get("sample.cpp", {})
                    check(sample.get("group") == "to_review", f"review lists sample.cpp to review ({sample.get('group')})")
                    check("saved.cpp" in files, "and lists the new file")
                    check(files.get("deleted.c", {}).get("code") == "D", "Review lists a file deleted before checkpoint")
                    session.call("review", {"action": "note", "path": cpp_file, "line": 10,
                                            "text": "Handle the error"}, check=True)
                    prompt = session.call("review", {"action": "prompt"}, check=True)["structuredContent"]["prompt"]
                    check("sample.cpp:10 - Handle the error" in prompt, "the prompt holds the note")
                    cp = session.call("review", {"action": "checkpoint"}, check=True)["structuredContent"]
                    check(cp.get("since_checkpoint") is True and not cp.get("files"),
                          f"a checkpoint leaves nothing to review ({len(cp.get('files', []))} files)")
                    with open(md_file, "a", encoding="utf-8") as f:
                        f.write("\nA line the agent added.\n")
                    after = session.call("review", {"refresh": True}, check=True)["structuredContent"]
                    check([f["rel_path"] for f in after.get("files", [])] == ["notes.md"],
                          f"the next turn alone is reviewed ({[f['rel_path'] for f in after.get('files', [])]})")
                    deleted.write_text(original, encoding="utf-8")
                    emptied.write_text(original, encoding="utf-8")
                    after = session.call("review", {"refresh": True}, check=True)["structuredContent"]
                    files = {f["rel_path"]: f for f in after["files"]}
                    check(files.get("deleted.c", {}).get("code") == "A",
                          "Restoring a file with HEAD-identical bytes counts as an addition since checkpoint")
                    check(files.get("emptied.c", {}).get("code") == "M",
                          "Writing a checkpointed empty file counts as a modification, not an addition")
                    session.call("open", {"path": str(deleted), "wait_s": 2}, check=True)
                    session.call("run_command", {"command": "git_show_changes"}, check=True)
                    session.call("wait_until_idle", {"timeout_ms": 5000}, check=True)
                    nodes = session.call("snapshot", {"view": "status"}, check=True)["structuredContent"]["nodes"]
                    check(any("deleted.c: +1 \u22120 against the checkpoint" in (n.get("text", "") + n["name"])
                              for n in nodes), "Changes shows the restored file added against the checkpoint")
                    session.call("run_command", {"command": "git_show_changes"}, check=True)

                    session.call("run_command", {"command": "view_changes_inline"}, check=True)
                    session.call("wait_until_idle", {"timeout_ms": 5000}, check=True)
                    check(session.call("status", {}, check=True)["structuredContent"]["view"] != "changes",
                          "Read keeps a HEAD-identical file in source view despite a review checkpoint")
                    session.call("run_command", {"command": "view_changes_markers"}, check=True)

                # 6. Projects found from manifests.
                pj = session.call("projects", {}, check=True)["structuredContent"]
                kinds = [p["kind"] for p in pj.get("projects", [])]
                check("Node" in kinds and any(p["run"] for p in pj.get("projects", [])),
                      f"projects finds the Node project and its run command ({kinds})")

                # 7. Toggle the Review queue via run_command.
                session.call("run_command", {"command": "view_toggle_changes"}, check=True)
                st_chg = session.call("status", {}, check=True)["structuredContent"]
                check(st_chg.get("panel") == "review", f"view_toggle_changes opens the Review queue ({st_chg.get('panel')})")
                session.call("run_command", {"command": "view_toggle_changes"}, check=True)

                # 8. Lexical references.
                refs = session.call("references", {"symbol": "compute_answer"}, check=True)["structuredContent"]
                check(refs.get("total", 0) >= 1, f"references finds compute_answer ({refs.get('total')})")

                if git:
                    session.call("run_command", {"command": "review_checkpoint"}, check=True)
                    session.call("open", {"path": other, "wait_s": 3}, check=True)
                    rv = session.call("review", {"refresh": True}, check=True)["structuredContent"]
                    state = session.call("status", {}, check=True)["structuredContent"]
                    prompt = session.call("review", {"action": "prompt"}, check=True)["structuredContent"]["prompt"]
                    check(rv.get("baseline") == "HEAD" and state.get("notes") == 0
                          and "Handle the error" not in prompt
                          and [f["rel_path"] for f in rv["files"]] == ["second.c"],
                          "A workspace switch drops its old checkpoint, notes and queued review")
                    check_folder_changes(session, check, second)
                    session.call("press", {"view": "title", "name": "Rethinkify: Recent workspaces"}, check=True)
                    session.call("keys", {"keys": ["home", "down", "enter"]}, check=True)
                    session.call("wait_until_idle", {"timeout_ms": 10000}, check=True)
                    state = session.call("status", {}, check=True)["structuredContent"]
                    check(Path(state["folder"]).resolve() == Path(root).resolve(),
                          "The app icon opens the previous workspace from the recent list")

                check_sidebar_scroll(session, check, Path(temp, "sidebar-scroll"))
                code = session.close()
                check(code == 0, f"session closes cleanly (exit code {code})")
            if git:
                with Session(exe, args=[c_file], cwd=other, allow="write,capture", timeout=60) as session:
                    session.call("wait_until_idle", {"timeout_ms": 20000}, check=True)
                    state = session.call("status", {}, check=True)["structuredContent"]
                    check(Path(state["folder"]).resolve() == Path(root).resolve()
                          and Path(state["document"]).resolve() == Path(c_file).resolve(),
                          "Launching a nested C file from an unrelated directory opens its Git workspace")
                    found = session.call("search_files", {"query": "RETHINKIFY_MCP_MARKER"}, check=True)
                    check(any(Path(m["file"]).name == "notes.md" for m in found["structuredContent"]["matches"]),
                          "Direct file launch indexes the workspace beyond the file's parent")
                    check_navigation(session, check, c_file, md_file)
                    check_changes_place(session, check, scope_file)
                    session.call("open", {"path": c_file, "line": 2, "wait_s": 2}, check=True)
                    session.call("wait_until_idle", {"timeout_ms": 5000}, check=True)
                    check_title_navigation(session, check, root, c_file)
                mixed = Path(temp, "mixed")
                mixed.mkdir()
                before = {"blob": b"\x00\x01" * 200, "data.bin": bytes(range(256)), "gone.bin": bytes(range(256)),
                          "gone.c": b"int gone;\n", "large.txt": b"a line of a large file\n" * 110000,
                          "plain.c": b"int plain;\n", "wide.txt": "wide\n".encode("utf-16")}
                after = {"blob": b"\x00\x02" * 200, "data.bin": bytes(range(255, -1, -1)),
                         "large.txt": b"changed\n" + before["large.txt"], "plain.c": b"int changed;\n",
                         "wide.txt": "changed\n".encode("utf-16")}
                for name, data in before.items():
                    (mixed / name).write_bytes(data)
                run_git(mixed, "init", "-q")
                run_git(mixed, "add", "-A")
                run_git(mixed, "commit", "-qm", "start")
                for name in before:
                    if name in after:
                        (mixed / name).write_bytes(after[name])
                    else:
                        (mixed / name).unlink()
                with Session(exe, args=[str(mixed)], allow="write", timeout=60) as session:
                    session.call("wait_until_idle", {"timeout_ms": 20000}, check=True)
                    check_changes_without_text(session, check, mixed, before)
                long = Path(temp, "long")
                long.mkdir()
                run_git(long, "init", "-q")
                commits = "".join(f"commit HEAD\ncommitter Test <test@example.com> {1700000000 + i} +0000\n"
                                  f"data <<END\nChange {i}\nEND\nM 100644 inline a.txt\ndata <<END\n{i}\nEND\n\n"
                                  for i in range(1, 206))
                subprocess.run([git, "fast-import", "--quiet"], cwd=long, input=commits.encode(), check=True)
                run_git(long, "reset", "-q", "--hard")
                with Session(exe, args=[str(long)], allow="write", timeout=60) as session:
                    session.call("wait_until_idle", {"timeout_ms": 20000}, check=True)
                    check_older_commits(session, check)
        except (McpError, ToolError, ValueError, OSError) as e:
            check(False, f"rethinkify MCP session ran: {e}")

    print(f"{len(failures)} failed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
