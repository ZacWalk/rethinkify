// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP3. The contract drafted by the design owner (rethinkify-design.md, sections 3.1 and 3.2). The owner refines this
// header and keeps its functions; a change to one is asked of the design owner first.

// Purpose: Calculate Selection's expression parser (calc.h). It has no state: a value is read from text, and a value is
// written as the selection shows it.

#ifndef RT_CALC_H
#define RT_CALC_H

#include "rt_base.h"

#include <stdbool.h>

// The value of an arithmetic expression, with the operators and grouping calc.h accepts. False when it does not parse.
bool rt_calc_eval(dd_string expression, double* value);

// rt_calc_eval, and the reason it does not parse: error is calc.h's message ("Division by zero."), a static text. Empty
// when it parses. Calculate Selection shows it as "Invalid expression: " and the message.
bool rt_calc_parse(dd_string expression, double* value, dd_string* error);

// The value as Calculate Selection writes it, in arena: a whole number in the int64 range as its digits, else six decimals
// as std::to_string writes a double. The same text for the same value, as calc.h formats it.
dd_status rt_calc_format(double value, dd_arena* arena, dd_string* text);

#endif
