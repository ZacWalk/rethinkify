// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "rt_app.h"

#include "rt_path.h"

// The application's one state. Zero is the state before any module starts: no arena is made, no lock is taken and no
// document is open, so a module's start is the first thing that changes it. No document is active until one opens.
static rt_app app = {.docs = {.active = RT_RESIDENT_DOCUMENTS}};

rt_app* rt_state(void)
{
	return &app;
}

static size_t slot_of(const rt_docs* docs, const rt_doc* doc)
{
	for (size_t i = 0; i < RT_RESIDENT_DOCUMENTS; ++i)
	{
		if (docs->slot[i] == doc) return i;
	}
	return RT_RESIDENT_DOCUMENTS;
}

// The slot a full set gives up: the least recently used document that is neither active nor modified, since unsaved work
// is kept while a clean document can go. Only when every other document is modified is the least recently used of those
// given up, and the caller has asked the user to save before that.
static size_t victim_of(const rt_docs* docs)
{
	size_t best = RT_RESIDENT_DOCUMENTS;
	bool best_clean = false;
	for (size_t i = 0; i < RT_RESIDENT_DOCUMENTS; ++i)
	{
		if (i == docs->active || docs->slot[i] == NULL) continue;
		const bool clean = !txt_buffer_is_modified(rt_doc_buffer(docs->slot[i]));
		const bool older = best != RT_RESIDENT_DOCUMENTS && docs->last_use[i] < docs->last_use[best];
		if (best == RT_RESIDENT_DOCUMENTS || (clean && !best_clean) || (clean == best_clean && older))
		{
			best = i;
			best_clean = clean;
		}
	}
	return best;
}

rt_doc* rt_docs_add(rt_docs* docs, rt_doc* doc)
{
	if (doc == NULL) return NULL;
	const size_t existing = slot_of(docs, doc);
	if (existing != RT_RESIDENT_DOCUMENTS)
	{
		docs->last_use[existing] = ++docs->clock;
		docs->active = existing;
		return NULL;
	}

	size_t target = RT_RESIDENT_DOCUMENTS;
	for (size_t i = 0; i < RT_RESIDENT_DOCUMENTS && target == RT_RESIDENT_DOCUMENTS; ++i)
	{
		if (docs->slot[i] == NULL) target = i;
	}

	rt_doc* evicted = NULL;
	if (target == RT_RESIDENT_DOCUMENTS)
	{
		// A document is closed to make room, and the caller closes it.
		target = victim_of(docs);
		evicted = docs->slot[target];
	}
	else
	{
		++docs->count;
	}

	docs->slot[target] = doc;
	docs->last_use[target] = ++docs->clock;
	docs->active = target;
	return evicted;
}

bool rt_docs_use(rt_docs* docs, rt_doc* doc)
{
	const size_t slot = slot_of(docs, doc);
	if (slot == RT_RESIDENT_DOCUMENTS) return false;
	docs->last_use[slot] = ++docs->clock;
	docs->active = slot;
	return true;
}

rt_doc* rt_docs_remove(rt_docs* docs, rt_doc* doc)
{
	const size_t slot = slot_of(docs, doc);
	if (slot == RT_RESIDENT_DOCUMENTS) return NULL;
	docs->slot[slot] = NULL;
	--docs->count;
	if (docs->active == slot) docs->active = RT_RESIDENT_DOCUMENTS;
	return doc;
}

rt_doc* rt_docs_find(const rt_docs* docs, const dd_string path)
{
	for (size_t i = 0; i < RT_RESIDENT_DOCUMENTS; ++i)
	{
		if (docs->slot[i] != NULL && rt_path_compare(rt_doc_path(docs->slot[i]), path) == 0) return docs->slot[i];
	}
	return NULL;
}

rt_doc* rt_docs_active(const rt_docs* docs)
{
	return docs->active < RT_RESIDENT_DOCUMENTS ? docs->slot[docs->active] : NULL;
}
