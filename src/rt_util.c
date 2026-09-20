// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "rt_util.h"

#include "libdesktop/sys/info.h"

bool rt_host_is_windows(void)
{
	return dd_string_eq(sys_os_name(), dd_string_cstr("Windows"));
}

bool rt_host_names_fold_case(void)
{
	return rt_host_is_windows() || dd_string_eq(sys_os_name(), dd_string_cstr("macOS"));
}

dd_string rt_host_system_name(void)
{
	return sys_os_name();
}

rt_line_ending rt_default_line_ending(void)
{
	return rt_host_is_windows() ? RT_EOL_DOS : RT_EOL_UNIX;
}
