// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP3. The port of calc.h's calc_parser: the same grammar, the same messages, and an error overwritten where the
// C++ overwrites it, so the message the user sees is the C++ program's.

#include "rt_calc.h"

#include "libdesktop/text/number.h"

#include <math.h>
#include <stdio.h>

// The deepest a parenthesised or signed factor may nest (calc.h's max_depth).
enum
{
	CALC_MAX_DEPTH = 256,
};

typedef struct calc_parser
{
	dd_string text;
	size_t pos;
	int32_t depth;
	dd_string error; // empty while there is none
} calc_parser;

static bool failed(const calc_parser* p)
{
	return p->error.len != 0;
}

static void skip_ws(calc_parser* p)
{
	while (p->pos < p->text.len && (p->text.p[p->pos] == ' ' || p->text.p[p->pos] == '\t')) ++p->pos;
}

static bool consume(calc_parser* p, uint8_t ch)
{
	skip_ws(p);
	if (p->pos < p->text.len && p->text.p[p->pos] == ch)
	{
		++p->pos;
		return true;
	}
	return false;
}

static double parse_expression(calc_parser* p);

static double parse_number(calc_parser* p)
{
	skip_ws(p);
	const size_t start = p->pos;
	bool seen_digit = false;
	bool seen_dot = false;
	while (p->pos < p->text.len)
	{
		const uint8_t ch = p->text.p[p->pos];
		if (ch >= '0' && ch <= '9')
		{
			seen_digit = true;
			++p->pos;
			continue;
		}
		if (ch == '.' && !seen_dot)
		{
			seen_dot = true;
			++p->pos;
			continue;
		}
		break;
	}

	if (!seen_digit)
	{
		p->error = dd_string_cstr("Expected a number.");
		return 0.0;
	}

	double value = 0.0;
	if (!txt_number_parse_double(ld_string_sub(p->text, start, p->pos - start), &value))
	{
		p->error = dd_string_cstr("Invalid number.");
		return 0.0;
	}
	return value;
}

static double parse_factor(calc_parser* p)
{
	if (++p->depth > CALC_MAX_DEPTH)
	{
		p->error = dd_string_cstr("Expression too deeply nested.");
		return 0.0;
	}
	skip_ws(p);
	double result;
	if (consume(p, '+')) result = parse_factor(p);
	else if (consume(p, '-')) result = -parse_factor(p);
	else if (consume(p, '('))
	{
		result = parse_expression(p);
		if (!consume(p, ')')) p->error = dd_string_cstr("Missing closing ')'.");
	}
	else result = parse_number(p);
	--p->depth;
	return result;
}

static double parse_term(calc_parser* p)
{
	double value = parse_factor(p);
	while (!failed(p))
	{
		if (consume(p, '*')) value *= parse_factor(p);
		else if (consume(p, '/'))
		{
			const double rhs = parse_factor(p);
			if (rhs == 0.0)
			{
				p->error = dd_string_cstr("Division by zero.");
				return 0.0;
			}
			value /= rhs;
		}
		else break;
	}
	return value;
}

static double parse_expression(calc_parser* p)
{
	double value = parse_term(p);
	while (!failed(p))
	{
		if (consume(p, '+')) value += parse_term(p);
		else if (consume(p, '-')) value -= parse_term(p);
		else break;
	}
	return value;
}

bool rt_calc_parse(dd_string expression, double* value, dd_string* error)
{
	calc_parser p = {.text = expression, .pos = 0, .depth = 0, .error = {0}};
	const double result = parse_expression(&p);
	skip_ws(&p);
	if (failed(&p))
	{
		*error = p.error;
		return false;
	}
	if (p.pos != p.text.len)
	{
		*error = dd_string_cstr("Unexpected trailing input.");
		return false;
	}
	*value = result;
	*error = (dd_string){0};
	return true;
}

bool rt_calc_eval(dd_string expression, double* value)
{
	dd_string error;
	return rt_calc_parse(expression, value, &error);
}

// Copies text into arena, where the value stays for the edit that writes it.
static dd_status keep_text(dd_arena* arena, dd_string text, dd_string* out)
{
	*out = dd_arena_string(arena, text);
	return out->p == NULL && text.len != 0 ? DD_NO_MEMORY : DD_OK;
}

dd_status rt_calc_format(double value, dd_arena* arena, dd_string* text)
{
	uint8_t digits[TXT_NUMBER_DOUBLE_TEXT_MAX];
	const dd_slice_u8 out = {digits, sizeof digits};

	// The integer's digits when the value is whole and fits int64, as calc_selection writes them
	if (isfinite(value) && value >= -9223372036854775808.0 && value < 9223372036854775808.0)
	{
		const int64_t whole = (int64_t)value;
		if ((double)whole == value)
		{
			dd_string shown;
			const dd_status status = txt_number_int64_text(whole, out, &shown);
			if (status != DD_OK) return status;
			return keep_text(arena, shown, text);
		}
	}

	if (isfinite(value))
	{
		dd_string shown;
		const dd_status status = txt_number_double_text(value, 6, out, &shown);
		if (status != DD_OK) return status;
		return keep_text(arena, shown, text);
	}

	// std::to_string writes a value that is not finite with the platform's printf, so the same call does here
	char printed[64];
	const int32_t length = snprintf(printed, sizeof printed, "%f", value);
	if (length < 0) return DD_INVALID_ARGUMENT;
	return keep_text(arena, ld_string_make((const uint8_t*)printed, (size_t)length), text);
}
