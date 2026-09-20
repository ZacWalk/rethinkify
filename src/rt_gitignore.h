// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP5. The contract drafted by the design owner (rethinkify-design.md, sections 2.1 and 3.1). The owner refines this
// header and keeps its functions; a change to one is asked of the design owner first.

// Purpose: ignore rules for the index and the tree (gitignore.h) - the .gitignore files under the workspace root, read in the
// order git reads them. A walk of the tree holds one rules value and adds each folder's .gitignore as it enters the folder;
// each rule applies only below the folder that declared it. The rules live in two growable arenas, freed by rt_ignore_free.

#ifndef RT_GITIGNORE_H
#define RT_GITIGNORE_H

#include "rt_base.h"

#include <stdbool.h>
#include <stddef.h>

// The most '*' a pattern may hold. The matcher keeps one backtracking frame per star, in a fixed table; a rule with more is
// not added, so it matches nothing.
#define RT_IGNORE_STARS_MAX 64

// One rule, as its .gitignore line gave it. Its strings lie in the rules' text arena.
typedef struct rt_ignore_rule
{
	dd_string base; // the folder of the .gitignore that declared it, relative to the root with '/'; empty for the root
	dd_string pattern; // the pattern without its '!', its trailing '/' and its leading '/'
	bool negate;
	bool directory_only;
	bool anchored; // matched against the whole path below base, not only the name
} rt_ignore_rule;

// The rules read so far, in the order they were read. Zeroed is no rules; the first rule makes the arenas.
typedef struct rt_ignore_rules
{
	rt_ignore_rule* rules; // in the records arena; count of them are set
	size_t count;
	size_t cap;
	dd_arena records; // the rule records, growable
	dd_arena text;    // their bases and patterns, growable
} rt_ignore_rules;

// Reads the .gitignore of root alone into out (the rules that apply everywhere in the workspace).
dd_status rt_ignore_load(dd_string root, rt_ignore_rules* out);

// Reads the rules that apply to relative_folder below root into out: the .gitignore of root, and of each folder on the way down
// to relative_folder, in the order git reads them. relative_folder has '/' separators and may be empty.
dd_status rt_ignore_load_for(dd_string root, dd_string relative_folder, rt_ignore_rules* out);

// Adds the rules of one .gitignore's text, declared in the folder base (relative to the root, '/' separated; empty for the
// root). Lines end at LF, with a CR before it dropped.
dd_status rt_ignore_add_text(rt_ignore_rules* rules, dd_string text, dd_string base);

// Copies the rules of from into out, which must be zeroed or freed. The walk of a repository starts each task from a copy.
dd_status rt_ignore_copy(rt_ignore_rules* out, const rt_ignore_rules* from);

// True when relative_path (below the root, with '/' separators and no leading slash) is ignored; is_folder is true for a
// folder. The last rule that matches decides, so a negated rule re-includes what an earlier one dropped.
bool rt_ignore_matches(const rt_ignore_rules* rules, dd_string relative_path, bool is_folder);

// Releases the arenas. Safe on rules that were never loaded or are already freed.
void rt_ignore_free(rt_ignore_rules* rules);

// The glob rule of .gitignore on its own, for tests: '*' and '**' (any depth, "**/" also none), '?', bracket expressions ('!' or '^'
// negates, ranges, a ']' first is a byte, [:class:] names, never '/'), a backslash that makes the byte after it literal, and ASCII
// case folding. A '[' with no closing ']' is an ordinary byte.
bool rt_ignore_glob(dd_string pattern, dd_string text);

#endif
