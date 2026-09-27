// This file is part of Rethinkify, a fast, simple code browser.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "rt_csv.h"

#include <string.h>

enum
{
	RT_CSV_MAX_CELLS = 512 * 1024,
};

typedef struct csv_scan
{
	dd_string text;
	size_t at;
	uint32_t line;
} csv_scan;

static bool cell_end(uint8_t c)
{
	return c == ',' || c == '\n';
}

static dd_status csv_cell(csv_scan* scan, dd_arena* arena, dd_string* cell)
{
	const dd_string text = scan->text;
	size_t from = scan->at;
	if (from == text.len || text.p[from] != '"')
	{
		while (scan->at < text.len && !cell_end(text.p[scan->at]))
		{
			if (text.p[scan->at] == '"') return DD_INVALID_ARGUMENT;
			++scan->at;
		}
		if (cell != NULL) *cell = dd_string_make(text.p + from, scan->at - from);
		return DD_OK;
	}
	++from;
	scan->at = from;
	bool decode = false;
	while (scan->at < text.len)
	{
		const uint8_t ch = text.p[scan->at++];
		if (ch == '\n')
		{
			++scan->line;
			decode = true;
		}
		else if (ch == '"')
		{
			if (scan->at < text.len && text.p[scan->at] == '"')
			{
				++scan->at;
				decode = true;
				continue;
			}
			if (scan->at < text.len && !cell_end(text.p[scan->at])) return DD_INVALID_ARGUMENT;
			if (cell == NULL) return DD_OK;
			const size_t end = scan->at - 1;
			if (!decode)
			{
				*cell = dd_string_make(text.p + from, end - from);
				return DD_OK;
			}
			const dd_slice_u8 display = dd_arena_bytes(arena, end - from);
			if (display.p == NULL) return DD_NO_MEMORY;
			size_t n = 0;
			for (size_t i = from; i < end; ++i)
			{
				const uint8_t c = text.p[i];
				display.p[n++] = c == '\n' ? (uint8_t)' ' : c;
				if (c == '"') ++i;
			}
			*cell = dd_string_make(display.p, n);
			return DD_OK;
		}
	}
	return DD_INVALID_ARGUMENT;
}

static dd_status csv_record(csv_scan* scan, dd_arena* arena, dd_string* cells, dd_string* raw, uint32_t* columns)
{
	const size_t from = scan->at;
	uint32_t n = 0;
	for (;;)
	{
		if (n == UI_TABLE_COLUMNS) return DD_TOO_LARGE;
		const dd_status st = csv_cell(scan, arena, cells != NULL ? &cells[n] : NULL);
		if (st != DD_OK) return st;
		++n;
		if (scan->at == scan->text.len || scan->text.p[scan->at] == '\n') break;
		++scan->at;
	}
	*columns = n;
	if (raw != NULL) *raw = dd_string_make(scan->text.p + from, scan->at - from);
	if (scan->at < scan->text.len)
	{
		++scan->at;
		++scan->line;
	}
	return DD_OK;
}

rt_csv_row* rt_csv_at(const rt_csv* csv, uint32_t row)
{
	return (rt_csv_row*)(csv->rows + (size_t)row * csv->stride);
}

uint64_t rt_csv_key_at_line(const rt_csv* csv, uint32_t line)
{
	if (csv->count == 0) return 0;
	uint32_t lo = 0;
	uint32_t hi = csv->count;
	while (lo + 1 < hi)
	{
		const uint32_t mid = lo + (hi - lo) / 2;
		if (rt_csv_at(csv, mid)->line <= line) lo = mid;
		else hi = mid;
	}
	return rt_csv_at(csv, lo)->key;
}

dd_status rt_csv_parse(dd_arena* arena, dd_string text, rt_csv* out, uint32_t* error_line)
{
	*out = (rt_csv){0};
	*error_line = 0;
	if (text.len == 0) return DD_OK;
	if (text.len > RT_DOCUMENT_LOAD_MAX) return DD_LIMIT;

	rt_csv csv = {0};
	csv_scan scan = {.text = text};
	uint32_t records = 0;
	while (scan.at < text.len)
	{
		*error_line = scan.line;
		uint32_t columns = 0;
		const dd_status st = csv_record(&scan, NULL, NULL, NULL, &columns);
		if (st != DD_OK) return st;
		if (columns > csv.columns) csv.columns = columns;
		++records;
		if (records > RT_CSV_MAX_CELLS / csv.columns) return DD_LIMIT;
	}

	csv.count = records - 1;
	csv.stride = (uint32_t)(sizeof(rt_csv_row) + csv.columns * sizeof(dd_string));
	if (csv.count != 0)
	{
		csv.rows = dd_arena_array(arena, csv.count, csv.stride, _Alignof(rt_csv_row));
		if (csv.rows == NULL) return DD_NO_MEMORY;
	}
	scan = (csv_scan){.text = text};
	uint32_t columns = 0;
	dd_status st = csv_record(&scan, arena, csv.headers, NULL, &columns);
	for (uint32_t i = 0; st == DD_OK && i < csv.count; ++i)
	{
		rt_csv_row* row = rt_csv_at(&csv, i);
		row->key = (uint64_t)i + 1;
		row->line = scan.line;
		st = csv_record(&scan, arena, row->cells, &row->raw, &columns);
	}
	if (st == DD_OK) *out = csv;
	return st;
}
