// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the words C and C++ reserve. The shared lexer (libdesktop/text/lex.h) reads a keyword and a name alike as a word;
// the declaration parser and the resolver tell them apart here.

#ifndef RT_KEYWORDS_H
#define RT_KEYWORDS_H

#include "rt_base.h"

#include "libdesktop/text/lex.h"

// The keywords the declaration parser reacts to are named; every other one is RT_KW_OTHER, so a name can still be told apart.
// RT_KW_NONE is no keyword at all.
typedef enum rt_keyword
{
	RT_KW_NONE = 0,
	RT_KW_OTHER,
	RT_KW_ALIGNAS,
	RT_KW_ALIGNOF,
	RT_KW_AUTO,
	RT_KW_CLASS,
	RT_KW_CONCEPT,
	RT_KW_CONST,
	RT_KW_CONSTEVAL,
	RT_KW_CONSTEXPR,
	RT_KW_CONSTINIT,
	RT_KW_DECLTYPE,
	RT_KW_ENUM,
	RT_KW_EXPLICIT,
	RT_KW_EXPORT,
	RT_KW_EXTERN,
	RT_KW_FRIEND,
	RT_KW_INLINE,
	RT_KW_MUTABLE,
	RT_KW_NAMESPACE,
	RT_KW_NOEXCEPT,
	RT_KW_OPERATOR,
	RT_KW_PRIVATE,
	RT_KW_PROTECTED,
	RT_KW_PUBLIC,
	RT_KW_REQUIRES,
	RT_KW_RETURN,
	RT_KW_STATIC,
	RT_KW_STATIC_ASSERT,
	RT_KW_STRUCT,
	RT_KW_TEMPLATE,
	RT_KW_TYPEDEF,
	RT_KW_TYPENAME,
	RT_KW_UNION,
	RT_KW_USING,
	RT_KW_VIRTUAL,
} rt_keyword;

// The keyword text is in language, or RT_KW_NONE. In TXT_LANG_C a word only C++ reserves is a name: `int class;` declares one.
rt_keyword rt_keyword_of(txt_language language, dd_string text);

#endif
