// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what is left of the conversions between sys's vocabulary and the base's. sys now speaks dd.h's types, so each
// conversion is the identity; the calls stay for the modules still written with them, and go as those modules are
// rewritten.

#ifndef RT_SYS_H
#define RT_SYS_H

#include "rt_base.h"

dd_string rt_sys_text(dd_string text);
dd_string rt_ld_text(dd_string text);
dd_view_u8 rt_sys_bytes(dd_view_u8 bytes);
dd_view_u8 rt_ld_bytes(dd_view_u8 bytes);
dd_slice_u8 rt_sys_storage(dd_slice_u8 storage);
dd_slice_u8 rt_ld_storage(dd_slice_u8 storage);
dd_status rt_sys_status(dd_status status);
dd_status rt_ld_status(dd_status status);

// Copies a failure into to, which may be null, and nothing is copied then.
void rt_ld_error(const dd_error* from, dd_error* to);

#endif
