// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP4. The edit operations of the active document: document.cpp's sort and reformat, app_commands.cpp's calculate and
// spell check. Each change to the text is one undo step. The text transforms are pure, so the tests run them without a
// document. Format Document gives clang-format the unsaved text on its standard input.
#include "rt_edit.h"
#include "rt_sort.h"

#include "rt_app.h"
#include "rt_calc.h"
#include "rt_chrome.h"
#include "rt_code.h"
#include "rt_doc.h"
#include "rt_flow.h"
#include "rt_settings.h"

#include "libdesktop/sys/log.h"
#include "libdesktop/sys/program.h"
#include "libdesktop/text/buffer.h"
#include "libdesktop/text/utf.h"

#include <string.h>

// ---- Sort lines and remove duplicates ------------------------------------------------------------------------------------

// Byte order, as std::string compares: the bytes as unsigned values, then the length.
static int32_t compare_lines(const void* a, const void* b)
{
	const dd_string x = *(const dd_string*)a;
	const dd_string y = *(const dd_string*)b;
	const size_t n = x.len < y.len ? x.len : y.len;
	for (size_t i = 0; i < n; ++i)
		if (x.p[i] != y.p[i]) return x.p[i] < y.p[i] ? -1 : 1;
	return x.len < y.len ? -1 : x.len > y.len ? 1 : 0;
}

dd_status rt_edit_sort_text(dd_arena* arena, dd_string text, dd_string* out)
{
	size_t n = 1; // the last line, after the final line feed or without one
	for (size_t i = 0; i < text.len; ++i)
		if (text.p[i] == '\n') ++n;
	dd_string* lines = dd_arena_array(arena, n, sizeof *lines, _Alignof(dd_string));
	if (lines == NULL) return DD_NO_MEMORY;
	size_t count = 0;
	size_t start = 0;
	for (size_t i = 0; i <= text.len; ++i)
	{
		if (i == text.len || text.p[i] == '\n')
		{
			lines[count++] = ld_string_sub(text, start, i - start);
			start = i + 1;
		}
	}
	// The empty line after a final newline is where the file ends, not a line to sort to the top
	const bool ends_with_newline = count > 1 && lines[count - 1].len == 0;
	if (ends_with_newline) --count;

	rt_sort(lines, count, sizeof *lines, compare_lines);
	size_t kept = 0;
	for (size_t i = 0; i < count; ++i)
		if (kept == 0 || !dd_string_eq(lines[kept - 1], lines[i])) lines[kept++] = lines[i];
	count = kept;
	if (ends_with_newline) lines[count++] = ld_string_make(NULL, 0);

	size_t total = count > 0 ? count - 1 : 0;
	for (size_t i = 0; i < count; ++i) total += lines[i].len;
	dd_slice_u8 joined = dd_arena_bytes(arena, total);
	if (joined.len != total) return DD_NO_MEMORY;
	size_t at = 0;
	for (size_t i = 0; i < count; ++i)
	{
		if (lines[i].len != 0) memcpy(joined.p + at, lines[i].p, lines[i].len);
		at += lines[i].len;
		if (i + 1 < count) joined.p[at++] = '\n';
	}
	*out = ld_string_make(joined.p, total);
	return DD_OK;
}

// ---- JSON, as VS Code's settings files hold it: comments and trailing commas are accepted, and the layout is printed ---------

typedef enum json_kind
{
	JSON_OPEN,
	JSON_CLOSE,
	JSON_COLON,
	JSON_COMMA,
	JSON_STRING,
	JSON_LITERAL,
	JSON_LINE_COMMENT,
	JSON_BLOCK_COMMENT,
} json_kind;

typedef struct json_token
{
	json_kind type;
	dd_string text;
	bool own_line; // a line break comes before it
} json_token;

enum
{
	JSON_MAX_DEPTH = 512,
};

static bool is_json_space(uint8_t c)
{
	return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static bool structural_kind(uint8_t c, json_kind* kind)
{
	switch (c)
	{
	case '{':
	case '[': *kind = JSON_OPEN; return true;
	case '}':
	case ']': *kind = JSON_CLOSE; return true;
	case ':': *kind = JSON_COLON; return true;
	case ',': *kind = JSON_COMMA; return true;
	default: return false;
	}
}

static bool is_json_delimiter(uint8_t c)
{
	json_kind kind;
	return is_json_space(c) || structural_kind(c, &kind) || c == '"' || c == '/';
}

static bool starts_with_at(dd_string text, size_t at, const char* prefix)
{
	const size_t n = strlen(prefix);
	return text.len - at >= n && memcmp(text.p + at, prefix, n) == 0;
}

static bool digits(dd_string s, size_t* i)
{
	const size_t from = *i;
	while (*i < s.len && s.p[*i] >= '0' && s.p[*i] <= '9') ++*i;
	return *i > from;
}

// true, false, null or a number as JSON writes one
static bool is_json_literal(dd_string s)
{
	if (dd_string_eq(s, dd_string_cstr("true")) || dd_string_eq(s, dd_string_cstr("false")) ||
	    dd_string_eq(s, dd_string_cstr("null")))
		return true;
	size_t i = 0;
	if (i < s.len && s.p[i] == '-') ++i;
	if (i < s.len && s.p[i] == '0') ++i;
	else if (!digits(s, &i)) return false;
	if (i < s.len && s.p[i] == '.')
	{
		++i;
		if (!digits(s, &i)) return false;
	}
	if (i < s.len && (s.p[i] == 'e' || s.p[i] == 'E'))
	{
		++i;
		if (i < s.len && (s.p[i] == '+' || s.p[i] == '-')) ++i;
		if (!digits(s, &i)) return false;
	}
	return i == s.len;
}

// Writes the tokens of text into out, or only counts them when out is null. False where a string or a block comment never
// ends, which makes the text no JSON at all.
static bool tokenize(dd_string text, json_token* out, size_t* count)
{
	size_t n = 0;
	bool own_line = false;
	size_t i = 0;
	while (i < text.len)
	{
		const uint8_t c = text.p[i];
		if (is_json_space(c))
		{
			own_line = own_line || c == '\n';
			++i;
			continue;
		}

		const size_t start = i;
		json_kind type = JSON_LITERAL;
		if (c == '"')
		{
			type = JSON_STRING;
			for (++i; i < text.len && text.p[i] != '"'; ++i)
			{
				if (text.p[i] == '\n') return false;
				if (text.p[i] == '\\' && ++i < text.len && text.p[i] == '\n') return false;
			}
			if (i >= text.len) return false;
			++i;
		}
		else if (starts_with_at(text, i, "//"))
		{
			type = JSON_LINE_COMMENT;
			while (i < text.len && text.p[i] != '\n') ++i;
		}
		else if (starts_with_at(text, i, "/*"))
		{
			type = JSON_BLOCK_COMMENT;
			size_t end = text.len;
			for (size_t j = i + 2; j + 2 <= text.len; ++j)
				if (text.p[j] == '*' && text.p[j + 1] == '/')
				{
					end = j;
					break;
				}
			if (end == text.len) return false;
			i = end + 2;
		}
		else if (structural_kind(c, &type))
		{
			++i;
		}
		else
		{
			++i;
			while (i < text.len && !is_json_delimiter(text.p[i])) ++i;
		}

		dd_string token = ld_string_sub(text, start, i - start);
		while (type == JSON_LINE_COMMENT && token.len > 0 && is_json_space(token.p[token.len - 1])) token.len -= 1;
		if (out != NULL)
		{
			out[n].type = type;
			out[n].text = token;
			out[n].own_line = own_line;
		}
		++n;
		own_line = false;
	}
	*count = n;
	return true;
}

// Whether the tokens hold one JSON value, comments aside.
typedef struct json_check
{
	const json_token* tokens;
	size_t count;
	size_t at;
} json_check;

static const json_token* json_next(json_check* k)
{
	while (k->at < k->count &&
	       (k->tokens[k->at].type == JSON_LINE_COMMENT || k->tokens[k->at].type == JSON_BLOCK_COMMENT))
		++k->at;
	return k->at < k->count ? &k->tokens[k->at] : NULL;
}

static bool json_items(json_check* k, uint8_t close, int32_t depth);

static bool json_value(json_check* k, int32_t depth)
{
	const json_token* t = json_next(k);
	if (t == NULL || depth > JSON_MAX_DEPTH) return false;
	++k->at;
	switch (t->type)
	{
	case JSON_STRING: return true;
	case JSON_LITERAL: return is_json_literal(t->text);
	case JSON_OPEN: return json_items(k, t->text.p[0] == '{' ? '}' : ']', depth + 1);
	case JSON_CLOSE:
	case JSON_COLON:
	case JSON_COMMA:
	case JSON_LINE_COMMENT:
	case JSON_BLOCK_COMMENT: return false;
	}
	return false;
}

// An object's members or an array's elements, through the bracket that closes them; a trailing comma is let be.
static bool json_items(json_check* k, uint8_t close, int32_t depth)
{
	for (;;)
	{
		const json_token* t = json_next(k);
		if (t == NULL) return false;
		if (t->type == JSON_CLOSE)
		{
			++k->at;
			return t->text.p[0] == close;
		}
		if (close == '}')
		{
			if (t->type != JSON_STRING) return false;
			++k->at;
			t = json_next(k);
			if (t == NULL || t->type != JSON_COLON) return false;
			++k->at;
		}
		if (!json_value(k, depth)) return false;
		t = json_next(k);
		if (t == NULL || (t->type != JSON_COMMA && t->type != JSON_CLOSE)) return false;
		if (t->type == JSON_COMMA) ++k->at;
	}
}

// The printer's output: a null out only measures it, so the caller sizes the buffer from the same walk.
typedef struct json_out
{
	uint8_t* p;
	size_t len;
	int32_t depth;
	bool break_pending;
	bool space_pending;
} json_out;

static void out_bytes(json_out* o, dd_string s)
{
	if (s.len == 0) return;
	if (o->p != NULL) memcpy(o->p + o->len, s.p, s.len);
	o->len += s.len;
}

static void out_char(json_out* o, uint8_t c)
{
	if (o->p != NULL) o->p[o->len] = c;
	o->len += 1;
}

// Each member and element on a line of its own, a tab deeper than the brackets around it; an empty object or array stays
// {} or []. A comment stays at the end of its line or on a line of its own.
static void put(json_out* o, dd_string text)
{
	if (o->len != 0 && o->break_pending)
	{
		out_char(o, '\n');
		for (int32_t i = 0; i < o->depth; ++i) out_char(o, '\t');
	}
	else if (o->len != 0 && o->space_pending)
	{
		out_char(o, ' ');
	}
	o->break_pending = false;
	o->space_pending = false;
	out_bytes(o, text);
}

static size_t print_json(const json_token* tokens, size_t count, uint8_t* out)
{
	json_out o;
	memset(&o, 0, sizeof o);
	o.p = out;
	for (size_t i = 0; i < count; ++i)
	{
		const json_token t = tokens[i];
		switch (t.type)
		{
		case JSON_OPEN:
			put(&o, t.text);
			if (i + 1 < count && tokens[i + 1].type == JSON_CLOSE)
			{
				out_bytes(&o, tokens[++i].text);
			}
			else
			{
				++o.depth;
				o.break_pending = true;
			}
			break;
		case JSON_CLOSE:
			--o.depth;
			o.break_pending = true;
			put(&o, t.text);
			break;
		case JSON_COMMA:
			put(&o, t.text);
			o.break_pending = true;
			break;
		case JSON_COLON:
			put(&o, t.text);
			o.space_pending = true;
			break;
		case JSON_LINE_COMMENT:
		case JSON_BLOCK_COMMENT:
			if (!t.own_line && o.len != 0)
			{
				out_char(&o, ' ');
				out_bytes(&o, t.text);
			}
			else
			{
				o.break_pending = true;
				put(&o, t.text);
			}
			if (t.type == JSON_LINE_COMMENT) o.break_pending = true;
			else o.space_pending = true;
			break;
		case JSON_STRING:
		case JSON_LITERAL: put(&o, t.text); break;
		}
	}
	out_char(&o, '\n');
	return o.len;
}

bool rt_edit_json_text(dd_arena* arena, dd_string text, dd_string* out)
{
	size_t count = 0;
	if (!tokenize(text, NULL, &count) || count == 0) return false;
	json_token* tokens = dd_arena_array(arena, count, sizeof *tokens, _Alignof(json_token));
	if (tokens == NULL) return false;
	size_t filled = 0;
	if (!tokenize(text, tokens, &filled) || filled != count) return false;
	json_check k = {tokens, count, 0};
	if (!json_value(&k, 0) || json_next(&k) != NULL) return false;

	const size_t len = print_json(tokens, count, NULL);
	uint8_t* printed = dd_arena_bytes(arena, len).p;
	if (printed == NULL) return false;
	print_json(tokens, count, printed);
	*out = ld_string_make(printed, len);
	return true;
}

// ---- Operations on the active document ---------------------------------------------------------------------------------

// One undo step: the whole text, or the selection, replaced by text; the replaced text is selected when select is set.
static dd_status replace_in_buffer(txt_buffer* buffer, txt_selection sel, dd_string text, bool select)
{
	txt_group group;
	dd_status st = txt_group_begin(buffer, &group);
	if (st != DD_OK) return st;
	txt_selection result;
	st = txt_buffer_replace_text(&group, sel, text, &result);
	txt_group_end(&group);
	if (st == DD_OK && select) txt_buffer_select(buffer, result);
	return st;
}

static dd_status buffer_document_into(const txt_buffer* buffer, dd_arena* arena, dd_string* out)
{
	*out = dd_string_make(NULL, 0);
	size_t len = 0;
	dd_status st = txt_buffer_document(buffer, (dd_slice_u8){0}, &len);
	if (st != DD_OK && st != DD_TOO_SMALL) return st;
	if (len == 0) return DD_OK;
	const dd_slice_u8 storage = dd_arena_bytes(arena, len);
	if (storage.p == NULL) return DD_NO_MEMORY;
	st = txt_buffer_document(buffer, storage, &len);
	if (st == DD_OK) *out = dd_string_make(storage.p, len);
	return st;
}

static dd_status whole_text(txt_buffer* buffer, dd_arena* scratch, dd_string* text)
{
	return buffer_document_into(buffer, scratch, text);
}

typedef struct format_block
{
	dd_block block;
	dd_ref path;
	dd_ref text;
} format_block;

typedef struct format_draft
{
	dd_string path;
	dd_string text;
} format_draft;

static void layout_format(dd_packer* p, const void* ctx)
{
	const format_draft* draft = ctx;
	const dd_ref head = dd_pack_space(p, sizeof(format_block), _Alignof(format_block));
	const dd_ref path = dd_pack_string(p, draft->path);
	const dd_ref text = dd_pack_string(p, draft->text);
	format_block* block = dd_packer_at(p, head);
	if (block != NULL)
	{
		block->path = path;
		block->text = text;
	}
}

static dd_status run_formatter(const dd_block* request, dd_arena* scratch, const dd_block** result)
{
	const format_block* input = (const format_block*)request;
	const dd_string path = dd_block_string(request, input->path);
	const dd_string text = dd_block_string(request, input->text);
	const dd_string prefix = DD_STR("--assume-filename=");
	const dd_slice_u8 arg = dd_arena_bytes(scratch, prefix.len + path.len);
	const dd_slice_u8 executable = dd_arena_bytes(scratch, 32 * 1024);
	if (arg.p == NULL || executable.p == NULL) return DD_NO_MEMORY;
	memcpy(arg.p, prefix.p, prefix.len);
	memcpy(arg.p + prefix.len, path.p, path.len);
	dd_string program;
	dd_status st = sys_find_executable(dd_string_cstr("clang-format"), scratch, executable, &program);
	if (st != DD_OK) return st;

	const dd_string args[] = {program, DD_STR("--fail-on-incomplete-format"), DD_STR("--Werror"),
	                          dd_string_make(arg.p, arg.len)};
	const sys_process_options options = {
		.argv = {args, sizeof args / sizeof args[0]},
		.no_window = true,
		.kill_tree = true,
	};
	dd_pack pack = {.alloc = rt_alloc()};
	return sys_process_capture(options, (dd_view_u8){text.p, text.len}, 10000, scratch, &pack, result, NULL);
}

static void format_work(void* ctx, rt_ticket ticket)
{
	const rt_input* input = ctx;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), 64 * 1024);
	const dd_block* capture = NULL;
	const dd_status st = run_formatter(input->block, &scratch, &capture);
	dd_string message = {0};
	if (st == DD_NOT_FOUND) message = dd_string_cstr("Install clang-format and put it on PATH to format C or C++.");
	else if (st == DD_TIMEOUT) message = dd_string_cstr("clang-format timed out; the document was not changed.");
	else if (st != DD_OK) message = dd_string_cstr("Could not run clang-format; the document was not changed.");
	else if (sys_capture_exit_code(capture) != 0)
	{
		const dd_view_u8 err = sys_capture_err(capture);
		if (err.len != 0)
			sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("clang-format"), dd_string_make(err.p, err.len));
		message = dd_string_cstr("clang-format rejected the document or its style. See the log for details.");
	}
	const dd_view_u8 bytes = sys_capture_out(capture);
	const dd_string text = dd_string_make(bytes.p, bytes.len);
	if (message.len == 0 && (text.len > RT_DOCUMENT_LOAD_MAX || !txt_utf8_valid(text) ||
	                         (text.len != 0 && memchr(text.p, 0, text.len) != NULL)))
		message = dd_string_cstr("clang-format returned unusable text; the document was not changed.");
	const format_draft draft = {.path = message, .text = message.len == 0 ? text : (dd_string){0}};
	const dd_block* result = rt_pack(layout_format, &draft, 0x5254464d, 1);
	rt_block_free(capture);
	dd_arena_free(&scratch);
	rt_job_deliver(&rt_state()->jobs, ticket, result);
}

static dd_status format_active(rt_app* app, rt_doc* doc, dd_arena* scratch)
{
	if (!rt_docview_editable() || rt_code_language_of(rt_doc_path(doc)) != RT_LANG_CPP) return DD_INVALID_ARGUMENT;
	rt_edit_state* edit = &app->edit;
	if (!rt_input_is_free(&edit->format_input)) return DD_LIMIT;
	txt_buffer* buffer = rt_doc_buffer(doc);
	format_draft draft = {.path = rt_doc_path(doc)};
	dd_status st = buffer_document_into(buffer, scratch, &draft.text);
	if (st != DD_OK) return st;
	if (draft.text.len > RT_DOCUMENT_LOAD_MAX) return DD_TOO_LARGE;
	const dd_block* block = rt_pack(layout_format, &draft, 0x5254464d, 1);
	if (block == NULL) return DD_NO_MEMORY;
	edit->format_doc = doc;
	edit->format_revision = txt_buffer_revision(buffer);
	edit->format_doc_generation = app->docview.doc_generation;
	rt_input_init(&edit->format_input, block);
	rt_input_retain(&edit->format_input);
	const rt_ticket ticket = rt_job_begin(&app->jobs, RT_JOB_FORMAT);
	st = rt_job_run_input(&app->jobs, ticket, &edit->format_input, format_work, &edit->format_input);
	if (st != DD_OK)
	{
		rt_input_release(&edit->format_input);
		rt_input_release(&edit->format_input);
	}
	else rt_chrome_set_message(dd_string_cstr("Formatting with clang-format..."));
	return st;
}

void rt_edit_format_done(rt_ticket ticket, const dd_block* result)
{
	rt_app* app = rt_state();
	rt_edit_state* edit = &app->edit;
	if (!rt_job_is_current(&app->jobs, ticket))
	{
		rt_input_release(&edit->format_input);
		rt_block_free(result);
		return;
	}
	const dd_block* request = edit->format_input.block;
	const format_block* input = (const format_block*)request;
	const format_block* output = (const format_block*)result;
	rt_doc* doc = rt_docs_active(&app->docs);
	dd_string message = dd_string_cstr("Could not get the clang-format result.");
	if (doc == NULL || doc != edit->format_doc || edit->format_doc_generation != app->docview.doc_generation ||
	    !rt_docview_editable() || txt_buffer_revision(rt_doc_buffer(doc)) != edit->format_revision ||
	    !dd_string_eq(rt_doc_path(doc), dd_block_string(request, input->path)))
		message = dd_string_cstr("Formatting skipped because the active document changed.");
	else if (output != NULL)
	{
		message = dd_block_string(result, output->path);
		if (message.len == 0)
		{
			const dd_string formatted = dd_block_string(result, output->text);
			if (dd_string_eq(formatted, dd_block_string(request, input->text)))
				message = dd_string_cstr("The document is already formatted.");
			else
			{
				txt_buffer* buffer = rt_doc_buffer(doc);
				const txt_location caret = txt_buffer_cursor(buffer);
				const dd_status st = replace_in_buffer(buffer, txt_buffer_all(buffer), formatted, false);
				if (st == DD_OK) txt_buffer_set_cursor(buffer, caret);
				message = dd_string_cstr(st == DD_OK ? "Document formatted." : "Could not apply the formatted text.");
			}
		}
	}
	rt_chrome_set_message(message);
	rt_flow_invalidate(RT_INVALID_TITLE | RT_INVALID_DOCUMENT);
	rt_input_release(&edit->format_input);
	rt_block_free(result);
}

static dd_status sort_active(txt_buffer* buffer, dd_arena* scratch)
{
	dd_string text;
	dd_status st = whole_text(buffer, scratch, &text);
	if (st != DD_OK) return st;
	dd_string sorted;
	st = rt_edit_sort_text(scratch, text, &sorted);
	if (st != DD_OK) return st;
	return replace_in_buffer(buffer, txt_buffer_all(buffer), sorted, true);
}

static dd_status reformat_active(txt_buffer* buffer, dd_arena* scratch)
{
	dd_string text;
	dd_status st = whole_text(buffer, scratch, &text);
	if (st != DD_OK) return st;
	dd_string laid_out;
	if (!rt_edit_json_text(scratch, text, &laid_out))
	{
		rt_chrome_set_message(dd_string_cstr("Only a JSON document can be reformatted."));
		return DD_OK;
	}
	// Laid-out JSON again changes nothing, so it makes no undo step
	if (!dd_string_eq(laid_out, text)) st = replace_in_buffer(buffer, txt_buffer_all(buffer), laid_out, true);
	if (st == DD_OK) rt_chrome_set_message(dd_string_cstr("Document reformatted."));
	return st;
}

static dd_status calc_active(txt_buffer* buffer, dd_arena* scratch)
{
	if (!txt_buffer_has_selection(buffer))
	{
		rt_chrome_set_message(dd_string_cstr("No selection."));
		return DD_OK;
	}
	dd_string text = ld_string_make(NULL, 0);
	size_t len = 0;
	dd_status st = txt_buffer_copy(buffer, (dd_slice_u8){0}, &len);
	if (st != DD_OK && st != DD_TOO_SMALL) return st;
	if (len != 0)
	{
		const dd_slice_u8 storage = dd_arena_bytes(scratch, len);
		if (storage.p == NULL) return DD_NO_MEMORY;
		st = txt_buffer_copy(buffer, storage, &len);
		if (st != DD_OK) return st;
		text = dd_string_make(storage.p, len);
	}
	if (text.len == 0)
	{
		rt_chrome_set_message(dd_string_cstr("No selection."));
		return DD_OK;
	}
	double value = 0;
	dd_string error = ld_string_make(NULL, 0);
	if (!rt_calc_parse(text, &value, &error))
	{
		dd_arena* arena = scratch;
		dd_slice_u8 storage = dd_arena_bytes(arena, error.len + 32);
		ld_string_buf b = ld_string_buf_make(storage);
		ld_string_buf_add(&b, dd_string_cstr("Invalid expression: "));
		ld_string_buf_add(&b, error);
		rt_chrome_set_message(ld_string_buf_text(&b));
		return DD_OK;
	}
	dd_string formatted = ld_string_make(NULL, 0);
	st = rt_calc_format(value, scratch, &formatted);
	if (st != DD_OK) return st;
	st = replace_in_buffer(buffer, txt_buffer_selection(buffer), formatted, false);
	if (st != DD_OK) return st;
	dd_slice_u8 storage = dd_arena_bytes(scratch, formatted.len + 8);
	ld_string_buf b = ld_string_buf_make(storage);
	ld_string_buf_add(&b, dd_string_cstr("= "));
	ld_string_buf_add(&b, formatted);
	rt_chrome_set_message(ld_string_buf_text(&b));
	return DD_OK;
}

static dd_status toggle_spell_check(rt_app* app, txt_buffer* buffer)
{
	txt_buffer_toggle_spell_check(buffer);
	const bool on = txt_buffer_spell_check(buffer);
	app->settings.spell_check = on ? RT_SPELL_ENABLED : RT_SPELL_DISABLED;
	if (app->ini != NULL) (void)rt_settings_save_spell_check(app->ini, app->settings.spell_check);
	rt_flow_invalidate(RT_INVALID_STATUS);
	return DD_OK;
}

void rt_edit_apply_spell_mode(rt_doc* doc)
{
	const rt_spell_mode mode = rt_state()->settings.spell_check;
	const bool on = mode == RT_SPELL_AUTO ? rt_doc_spell_checks(rt_doc_path(doc)) : mode == RT_SPELL_ENABLED;
	txt_buffer_set_spell_check(rt_doc_buffer(doc), on);
}

dd_status rt_edit_run(rt_edit_op op)
{
	rt_app* app = rt_state();
	rt_doc* doc = rt_docs_active(&app->docs);
	if (doc == NULL) return DD_INVALID_ARGUMENT;
	txt_buffer* buffer = rt_doc_buffer(doc);
	if (op == RT_EDIT_SPELL_CHECK) return toggle_spell_check(app, buffer);
	if (!txt_buffer_query_editable(buffer)) return DD_ACCESS_DENIED;

	rt_edit_state* e = &app->edit;
	if (e->scratch.chunk_size == 0) dd_arena_init_growable(&e->scratch, rt_alloc(), 64 * 1024);
	const dd_arena_mark mark = dd_arena_save(&e->scratch);
	dd_status st = DD_OK;
	switch (op)
	{
	case RT_EDIT_SORT_REMOVE_DUPLICATES: st = sort_active(buffer, &e->scratch); break;
	case RT_EDIT_REFORMAT_JSON: st = reformat_active(buffer, &e->scratch); break;
	case RT_EDIT_CALCULATE_SELECTION: st = calc_active(buffer, &e->scratch); break;
	case RT_EDIT_FORMAT_DOCUMENT:
		st = format_active(app, doc, &e->scratch);
		if (st != DD_OK)
			rt_chrome_set_message(dd_string_cstr(st == DD_TOO_LARGE ? "The document is too large to format."
			                                                        : "Could not start clang-format."));
		break;
	case RT_EDIT_SPELL_CHECK: st = DD_INVALID_ARGUMENT; break;
	}
	dd_arena_restore(&e->scratch, mark);
	e->runs += 1;
	rt_flow_invalidate(RT_INVALID_DOCUMENT | RT_INVALID_STATUS);
	return st;
}
