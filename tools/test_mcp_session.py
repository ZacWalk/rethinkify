#!/usr/bin/env python3
"""End-to-end headless MCP session test for Rethinkify: exercises open, document_read, document_edit, search_files,
symbols, references, explore_info, change_briefing, code_quality, review, projects and git_status."""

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
    session.call("press", {"view": "status", "name": "Navigate"}, check=True)
    bar = session.call("snapshot", {"view": "status"}, check=True)["structuredContent"]["nodes"]
    if any(n["name"] == "Markers" for n in bar):
        session.call("press", {"view": "status", "name": "Markers"}, check=True)
    session.call("wait_until_idle", {"timeout_ms": 5000}, check=True)
    state = session.call("status", {}, check=True)["structuredContent"]
    check(state.get("view") == "markdown" and state.get("mode") == "navigate",
          f"Navigate renders Markdown ({state.get('view')}, {state.get('mode')})")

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
    session.call("press", {"view": "status", "name": "Navigate"}, check=True)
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

    if session.call("status", {}, check=True)["structuredContent"]["mode"] != "navigate":
        session.call("run_command", {"command": "view_navigate_mode"}, check=True)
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
        for button in ("Inline", "Side by side", "Edit", "Navigate", "Markers"):
            session.call("press", {"view": "status", "name": button}, check=True)
            session.call("wait_until_idle", {"timeout_ms": 5000}, check=True)
            bar = nodes("status")
            state = session.call("status", {}, check=True)["structuredContent"]
            layouts = [n for n in bar if n["name"] in ("Markers", "Inline", "Side by side")]
            if button == "Edit":
                check(state["mode"] == "edit" and not layouts and state["view"] != "changes",
                      "Edit keeps the source and hides the Navigate layouts")
                continue
            selected = [n["name"] for n in layouts if n["state"] & 0x10]
            check(state["mode"] == "navigate" and selected == ["Side by side" if button == "Navigate" else button],
                  f"Navigate keeps the selected layout ({selected})")
            if button != "Markers":
                check(any("against HEAD" in n.get("text", "") + n["name"] for n in bar),
                      f"{button} shows the working document against HEAD")
            else:
                check(state["view"] != "changes", "Markers restores the normal source view")
        session.call("run_command", {"command": "nav_back"}, check=True)
        check(session.call("status", {}, check=True)["structuredContent"]["view"] == "folder changes",
              "Back restores the folder changes")


def check_sidebar_scroll(session, check, folder):
    folder.mkdir()
    (folder / "package.json").write_text('{"name": "scroll-test", "scripts": {"start": "node index.js"}}\n',
                                         encoding="utf-8")
    for i in range(80):
        (folder / f"file-{i:02}.txt").write_text("file\n", encoding="utf-8")
    session.call("open", {"path": str(folder), "wait_s": 2}, check=True)
    session.call("wait_until_idle", {"timeout_ms": 10000}, check=True)
    session.call("explore_info", {"filter_category": "clear"}, check=True)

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
    session.call("press", {"view": "status", "name": "Navigate"}, check=True)


def check_explore_history(session, check, source, capture):
    def state():
        return session.call("status", {}, check=True)["structuredContent"]

    def navigate(direction):
        session.call("run_command", {"command": f"nav_{direction}"}, check=True)
        return state()

    def canvas():
        session.call("explore_info", {}, check=True)
        session.call("screenshot", {"path": capture, "overwrite": True}, check=True)
        return [n for n in session.call("snapshot", {"view": "explore"}, check=True)["structuredContent"]["nodes"]
                if n.get("key")]

    def click(name, role):
        tile = next((n for n in canvas() if n["name"] == name and n["role"] == role), None)
        check(tile is not None, f"Explore shows {name} as a {role}")
        if tile is None:
            return False
        session.call("act", {"action": "press", "view": "explore", "id": tile["id"], "key": tile["key"]},
                     check=True)
        return True

    if click("sources", "group"):
        check(state().get("explore_folder") == "sources", "Clicking the Map folder zooms into it")
        back = navigate("back")
        check(back.get("explore_lens") == "map" and not back.get("explore_folder"), "Back restores the root Map")
        check(navigate("forward").get("explore_folder") == "sources", "Forward restores the Map folder")
        if click("navigate.c", "button"):
            check(state()["view"] != "explore", "A Map file opens in Code")
            back = navigate("back")
            check(back.get("explore_lens") == "map" and back.get("explore_folder") == "sources",
                  "One Back from Code restores the Map folder")
            forward = navigate("forward")
            check(forward["view"] != "explore" and Path(forward["document"]).name == "navigate.c",
                  "Forward returns from the Map to the file in Code")

    session.call("explore_info", {"open": False}, check=True)
    session.call("open", {"path": source, "wait_s": 2}, check=True)
    session.call("explore_info", {"open": True, "lens": "dependencies", "dep_scope": "file"}, check=True)
    if click("navigate.h", "button"):
        check(any(n["name"] == "scale.c" for n in canvas()), "Pivoting on navigate.h shows its other dependent")
        session.call("explore_info", {"open": False}, check=True)
        check(navigate("back").get("explore_lens") == "dependencies"
              and any(n["name"] == "scale.c" for n in canvas()),
              "Back restores navigate.h's graph rather than the active editor file's graph")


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
                            "review", "projects", "references", "explore_info", "change_briefing", "code_quality"}
                check(expected.issubset(tools), f"rethinkify tools offered ({sorted(expected & tools)})")

                title = session.call("snapshot", {"view": "title"}, check=True)["structuredContent"]["nodes"]
                check(any(n["role"] == "image" and n["name"] == "Rethinkify: Recent workspaces" for n in title),
                      "The title bar exposes Rethinkify's icon")
                title_tabs = {n["name"]: n for n in title if n["role"] == "tab"}
                check(set(title_tabs) == {"Navigate", "History"} and title_tabs["Navigate"]["state"] & 0x40,
                      "The title bar starts in Navigate")
                for name in ("History", "Navigate"):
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
                check_navigation(session, check, c_file, md_file)
                check_document_views(session, check, scope_file, csv_file, malformed_csv)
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

                # 5. git status, and the review of what changed since HEAD.
                gs = session.call("git_status", {}, check=True)["structuredContent"]
                check(isinstance(gs.get("repositories"), list), "git_status returns repositories list")

                if git:
                    repo = gs["repositories"][0]
                    # The compact status bar hides the repository label first.
                    session.call("resize_window", {"width": 1440, "height": 800}, check=True)
                    status_nodes = session.call("snapshot", {"view": "status"}, check=True)["structuredContent"]["nodes"]
                    check(any(n["role"] == "text" and repo["name"] in n["name"] and repo["branch"] in n["name"]
                              for n in status_nodes), "The current repository and branch are plain status text")
                    rv = session.call("review", {}, check=True)["structuredContent"]
                    files = {f["rel_path"]: f for f in rv.get("files", [])}
                    sample = files.get("sample.cpp", {})
                    kinds = {s["kind"] for s in sample.get("findings", [])}
                    check(sample.get("group") == "needs_eyes" and "error_swallowed" in kinds,
                          f"review finds the swallowed error in sample.cpp ({sample.get('group')}, {sorted(kinds)})")
                    check("saved.cpp" in files, "and lists the new file")
                    check(files.get("deleted.c", {}).get("code") == "D", "Review lists a file deleted before checkpoint")
                    session.call("review", {"action": "note", "path": cpp_file, "line": 10,
                                            "text": "Handle the error"}, check=True)
                    prompt = session.call("review", {"action": "prompt"}, check=True)["structuredContent"]["prompt"]
                    check("sample.cpp:10 - Handle the error" in prompt and "error_swallowed" in prompt,
                          "the prompt holds the note and the finding")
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

                    session.call("press", {"view": "status", "name": "Inline"}, check=True)
                    session.call("wait_until_idle", {"timeout_ms": 5000}, check=True)
                    check(session.call("status", {}, check=True)["structuredContent"]["view"] != "changes",
                          "Navigate keeps a HEAD-identical file in source view despite a review checkpoint")
                    session.call("press", {"view": "status", "name": "Markers"}, check=True)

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

                # 8. Lexical references tool & Explore mode (Map / Dependencies / Hotspots + Sidebar Overview filter).
                refs = session.call("references", {"symbol": "compute_answer"}, check=True)["structuredContent"]
                check(refs.get("total", 0) >= 1, f"references finds compute_answer ({refs.get('total')})")

                exp_open = session.call("explore_info", {"open": True, "lens": "map", "color": "language"},
                                        check=True)["structuredContent"]
                check(exp_open.get("explore_open") is True and exp_open.get("total_files", 0) >= 2,
                      f"explore_info opens Explore map ({exp_open.get('total_files')} files)")
                st_exp = session.call("status", {}, check=True)["structuredContent"]
                check(st_exp.get("view") == "explore" and st_exp.get("explore_lens") == "map",
                      f"status reports Explore map ({st_exp.get('view')}/{st_exp.get('explore_lens')})")
                session.call("screenshot", {"path": os.path.join(captures, "explore.png")}, check=True)
                nodes = session.call("snapshot", {"view": "explore"}, check=True)["structuredContent"]["nodes"]
                check(any(n["role"] == "button" and n["name"] == "sample.cpp" and n.get("key", 0) for n in nodes),
                      "The Explore canvas lays out a clickable map tile for sample.cpp")
                check_explore_history(session, check, c_file, os.path.join(captures, "explore.png"))

                session.call("explore_info", {"lens": "changes"}, check=True)
                st_ch = session.call("status", {}, check=True)["structuredContent"]
                check(st_ch.get("explore_lens") == "changes", "switches Explore lens to changes")

                session.call("explore_info", {"lens": "map", "color": "health"}, check=True)
                st_hl = session.call("status", {}, check=True)["structuredContent"]
                check(st_hl.get("explore_color") == "health", "switches Explore color to health")

                session.call("explore_info", {"lens": "dependencies", "dep_scope": "dsm"}, check=True)
                st_dsm = session.call("status", {}, check=True)["structuredContent"]
                check(st_dsm.get("explore_lens") == "dependencies", "switches Explore lens to dependencies (DSM)")

                cb = session.call("change_briefing", {}, check=True)["structuredContent"]
                check("workspace_avg_health" in cb and "workspace_nccd" in cb and "files" in cb,
                      f"change_briefing returns structured metrics (health={cb.get('workspace_avg_health')})")

                cq = session.call("code_quality", {"limit": 5}, check=True)["structuredContent"]
                check("cycles" in cq and "worst_files" in cq and "complex_functions" in cq and "folders" in cq,
                      f"code_quality returns workspace audit + folders (health={cq.get('avg_health')}, cycles={cq.get('cycle_count')})")
                cq_file = session.call("code_quality", {"path": "sample.cpp"}, check=True)["structuredContent"]
                check("health_score" in cq_file and "complex_functions" in cq_file and "penalties" in cq_file and "reasons" in cq_file,
                      f"code_quality(path) inspects sample.cpp with penalties (health={cq_file.get('health_score')})")

                session.call("explore_info", {"lens": "hotspots"}, check=True)
                st_hot = session.call("status", {}, check=True)["structuredContent"]
                check(st_hot.get("explore_lens") == "hotspots", "switches Explore lens to hotspots")

                session.call("explore_info", {"lens": "trends"}, check=True)
                st_tr = session.call("status", {}, check=True)["structuredContent"]
                check(st_tr.get("explore_lens") == "trends", "switches Explore lens to trends")

                session.call("explore_info", {"open": False}, check=True)
                session.call("explore_info", {"filter_category": "cpp_source"}, check=True)
                st_flt = session.call("status", {}, check=True)["structuredContent"]
                check(st_flt.get("view") != "explore" and "C/C++" in (st_flt.get("sidebar_filter") or ""),
                      f"closes Explore and filters sidebar ({st_flt.get('sidebar_filter')})")
                session.call("explore_info", {"filter_category": "clear"}, check=True)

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
        except (McpError, ToolError, ValueError, OSError) as e:
            check(False, f"rethinkify MCP session ran: {e}")

    print(f"{len(failures)} failed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
