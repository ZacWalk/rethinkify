// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Starts a detected project's action from the Files tree, menu or commands.

#ifndef RT_PROJVIEW_H
#define RT_PROJVIEW_H

#include "rt_base.h"

#include "rt_projects.h"

// Runs action of project index in a console: Run, Build or Test (its command line comes from rt_projects_command), or the
// Console alone, in the project's folder.
dd_status rt_projview_run(size_t index, rt_project_action action);

#endif
