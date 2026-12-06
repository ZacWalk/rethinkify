#!/usr/bin/env python3
"""End-to-end headless MCP session test for Rethinkify: exercises open, document_read, document_edit, search_files,
symbols, references, explore_info, change_briefing, code_quality, review, projects and git_status."""

import os
import shutil
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True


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

    with tempfile.TemporaryDirectory() as root:
        cpp_file = os.path.join(root, "sample.cpp")
        md_file = os.path.join(root, "notes.md")
        with open(cpp_file, "w", encoding="utf-8") as f:
            f.write("struct Widget {\n\tint value = 0;\n};\n\nint compute_answer() {\n\treturn 42;\n}\n")
        with open(md_file, "w", encoding="utf-8") as f:
            f.write("# Overview\n\nSome searchable marker: RETHINKIFY_MCP_MARKER\n\n## Details\n\nMore text.\n")
        with open(os.path.join(root, "package.json"), "w", encoding="utf-8") as f:
            f.write('{"name": "sample", "scripts": {"start": "node index.js", "test": "node test.js"}}\n')

        # A repository whose last commit the agent's change is read against: the test's own git, never Rethinkify's
        git = shutil.which("git")
        if git:
            def run_git(*args):
                subprocess.run([git, *args], cwd=root, check=True, capture_output=True)
            run_git("init", "-q")
            run_git("-c", "user.name=test", "-c", "user.email=test@example.com", "add", "-A")
            run_git("-c", "user.name=test", "-c", "user.email=test@example.com", "commit", "-q", "-m", "start")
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

                session.call("wait_until_idle", {"timeout_s": 20}, check=True)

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
                check(found.get("total", 0) >= 1 and any("notes.md" in m["file"] for m in found.get("matches", [])),
                      f"search_files locates RETHINKIFY_MCP_MARKER in notes.md ({found.get('total')})")

                # 5. git status, and the review of what changed since HEAD.
                gs = session.call("git_status", {}, check=True)["structuredContent"]
                check(isinstance(gs.get("repositories"), list), "git_status returns repositories list")

                if git:
                    rv = session.call("review", {}, check=True)["structuredContent"]
                    files = {f["rel_path"]: f for f in rv.get("files", [])}
                    sample = files.get("sample.cpp", {})
                    kinds = {s["kind"] for s in sample.get("findings", [])}
                    check(sample.get("group") == "needs_eyes" and "error_swallowed" in kinds,
                          f"review finds the swallowed error in sample.cpp ({sample.get('group')}, {sorted(kinds)})")
                    check("saved.cpp" in files, "and lists the new file")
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

                # 6. Projects found from manifests.
                pj = session.call("projects", {}, check=True)["structuredContent"]
                kinds = [p["kind"] for p in pj.get("projects", [])]
                check("Node" in kinds and any(p["run"] for p in pj.get("projects", [])),
                      f"projects finds the Node project and its run command ({kinds})")

                # 7. Toggle the Review queue via command_run.
                session.call("command_run", {"command": "view_toggle_changes"}, check=True)
                st_chg = session.call("ui_state", {}, check=True)["structuredContent"]
                check(st_chg.get("panel") == "review", f"view_toggle_changes opens the Review queue ({st_chg.get('panel')})")
                session.call("command_run", {"command": "view_toggle_changes"}, check=True)

                # 8. Lexical references tool & Explore mode (Map / Dependencies / Hotspots + Sidebar Overview filter).
                refs = session.call("references", {"symbol": "compute_answer"}, check=True)["structuredContent"]
                check(refs.get("total", 0) >= 1, f"references finds compute_answer ({refs.get('total')})")

                exp_open = session.call("explore_info", {"open": True, "lens": "map", "color": "language"},
                                        check=True)["structuredContent"]
                check(exp_open.get("explore_open") is True and exp_open.get("total_files", 0) >= 2,
                      f"explore_info opens Explore map ({exp_open.get('total_files')} files)")
                st_exp = session.call("ui_state", {}, check=True)["structuredContent"]
                check(st_exp.get("view") == "explore" and st_exp.get("explore_lens") == "map",
                      f"ui_state reports Explore map ({st_exp.get('view')}/{st_exp.get('explore_lens')})")

                session.call("explore_info", {"lens": "changes"}, check=True)
                st_ch = session.call("ui_state", {}, check=True)["structuredContent"]
                check(st_ch.get("explore_lens") == "changes", "switches Explore lens to changes")

                session.call("explore_info", {"lens": "map", "color": "health"}, check=True)
                st_hl = session.call("ui_state", {}, check=True)["structuredContent"]
                check(st_hl.get("explore_color") == "health", "switches Explore color to health")

                session.call("explore_info", {"lens": "dependencies", "dep_scope": "dsm"}, check=True)
                st_dsm = session.call("ui_state", {}, check=True)["structuredContent"]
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
                st_hot = session.call("ui_state", {}, check=True)["structuredContent"]
                check(st_hot.get("explore_lens") == "hotspots", "switches Explore lens to hotspots")

                session.call("explore_info", {"lens": "trends"}, check=True)
                st_tr = session.call("ui_state", {}, check=True)["structuredContent"]
                check(st_tr.get("explore_lens") == "trends", "switches Explore lens to trends")

                session.call("explore_info", {"open": False, "filter_category": "cpp_source"}, check=True)
                st_flt = session.call("ui_state", {}, check=True)["structuredContent"]
                check(st_flt.get("view") != "explore" and "C/C++" in (st_flt.get("sidebar_filter") or ""),
                      f"closes Explore and filters sidebar ({st_flt.get('sidebar_filter')})")
                session.call("explore_info", {"filter_category": "clear"}, check=True)

                session.call("command_run", {"command": "view_sidebar_overview"}, check=True)
                st_ov_off = session.call("ui_state", {}, check=True)["structuredContent"]
                check(st_ov_off.get("sidebar_overview") is False, "view_sidebar_overview hides sidebar charts")
                session.call("command_run", {"command": "view_sidebar_overview"}, check=True)

                code = session.close()
                check(code == 0, f"session closes cleanly (exit code {code})")
        except (McpError, ToolError, ValueError, OSError) as e:
            check(False, f"rethinkify MCP session ran: {e}")

    print(f"{len(failures)} failed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
