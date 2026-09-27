// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "rt_keywords.h"

#include <string.h>

typedef struct rt_keyword_entry
{
	dd_string name;
	rt_keyword kw;
	bool in_c; // C reserves it too
} rt_keyword_entry;

// Sorted by name, bytes then length, for the binary search in rt_keyword_of.
static const rt_keyword_entry keywords[] = {
	{DD_STR("alignas"), RT_KW_ALIGNAS, true},
	{DD_STR("alignof"), RT_KW_ALIGNOF, true},
	{DD_STR("and"), RT_KW_OTHER, false},
	{DD_STR("and_eq"), RT_KW_OTHER, false},
	{DD_STR("asm"), RT_KW_OTHER, true},
	{DD_STR("auto"), RT_KW_AUTO, true},
	{DD_STR("bitand"), RT_KW_OTHER, false},
	{DD_STR("bitor"), RT_KW_OTHER, false},
	{DD_STR("bool"), RT_KW_OTHER, true},
	{DD_STR("break"), RT_KW_OTHER, true},
	{DD_STR("case"), RT_KW_OTHER, true},
	{DD_STR("catch"), RT_KW_OTHER, false},
	{DD_STR("char"), RT_KW_OTHER, true},
	{DD_STR("char16_t"), RT_KW_OTHER, false},
	{DD_STR("char32_t"), RT_KW_OTHER, false},
	{DD_STR("char8_t"), RT_KW_OTHER, false},
	{DD_STR("class"), RT_KW_CLASS, false},
	{DD_STR("co_await"), RT_KW_OTHER, false},
	{DD_STR("co_return"), RT_KW_OTHER, false},
	{DD_STR("co_yield"), RT_KW_OTHER, false},
	{DD_STR("compl"), RT_KW_OTHER, false},
	{DD_STR("concept"), RT_KW_CONCEPT, false},
	{DD_STR("const"), RT_KW_CONST, true},
	{DD_STR("const_cast"), RT_KW_OTHER, false},
	{DD_STR("consteval"), RT_KW_CONSTEVAL, false},
	{DD_STR("constexpr"), RT_KW_CONSTEXPR, true},
	{DD_STR("constinit"), RT_KW_CONSTINIT, false},
	{DD_STR("continue"), RT_KW_OTHER, true},
	{DD_STR("decltype"), RT_KW_DECLTYPE, false},
	{DD_STR("default"), RT_KW_OTHER, true},
	{DD_STR("delete"), RT_KW_OTHER, false},
	{DD_STR("do"), RT_KW_OTHER, true},
	{DD_STR("double"), RT_KW_OTHER, true},
	{DD_STR("dynamic_cast"), RT_KW_OTHER, false},
	{DD_STR("else"), RT_KW_OTHER, true},
	{DD_STR("enum"), RT_KW_ENUM, true},
	{DD_STR("explicit"), RT_KW_EXPLICIT, false},
	{DD_STR("export"), RT_KW_EXPORT, false},
	{DD_STR("extern"), RT_KW_EXTERN, true},
	{DD_STR("false"), RT_KW_OTHER, true},
	{DD_STR("float"), RT_KW_OTHER, true},
	{DD_STR("for"), RT_KW_OTHER, true},
	{DD_STR("friend"), RT_KW_FRIEND, false},
	{DD_STR("goto"), RT_KW_OTHER, true},
	{DD_STR("if"), RT_KW_OTHER, true},
	{DD_STR("inline"), RT_KW_INLINE, true},
	{DD_STR("int"), RT_KW_OTHER, true},
	{DD_STR("long"), RT_KW_OTHER, true},
	{DD_STR("mutable"), RT_KW_MUTABLE, false},
	{DD_STR("namespace"), RT_KW_NAMESPACE, false},
	{DD_STR("new"), RT_KW_OTHER, false},
	{DD_STR("noexcept"), RT_KW_NOEXCEPT, false},
	{DD_STR("not"), RT_KW_OTHER, false},
	{DD_STR("not_eq"), RT_KW_OTHER, false},
	{DD_STR("nullptr"), RT_KW_OTHER, true},
	{DD_STR("operator"), RT_KW_OPERATOR, false},
	{DD_STR("or"), RT_KW_OTHER, false},
	{DD_STR("or_eq"), RT_KW_OTHER, false},
	{DD_STR("private"), RT_KW_PRIVATE, false},
	{DD_STR("protected"), RT_KW_PROTECTED, false},
	{DD_STR("public"), RT_KW_PUBLIC, false},
	{DD_STR("register"), RT_KW_OTHER, true},
	{DD_STR("reinterpret_cast"), RT_KW_OTHER, false},
	{DD_STR("requires"), RT_KW_REQUIRES, false},
	{DD_STR("return"), RT_KW_RETURN, true},
	{DD_STR("short"), RT_KW_OTHER, true},
	{DD_STR("signed"), RT_KW_OTHER, true},
	{DD_STR("sizeof"), RT_KW_OTHER, true},
	{DD_STR("static"), RT_KW_STATIC, true},
	{DD_STR("static_assert"), RT_KW_STATIC_ASSERT, true},
	{DD_STR("static_cast"), RT_KW_OTHER, false},
	{DD_STR("struct"), RT_KW_STRUCT, true},
	{DD_STR("switch"), RT_KW_OTHER, true},
	{DD_STR("template"), RT_KW_TEMPLATE, false},
	{DD_STR("this"), RT_KW_OTHER, false},
	{DD_STR("thread_local"), RT_KW_OTHER, true},
	{DD_STR("throw"), RT_KW_OTHER, false},
	{DD_STR("true"), RT_KW_OTHER, true},
	{DD_STR("try"), RT_KW_OTHER, false},
	{DD_STR("typedef"), RT_KW_TYPEDEF, true},
	{DD_STR("typeid"), RT_KW_OTHER, false},
	{DD_STR("typename"), RT_KW_TYPENAME, false},
	{DD_STR("union"), RT_KW_UNION, true},
	{DD_STR("unsigned"), RT_KW_OTHER, true},
	{DD_STR("using"), RT_KW_USING, false},
	{DD_STR("virtual"), RT_KW_VIRTUAL, false},
	{DD_STR("void"), RT_KW_OTHER, true},
	{DD_STR("volatile"), RT_KW_OTHER, true},
	{DD_STR("wchar_t"), RT_KW_OTHER, false},
	{DD_STR("while"), RT_KW_OTHER, true},
	{DD_STR("xor"), RT_KW_OTHER, false},
	{DD_STR("xor_eq"), RT_KW_OTHER, false},
};

rt_keyword rt_keyword_of(const txt_language language, const dd_string text)
{
	if (text.len < 2 || text.len > 16 || text.p[0] < 'a' || text.p[0] > 'z') return RT_KW_NONE;
	size_t lo = 0;
	size_t hi = sizeof keywords / sizeof keywords[0];
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		const dd_string name = keywords[mid].name;
		const size_t common = name.len < text.len ? name.len : text.len;
		int32_t order = memcmp(name.p, text.p, common);
		if (order == 0) order = name.len < text.len ? -1 : (name.len > text.len ? 1 : 0);
		if (order == 0) return keywords[mid].in_c || language != TXT_LANG_C ? keywords[mid].kw : RT_KW_NONE;
		if (order < 0) lo = mid + 1;
		else hi = mid;
	}
	return RT_KW_NONE;
}
