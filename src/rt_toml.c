// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "rt_toml.h"

#include <string.h>

#define TOML_NPOS SIZE_MAX

static dd_string none(void)
{
	return (dd_string){0};
}

// The bytes of s from `from`, at most len of them; empty past the end.
static dd_string slice(dd_string s, size_t from, size_t len)
{
	if (from >= s.len) return none();
	if (len > s.len - from) len = s.len - from;
	return dd_string_make(s.p + from, len);
}

static bool is_blank(uint8_t c)
{
	return c == ' ' || c == '\t' || c == '\r';
}

// C++'s trim: blanks and newlines off both ends.
static dd_string trim(dd_string s)
{
	size_t begin = 0;
	size_t end = s.len;
	while (begin < end && (is_blank(s.p[begin]) || s.p[begin] == '\n')) ++begin;
	while (end > begin && (is_blank(s.p[end - 1]) || s.p[end - 1] == '\n')) --end;
	return slice(s, begin, end - begin);
}

static bool starts_with(dd_string s, dd_string prefix)
{
	return s.len >= prefix.len && (prefix.len == 0 || memcmp(s.p, prefix.p, prefix.len) == 0);
}

// The offset of the first c at or after from, or TOML_NPOS.
static size_t find_byte(dd_string s, uint8_t c, size_t from)
{
	for (size_t i = from; i < s.len; ++i)
		if (s.p[i] == c) return i;
	return TOML_NPOS;
}

// The offset of the first sub at or after from (C++'s find), or TOML_NPOS.
static size_t find_text(dd_string s, dd_string sub, size_t from)
{
	if (from > s.len) return TOML_NPOS;
	if (sub.len == 0) return from;
	for (size_t i = from; i + sub.len <= s.len; ++i)
		if (s.p[i] == sub.p[0] && memcmp(s.p + i, sub.p, sub.len) == 0) return i;
	return TOML_NPOS;
}

// The newlines of s from `from` up to `to`.
static int32_t newlines_in(dd_string s, size_t from, size_t to)
{
	int32_t lines = 0;
	for (size_t i = from; i < to && i < s.len; ++i)
		if (s.p[i] == '\n') ++lines;
	return lines;
}

static bool is_triple_quote(dd_string text, size_t pos)
{
	return pos + 2 < text.len && text.p[pos + 1] == text.p[pos] && text.p[pos + 2] == text.p[pos];
}

// One past the string that opens at pos; an unterminated one-line string ends with its line.
static size_t skip_string(dd_string text, size_t pos)
{
	const uint8_t quote = text.p[pos];
	if (is_triple_quote(text, pos))
	{
		const size_t close = find_text(text, slice(text, pos, 3), pos + 3);
		return close == TOML_NPOS ? text.len : close + 3;
	}
	for (++pos; pos < text.len; ++pos)
	{
		const uint8_t c = text.p[pos];
		if (c == '\\' && quote == '"') ++pos;
		else if (c == quote) return pos + 1;
		else if (c == '\n') return pos;
	}
	return text.len;
}

// One past the bracket or brace that closes the one at pos, over strings, comments and lines.
static size_t skip_brackets(dd_string text, size_t pos)
{
	int32_t depth = 0;
	while (pos < text.len)
	{
		const uint8_t c = text.p[pos];
		if (c == '"' || c == '\'')
		{
			pos = skip_string(text, pos);
			continue;
		}
		if (c == '#')
		{
			pos = find_byte(text, '\n', pos);
			if (pos == TOML_NPOS) return text.len;
			continue;
		}
		if (c == '[' || c == '{') ++depth;
		else if ((c == ']' || c == '}') && --depth == 0) return pos + 1;
		++pos;
	}
	return text.len;
}

static size_t find_outside_quotes(dd_string text, size_t pos, size_t end, uint8_t wanted)
{
	while (pos < end)
	{
		const uint8_t c = text.p[pos];
		if (c == wanted) return pos;
		pos = c == '"' || c == '\'' ? skip_string(text, pos) : pos + 1;
	}
	return TOML_NPOS;
}

dd_string rt_toml_string(dd_string value)
{
	if (value.len == 0 || (value.p[0] != '"' && value.p[0] != '\'')) return none();
	if (is_triple_quote(value, 0))
	{
		const size_t close = find_text(value, slice(value, 0, 3), 3);
		dd_string body = slice(value, 3, close == TOML_NPOS ? TOML_NPOS : close - 3);
		// A newline straight after the opening quotes is not part of the string
		if (starts_with(body, dd_string_cstr("\r\n"))) body = slice(body, 2, TOML_NPOS);
		else if (body.len != 0 && body.p[0] == '\n') body = slice(body, 1, TOML_NPOS);
		return body;
	}
	const size_t end = skip_string(value, 0);
	if (end < 2 || value.p[end - 1] != value.p[0]) return none();
	return slice(value, 1, end - 2);
}

void rt_toml_strings(dd_string array, rt_toml_string_fn each, void* ctx)
{
	if (array.len == 0 || array.p[0] != '[') return;
	int32_t depth = 0;
	size_t pos = 0;
	while (pos < array.len)
	{
		const uint8_t c = array.p[pos];
		if (c == '"' || c == '\'')
		{
			const size_t end = skip_string(array, pos);
			if (depth == 1) each(ctx, rt_toml_string(slice(array, pos, end - pos)), pos);
			pos = end;
			continue;
		}
		if (c == '#')
		{
			pos = find_byte(array, '\n', pos);
			if (pos == TOML_NPOS) return;
			continue;
		}
		if (c == '[' || c == '{') ++depth;
		else if ((c == ']' || c == '}') && --depth == 0) return;
		++pos;
	}
}

// Moves the scan on to next, counting the lines it passes.
static void toml_move(dd_string text, size_t* pos, int32_t* line, size_t next)
{
	*line += newlines_in(text, *pos, next);
	*pos = next;
}

void rt_toml_read(dd_string text, rt_toml_each_fn each, void* ctx)
{
	dd_string table = none();
	bool array_table = false;
	int32_t line = 0;
	size_t pos = 0;
	while (pos < text.len)
	{
		const size_t newline = find_byte(text, '\n', pos);
		const size_t eol = newline == TOML_NPOS ? text.len : newline;
		const size_t next_line = newline == TOML_NPOS ? text.len : newline + 1;
		size_t start = pos;
		while (start < eol && is_blank(text.p[start])) ++start;
		if (start == eol || text.p[start] == '#')
		{
			toml_move(text, &pos, &line, next_line);
			continue;
		}
		if (text.p[start] == '[')
		{
			array_table = start + 1 < eol && text.p[start + 1] == '[';
			const size_t open = start + (array_table ? 2 : 1);
			const size_t close = find_outside_quotes(text, open, eol, ']');
			table = trim(slice(text, open, (close == TOML_NPOS ? eol : close) - open));
			const rt_toml_entry header = {table, none(), none(), line, array_table};
			each(ctx, &header);
			toml_move(text, &pos, &line, next_line);
			continue;
		}
		const size_t equals = find_outside_quotes(text, start, eol, '=');
		if (equals == TOML_NPOS)
		{
			toml_move(text, &pos, &line, next_line);
			continue;
		}
		size_t value = equals + 1;
		while (value < eol && is_blank(text.p[value])) ++value;
		size_t end = eol;
		if (value < eol && (text.p[value] == '[' || text.p[value] == '{'))
		{
			end = skip_brackets(text, value);
		}
		else if (value < eol && (text.p[value] == '"' || text.p[value] == '\'') && is_triple_quote(text, value))
		{
			end = skip_string(text, value);
		}
		else
		{
			const size_t hash = find_outside_quotes(text, value, eol, '#');
			end = hash == TOML_NPOS ? eol : hash;
			while (end > value && is_blank(text.p[end - 1])) --end;
		}
		const rt_toml_entry entry = {table, trim(slice(text, start, equals - start)), slice(text, value, end - value),
		                             line, array_table};
		each(ctx, &entry);
		if (end <= eol)
		{
			toml_move(text, &pos, &line, next_line);
		}
		else
		{
			const size_t after = find_byte(text, '\n', end);
			toml_move(text, &pos, &line, after == TOML_NPOS ? text.len : after + 1);
		}
	}
}
