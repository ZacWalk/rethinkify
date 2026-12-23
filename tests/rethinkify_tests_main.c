// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The test runner: every suite of the program, run headless by dd_test_main.

#include "dd.h"
#include "dd_test.h"

extern const dd_test_suite rt_app_suite;
extern const dd_test_suite rt_audit_suite;
extern const dd_test_suite rt_calc_suite;
extern const dd_test_suite rt_changes_suite;
extern const dd_test_suite rt_cmake_suite;
extern const dd_test_suite rt_code_suite;
extern const dd_test_suite rt_cparse_suite;
extern const dd_test_suite rt_deps_suite;
extern const dd_test_suite rt_diff_suite;
extern const dd_test_suite rt_doc_suite;
extern const dd_test_suite rt_edit_suite;
extern const dd_test_suite rt_explore_suite;
extern const dd_test_suite rt_find_suite;
extern const dd_test_suite rt_git_suite;
extern const dd_test_suite rt_gitignore_suite;
extern const dd_test_suite rt_index_suite;
extern const dd_test_suite rt_lang_suite;
extern const dd_test_suite rt_lex_suite;
extern const dd_test_suite rt_path_suite;
extern const dd_test_suite rt_proc_suite;
extern const dd_test_suite rt_projects_suite;
extern const dd_test_suite rt_quick_suite;
extern const dd_test_suite rt_refs_suite;
extern const dd_test_suite rt_resolve_suite;
extern const dd_test_suite rt_review_suite;
extern const dd_test_suite rt_reviewinputs_suite;
extern const dd_test_suite rt_rindex_suite;
extern const dd_test_suite rt_settings_suite;
extern const dd_test_suite rt_signals_suite;
extern const dd_test_suite rt_trends_suite;
extern const dd_test_suite rt_util_suite;
extern const dd_test_suite rt_workspace_suite;

// The suites of the UI modules (rt_<area>_suite in tests\<area>_tests.c).
extern const dd_test_suite rt_address_suite;
extern const dd_test_suite rt_chrome_suite;
extern const dd_test_suite rt_cli_suite;
extern const dd_test_suite rt_cmd_suite;
extern const dd_test_suite rt_disk_suite;
extern const dd_test_suite rt_docview_suite;
extern const dd_test_suite rt_flow_suite;
extern const dd_test_suite rt_history_suite;
extern const dd_test_suite rt_job_suite;
extern const dd_test_suite rt_main_suite;
extern const dd_test_suite rt_mcp_suite;
extern const dd_test_suite rt_menu_suite;
extern const dd_test_suite rt_projview_suite;
extern const dd_test_suite rt_search_suite;
extern const dd_test_suite rt_searchview_suite;
extern const dd_test_suite rt_sidebar_suite;
extern const dd_test_suite rt_tree_suite;
extern const dd_test_suite rt_updates_suite;
// End of the UI suites.

static const dd_test_suite* const suites[] = {
	&rt_app_suite,
	&rt_audit_suite,
	&rt_calc_suite,
	&rt_changes_suite,
	&rt_cmake_suite,
	&rt_code_suite,
	&rt_cparse_suite,
	&rt_deps_suite,
	&rt_diff_suite,
	&rt_doc_suite,
	&rt_edit_suite,
	&rt_explore_suite,
	&rt_find_suite,
	&rt_git_suite,
	&rt_gitignore_suite,
	&rt_index_suite,
	&rt_lang_suite,
	&rt_lex_suite,
	&rt_path_suite,
	&rt_proc_suite,
	&rt_projects_suite,
	&rt_quick_suite,
	&rt_refs_suite,
	&rt_resolve_suite,
	&rt_review_suite,
	&rt_reviewinputs_suite,
	&rt_rindex_suite,
	&rt_settings_suite,
	&rt_signals_suite,
	&rt_trends_suite,
	&rt_util_suite,
	&rt_workspace_suite,
	// The UI suites.
	&rt_address_suite,
	&rt_chrome_suite,
	&rt_cli_suite,
	&rt_cmd_suite,
	&rt_disk_suite,
	&rt_docview_suite,
	&rt_flow_suite,
	&rt_history_suite,
	&rt_job_suite,
	&rt_main_suite,
	&rt_mcp_suite,
	&rt_menu_suite,
	&rt_projview_suite,
	&rt_search_suite,
	&rt_searchview_suite,
	&rt_sidebar_suite,
	&rt_tree_suite,
	&rt_updates_suite,
	// End of the UI suites.
};

int main(int argc, char** argv)
{
	return dd_test_main(argc, argv, suites, sizeof suites / sizeof suites[0]);
}

/* The crash handlers, which need the system's headers. */
#define DD_TEST_MAIN 1
#include "dd_test.h"
