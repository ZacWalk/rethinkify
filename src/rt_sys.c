// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "rt_sys.h"

#include <stddef.h>

dd_string rt_sys_text(const dd_string text)
{
	return text;
}

dd_string rt_ld_text(const dd_string text)
{
	return text;
}

dd_view_u8 rt_sys_bytes(const dd_view_u8 bytes)
{
	return bytes;
}

dd_view_u8 rt_ld_bytes(const dd_view_u8 bytes)
{
	return bytes;
}

dd_slice_u8 rt_sys_storage(const dd_slice_u8 storage)
{
	return storage;
}

dd_slice_u8 rt_ld_storage(const dd_slice_u8 storage)
{
	return storage;
}

dd_status rt_sys_status(const dd_status status)
{
	return status;
}

dd_status rt_ld_status(const dd_status status)
{
	return status;
}

void rt_ld_error(const dd_error* from, dd_error* to)
{
	if (from != NULL && to != NULL && from != to)
	{
		*to = *from;
	}
}
