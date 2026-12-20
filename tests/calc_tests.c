// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The Calculator tests: calc.h's expressions and rejections, ported with the same checks.

#include "rt_calc.h"

#include "rt_test_support.h"

typedef struct calc_case
{
	const char* expression;
	double value;
	const char* message;
} calc_case;

static void should_calc_expressions(rt_test_run* run)
{
	static const calc_case cases[] = {
		{"2+3*4", 14.0, "precedence"},
		{"(2+3)*4", 20.0, "parentheses"},
		{"-3+5", 2.0, "unary minus"},
		{"1.5*2", 3.0, "decimal point"},
		{"10/4", 2.5, "division"},
		{" 1 + 2 ", 3.0, "whitespace"},
	};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		double value = 0.0;
		if (!rt_test_expect_true(run, rt_calc_eval(dd_string_cstr(cases[i].expression), &value),
		                         dd_string_cstr(cases[i].message)))
			return;
		if (!rt_test_expect_true(run, value == cases[i].value, dd_string_cstr(cases[i].message)))
			return;
	}
}

// What a rejected expression says, as calc.h says it: the first message that was set, and the one the parser ends on.
static void should_calc_reject_bad_input(rt_test_run* run)
{
	static const calc_case cases[] = {
		{"1/0", 0.0, "Division by zero."},
		{"1+2 abc", 0.0, "Unexpected trailing input."},
		{"(1+2", 0.0, "Missing closing ')'."},
		{"", 0.0, "Expected a number."},
	};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		double value = 0.0;
		dd_string error;
		if (!rt_test_expect_true(run, !rt_calc_parse(dd_string_cstr(cases[i].expression), &value, &error),
		                         dd_string_cstr(cases[i].expression)))
			return;
		if (!rt_test_expect_equal_string(run, dd_string_cstr(cases[i].message), error,
		                                 dd_string_cstr(cases[i].expression)))
			return;
	}
}

// Whole numbers print as integers, and everything else with six decimals, as std::to_string prints a double.
static void should_calc_format_as_calculate_selection_does(rt_test_run* run)
{
	static const struct
	{
		double value;
		const char* text;
	} cases[] = {
		{14.0, "14"},
		{-3.0, "-3"},
		{2.5, "2.500000"},
		{0.1 + 0.2, "0.300000"},
	};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		dd_string text;
		if (!rt_test_expect_true(run, rt_calc_format(cases[i].value, rt_test_arena(run), &text) == DD_OK,
		                         dd_string_cstr(cases[i].text)))
			return;
		if (!rt_test_expect_equal_string(run, dd_string_cstr(cases[i].text), text, dd_string_cstr("the value's text")))
			return;
	}
}

static void should_calc_expressions_case(dd_test* t)
{
	rt_test_case(t, should_calc_expressions);
}

static void should_calc_reject_bad_input_case(dd_test* t)
{
	rt_test_case(t, should_calc_reject_bad_input);
}

static void should_calc_format_as_calculate_selection_does_case(dd_test* t)
{
	rt_test_case(t, should_calc_format_as_calculate_selection_does);
}

static const dd_test_case cases[] = {
	{"should_calc_expressions", should_calc_expressions_case},
	{"should_calc_reject_bad_input", should_calc_reject_bad_input_case},
	{"should_calc_format_as_calculate_selection_does", should_calc_format_as_calculate_selection_does_case},
};

const dd_test_suite rt_calc_suite = {"calc", cases, sizeof cases / sizeof cases[0]};
