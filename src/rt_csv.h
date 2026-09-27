// This file is part of Rethinkify, a fast, simple code browser.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#ifndef RT_CSV_H
#define RT_CSV_H

#include "rt_base.h"

#include "libdesktop/ui/controls.h"

typedef struct rt_csv_row
{
	uint64_t key;
	dd_string raw;
	uint32_t line;
	uint8_t state;
	dd_string cells[];
} rt_csv_row;

typedef struct rt_csv
{
	dd_string headers[UI_TABLE_COLUMNS];
	uint8_t* rows;
	uint32_t count;
	uint32_t stride;
	uint32_t columns;
} rt_csv;

// The buffer supplies LF line breaks. The first record names the columns; later, wider records add unnamed columns.
// The table borrows text and arena storage. Quoted cells are decoded onto one display line; raw records are unchanged.
dd_status rt_csv_parse(dd_arena* arena, dd_string text, rt_csv* out, uint32_t* error_line);
rt_csv_row* rt_csv_at(const rt_csv* csv, uint32_t row);
uint64_t rt_csv_key_at_line(const rt_csv* csv, uint32_t line);

#endif
