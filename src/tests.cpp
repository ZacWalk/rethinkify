// tests.cpp — Unit tests for document editing, undo/redo, search, and utilities

#include "pch.h"
#include "app.h"
#include "document.h"
#include "app_state.h"
#include "view_doc.h"
#include "view_doc_edit.h"
#include "view_doc_markdown.h"
#include "view_list_files.h"
#include "view_list_search.h"
#include "view_list_changes.h"
#include "review_audit.h"
#include "calc.h"
#include "json.h"
#include "test.h"
#include "test_process.h"
#include "updates.h"
#include "libdesktop/ui/input_manager.h"
#include "libdesktop/ui/test_support.h"
#include "libdesktop/platform/test_support.h"

#include <filesystem>
#include <thread>

class null_events final : public document_events
{
public:
	void invalidate(uint32_t) override {}

	void invalidate_lines(int, int) override {}

	void lines_changed(int, int) override {}

	void line_count_changed(int, int) override {}

	void ensure_visible(const text_location&) override {}
};

static null_events null_ev;

static core::file_path test_file_path(const std::string_view name)
{
	return platform::current_directory().combine_file(name);
}

// A path the tests write the Windows way, as this platform spells it: core writes its own separator
static std::string spelled(const std::string_view path)
{
	return core::file_path{path}.str();
}

// A rooted folder that need not exist: on a drive on Windows, under the root elsewhere
static core::file_path rooted_test_folder(const std::string_view name)
{
	return core::file_path{std::format("{}{}", core::windows_path_semantics ? "c:\\" : "/", name)};
}

// The window and measurement stubs live in libdesktop-ui, so every application that
// tests a view shares one copy and only one has to change when the shared control contract does.
using stub_control_host = ui::test::fake_control_host;
using stub_measure_context = ui::test::fake_measure_context;

// A real input_manager over an offscreen frame host keeps these tests on the same
// focus, typing, and context-menu path as the application without opening a window.
class headless_frame_host final : public ui::frame_host
{
	// The control shown, its app's, which outlives the fixture holding this
	ui::control& _root;
	std::function<void(bool, ui::control*)> _focus_callback;

public:
	headless_frame_host(ui::control& root, std::function<void(bool, ui::control*)> focus_callback) :
		_root(root), _focus_callback(std::move(focus_callback))
	{
	}

	void on_window_layout(render::measure_context&, core::sizei, bool) override {}
	void on_window_paint(render::draw_context&) override {}
	void visit_elements(core::function_ref<void(ui::element&, core::pointi)> visit) override { visit(_root, {}); }
	bool on_event(const ui::frame_event& event) override
	{
		return ui::dispatch(event, [this](const ui::focus_changed_event& e)
		{
			if (_focus_callback) _focus_callback(e.has_focus, e.child);
		});
	}
};

class headless_control_host final
{
	headless_frame_host& _frame;

public:
	ui::test::fake_measure_context metrics;
	std::vector<ui::command_ptr> last_menu;
	bool focused = false;
	bool captured = false;
	platform::cursor cursor = platform::cursor::normal;
	core::pointi screen_origin;

	explicit headless_control_host(headless_frame_host& frame) : _frame(frame) {}

	render::measure_context* measure() { return &metrics; }
	void invalidate(core::recti) {}
	bool has_keyboard_focus() const { return focused; }
	void take_keyboard_focus() { focused = true; }
	void capture_pointer(bool value) { captured = value; }
	void set_cursor(platform::cursor value) { cursor = value; }
	core::pointi client_to_screen(core::pointi point) const
	{
		return {point.x + screen_origin.x, point.y + screen_origin.y};
	}
	void track_menu(core::recti, const std::vector<ui::command_ptr>& commands) { last_menu = commands; }
	ui::frame_ptr create_popup(ui::frame_host&, const render::color_style&) { return nullptr; }
	ui::frame_host* listener() const { return &_frame; }
	void text_input(bool, core::recti) {}
	void caret_timer(bool, std::chrono::milliseconds) {}
	bool is_dialog() const { return false; }
	void close(bool) {}
};

// A control shown in the frame host, through the window's stand-in and the input manager over them, each declared before
// what refers to it
struct headless_control_fixture
{
	headless_frame_host frame;
	headless_control_host host{frame};
	ui::input_manager_ptr input = std::make_unique<ui::input_manager>(host);

	explicit headless_control_fixture(ui::control& control, std::function<void(bool, ui::control*)> on_focus = {}) :
		frame(control, std::move(on_focus))
	{
		input->layout();
	}
};

static void insert_chars(const document_ptr& doc, const std::string_view chars,
                         text_location location = text_location(0, 0))
{
	undo_group ug(doc);

	for (const auto c : chars)
	{
		location = doc->insert_text(ug, location, c);
	}
}

static void test_edit_undo_redo(const char* initial, const char* expected,
                                const std::function<void(const document_ptr&, undo_group&)>& edit)
{
	const auto doc = std::make_shared<document>(null_ev, initial);
	{
		undo_group ug(doc);
		edit(doc, ug);
		should::is_equal(expected, doc->str());
	}
	doc->undo();
	should::is_equal(initial, doc->str(), "undo");
	doc->redo();
	should::is_equal(expected, doc->str(), "redo");
}

static void should_insert_single_chars()
{
	const auto text1 = "Hello\nWorld";
	const auto text2 = "Line\n";

	const auto doc = std::make_shared<document>(null_ev);

	insert_chars(doc, text1);
	should::is_equal(text1, doc->str());

	insert_chars(doc, text2);
	should::is_equal(std::string(text2) + text1, doc->str());
}

static void should_split_line()
{
	test_edit_undo_redo("line of text", "line\n of text", [](const document_ptr& doc, undo_group& ug)
	{ doc->insert_text(ug, text_location(4, 0), u8'\n'); });
}

static void should_combine_line()
{
	test_edit_undo_redo("line \nof text", "line of text",
	                    [](const document_ptr& doc, undo_group& ug) { doc->delete_text(ug, text_location(0, 1)); });
}

static void should_delete_chars()
{
	test_edit_undo_redo("one\ntwo\nthree", "oe\nto\ntree", [](const document_ptr& doc, undo_group& ug)
	{
		doc->delete_text(ug, text_location(2, 0));
		doc->delete_text(ug, text_location(2, 1));
		doc->delete_text(ug, text_location(2, 2));
	});
}

static void should_delete_selection()
{
	test_edit_undo_redo("line of text", "lixt", [](const document_ptr& doc, undo_group& ug)
	{ doc->delete_text(ug, text_selection(2, 0, 10, 0)); });
}

static void should_delete2_line_selection()
{
	test_edit_undo_redo("one\ntwo\nthree", "onree", [](const document_ptr& doc, undo_group& ug)
	{ doc->delete_text(ug, text_selection(2, 0, 2, 2)); });
}

static void should_delete1_line_selection()
{
	test_edit_undo_redo("one\ntwo\nthree", "on", [](const document_ptr& doc, undo_group& ug)
	{
		doc->delete_text(ug, text_selection(2, 1, 2, 2));
		should::is_equal("one\ntwree", doc->str());
		doc->delete_text(ug, text_selection(2, 0, 5, 1));
	});
}

static void should_insert_selection()
{
	test_edit_undo_redo("line of text", "line oone\ntwo\nthreef text", [](const document_ptr& doc, undo_group& ug)
	{ doc->insert_text(ug, text_location(6, 0), "one\ntwo\nthree"); });
}

static void should_insert_crlf_text()
{
	test_edit_undo_redo("ab", "aone\ntwo\nthreeb", [](const document_ptr& doc, undo_group& ug)
	{ doc->insert_text(ug, text_location(1, 0), "one\r\ntwo\r\nthree"); });
}

static void should_return_selection()
{
	const auto doc = std::make_shared<document>(null_ev, "one\ntwo\nthree");

	should::is_equal("e\ntwo\nth", combine(doc->text(text_selection(2, 0, 2, 2))));
}

static void should_cut_and_paste()
{
	test_edit_undo_redo("one\ntwo\nthree", "one\none\ntwo\nthreetwo\nthree", [](const document_ptr& doc, undo_group& ug)
	{ doc->insert_text(ug, text_location(0, 1), doc->str()); });
}

static void should_reformat_json_preserves_strings()
{
	// Structural characters ({ } : ,) that appear inside string literals must be
	// emitted verbatim and not treated as JSON structure.
	const auto doc = std::make_shared<document>(null_ev, "{\"url\":\"http://example.com\",\"note\":\"a, b {x}\"}");
	doc->reformat_json();
	const auto result = doc->str();

	should::is_equal_true(result.contains("http://example.com"), "colon/slashes inside string preserved");
	should::is_equal_true(result.contains("a, b {x}"), "comma and braces inside string preserved");
}

static void should_ignore_carriage_return_char()
{
	const auto doc = std::make_shared<document>(null_ev, "ab");
	{
		undo_group ug(doc);
		doc->insert_text(ug, text_location(1, 0), '\r');
	}

	should::is_equal("ab", doc->str());
	should::is_equal(false, doc->can_undo(), "CR records no undo step");
	should::is_equal(false, doc->is_modified(), "CR does not modify");
}

static void should_delete_back_multibyte_char()
{
	const std::string_view initial = "a\xC3\xA9"
									 "b"; // a + U+00E9 + b
	const auto doc = std::make_shared<document>(null_ev, initial);
	{
		undo_group ug(doc);
		doc->delete_text(ug, text_location(3, 0));
	}

	should::is_equal("ab", doc->str(), "whole codepoint erased");
	doc->undo();
	should::is_equal(initial, doc->str(), "undo restores the codepoint");
	doc->redo();
	should::is_equal("ab", doc->str(), "redo");
}

static void should_max_line_length_grows_on_typing()
{
	const auto doc = std::make_shared<document>(null_ev, "ab\nlonger line");
	should::is_equal(11, doc->max_line_length(), "initial longest line");

	{
		undo_group ug(doc);
		auto location = text_location(2, 0);
		for (const auto c : std::string_view("cdefghijklmn")) location = doc->insert_text(ug, location, c);
	}

	should::is_equal(14, doc->max_line_length(), "max line length after typing");
}

static double calc_value(const std::string_view expression)
{
	calc_parser parser(expression);
	const auto value = parser.parse();
	should::is_equal_true(value.has_value(), std::format("parse '{}': {}", expression, parser.error()));
	return value.value_or(0.0);
}

static void should_calc_expressions()
{
	should::is_equal_true(calc_value("2+3*4") == 14.0, "precedence");
	should::is_equal_true(calc_value("(2+3)*4") == 20.0, "parentheses");
	should::is_equal_true(calc_value("-3+5") == 2.0, "unary minus");
	should::is_equal_true(calc_value("1.5*2") == 3.0, "decimal point");
	should::is_equal_true(calc_value("10/4") == 2.5, "division");
	should::is_equal_true(calc_value(" 1 + 2 ") == 3.0, "whitespace");
}

static void should_calc_rejects_bad_input()
{
	calc_parser div_zero("1/0");
	should::is_equal(false, div_zero.parse().has_value(), "division by zero rejected");
	should::is_equal("Division by zero.", div_zero.error());

	calc_parser trailing("1+2 abc");
	should::is_equal(false, trailing.parse().has_value(), "trailing garbage rejected");

	calc_parser unbalanced("(1+2");
	should::is_equal(false, unbalanced.parse().has_value(), "missing paren rejected");

	calc_parser empty("");
	should::is_equal(false, empty.parse().has_value(), "empty input rejected");
}

// ── util.h string tests ────────────────────────────────────────────────────────

static void should_to_lower()
{
	should::is_equal(L'a', core::to_lower(L'A'));
	should::is_equal(L'z', core::to_lower(L'Z'));
	should::is_equal(L'a', core::to_lower(L'a'));
	should::is_equal(L'5', core::to_lower(L'5'));
}

static void should_unquote()
{
	should::is_equal("hello", core::unquote("\"hello\""));
	should::is_equal("hello", core::unquote("'hello'"));
	should::is_equal("hello", core::unquote("hello"));
	should::is_equal("", core::unquote(""));
}

static void should_icmp()
{
	should::is_equal(0, core::icmp("Hello", "hello"));
	should::is_equal(0, core::icmp("", ""));
	should::is_equal_true(core::icmp("abc", "def") < 0);
	should::is_equal_true(core::icmp("def", "abc") > 0);
	should::is_equal_true(core::icmp("ab", "abc") < 0);
	should::is_equal_true(core::icmp("abc", "ab") > 0);
	should::is_equal(1, core::icmp("", "a"));
	should::is_equal(-1, core::icmp("a", ""));
}

static void should_find_in_text()
{
	should::is_equal(0, static_cast<int>(find_in_text("Hello World", "hello")));
	should::is_equal(6, static_cast<int>(find_in_text("Hello World", "world")));
	should::is_equal(static_cast<int>(std::string_view::npos), static_cast<int>(find_in_text("Hello", "xyz")));
	should::is_equal(static_cast<int>(std::string_view::npos), static_cast<int>(find_in_text("", "abc")));
	should::is_equal(static_cast<int>(std::string_view::npos), static_cast<int>(find_in_text("abc", "")));
	should::is_equal(4, static_cast<int>(find_in_text("say Hello", "Hello", true)), "case kept, a capital first");
	should::is_equal(static_cast<int>(std::string_view::npos), static_cast<int>(find_in_text("hello", "Hello", true)));
}

// Find's matches: smart case, never overlapping, and the next one after the selection either way round
static void should_find_text_in_lines_and_step_through_it()
{
	const std::vector<std::string> lines{"Alpha beta", "gamma ALPHA", "", "alphalpha"};
	const auto where = [](const std::vector<quick_open::text_match>& matches)
	{
		return join(matches, [](const quick_open::text_match& m) { return std::format("{}:{}", m.line, m.column); },
		            " ");
	};
	const auto matches = quick_open::find_text(lines, "alpha");
	should::is_equal("0:0 1:6 3:0", where(matches), "case ignored, and a match never overlaps the one before");
	should::is_equal("0:0", where(quick_open::find_text(lines, "Alpha")), "a capital makes case count");
	should::is_equal("0:0 1:6", where(quick_open::find_text(lines, "alpha", 2)), "as many as asked for");

	const auto next = [&](const text_selection& s, const bool forward)
	{
		return quick_open::next_match(matches, s, forward);
	};
	should::is_equal(0, next(text_selection{0, 0, 0, 0}, true), "the caret on a match finds it");
	should::is_equal(1, next(text_selection{0, 0, 5, 0}, true), "the match selected finds the one after it");
	should::is_equal(0, next(text_selection{9, 3, 9, 3}, true), "past the last, round to the first");
	should::is_equal(0, next(text_selection{6, 1, 11, 1}, false), "back from a match, the one before it");
	should::is_equal(2, next(text_selection{0, 0, 5, 0}, false), "back from the first, round to the last");
	should::is_equal(-1, quick_open::next_match({}, text_selection{}, true), "none where nothing matched");
}

// The rows a side-by-side view shows: lines kept across from each other, one replaced beside its replacement, and
// what only one side has across from a gap
static void should_line_up_two_versions_side_by_side()
{
	const auto kinds = [](const std::vector<diff::row>& rows)
	{
		return join(rows, [](const diff::row& r)
		{
			switch (r.kind)
			{
			case diff::row_kind::same: return std::format("{}={}", r.left, r.right);
			case diff::row_kind::changed: return std::format("{}~{}", r.left, r.right);
			case diff::row_kind::removed: return std::format("{}-", r.left);
			default: return std::format("+{}", r.right);
			}
		}, " ");
	};

	const std::vector<std::string> head{"a", "b", "c", "d", "e"};
	const std::vector<std::string> work{"a", "B", "c", "e", "f"};
	const auto rows = diff::side_by_side(head, work);
	should::is_equal("0=0 1~1 2=2 3- 4=3 +4", kinds(rows), "kept, replaced, removed and added");
	should::is_equal("1 3 5", join(diff::change_starts(rows), [](const int i) { return std::to_string(i); }, " "),
	                 "where each change starts");
	should::is_equal("0=0 1=1", kinds(diff::side_by_side(head, std::vector<std::string>{"a", "b"})).substr(0, 7),
	                 "what both start with is kept");
	should::is_equal("0~0 1~1 +2",
	                 kinds(diff::side_by_side(std::vector<std::string>{"x", "y"},
	                                          std::vector<std::string>{"p", "q", "r"}, 1)),
	                 "too different to align, all of one replaced by all of the other");

	const auto ends = diff::common_ends("int two;", "int deux;");
	should::is_equal_true(ends.prefix == 4 && ends.suffix == 1, "a replaced line marks only what changed in it");
	const auto accented = diff::common_ends("caf\xC3\xA9 x", "caf\xC3\xA8 x");
	should::is_equal_true(accented.prefix == 3 && accented.suffix == 2, "never in the middle of a character");
}

static void should_combine_lines()
{
	std::vector<std::string_view> lines = {"one", "two", "three"};
	should::is_equal("one\ntwo\nthree", combine(lines));
	should::is_equal("one, two, three", combine(lines, ", "));

	std::vector<std::string_view> single = {"only"};
	should::is_equal("only", combine(single));
}

static void should_replace_string()
{
	should::is_equal("hello world", replace("hello there", "there", "world"));
	should::is_equal("aXbXc", replace("a.b.c", ".", "X"));
	should::is_equal("unchanged", replace("unchanged", "xyz", "abc"));
	should::is_equal("abc", replace("abc", "", "X")); // empty find must not loop forever
}

static void should_is_empty()
{
	should::is_equal_true(core::is_empty(static_cast<const char*>(nullptr)));
	should::is_equal_true(core::is_empty(""));
	should::is_equal(false, core::is_empty("x"));
}

// ── util.h geometry tests ──────────────────────────────────────────────────────

static void should_ipoint_ops()
{
	constexpr core::pointi a(3, 4);
	constexpr core::pointi b(1, 2);
	constexpr auto sum = a + b;
	should::is_equal(4, sum.x);
	should::is_equal(6, sum.y);

	constexpr auto neg = -a;
	should::is_equal(-3, neg.x);
	should::is_equal(-4, neg.y);

	should::is_equal_true(core::pointi(1, 2) == core::pointi(1, 2));
	should::is_equal(false, core::pointi(1, 2) == core::pointi(3, 4));
}

static void should_isize_ops()
{
	should::is_equal_true(core::sizei(10, 20) == core::sizei(10, 20));
	should::is_equal(false, core::sizei(10, 20) == core::sizei(10, 21));
}

static void should_irect_ops()
{
	const core::recti r(10, 20, 110, 120);
	should::is_equal(100, r.width());
	should::is_equal(100, r.height());

	should::is_equal_true(r.contains(core::pointi(50, 50)));
	should::is_equal(false, r.contains(core::pointi(0, 0)));
	should::is_equal(false, r.contains(core::pointi(200, 200)));

	const auto offset = r.offset(5, 10);
	should::is_equal(15, offset.left);
	should::is_equal(30, offset.top);

	const auto inflated = r.inflate(2);
	should::is_equal(8, inflated.left);
	should::is_equal(18, inflated.top);
	should::is_equal(112, inflated.right);
	should::is_equal(122, inflated.bottom);

	const core::recti a(0, 0, 10, 10);
	const core::recti b(5, 5, 15, 15);
	const core::recti c(20, 20, 30, 30);
	should::is_equal_true(a.intersects(b));
	should::is_equal(false, a.intersects(c));
}

// ── util.h misc tests ──────────────────────────────────────────────────────────

static void should_clamp_value()
{
	should::is_equal(5, std::clamp(5, 0, 10));
	should::is_equal(0, std::clamp(-1, 0, 10));
	should::is_equal(10, std::clamp(15, 0, 10));
	should::is_equal(5, std::clamp(5, 5, 5));
}

static void should_fnv1a_hash()
{
	const auto h1 = core::fnv1a_i("hello");
	const auto h2 = core::fnv1a_i("HELLO");
	const auto h3 = core::fnv1a_i("world");
	should::is_equal(static_cast<int>(h1), static_cast<int>(h2));
	should::is_equal_true(h1 != h3);
}

// ── core::file_path tests ────────────────────────────────────────────────────────────

static void should_file_path_ops()
{
	should::is_equal(6u, core::find_ext("readme.txt"));
	should::is_equal(4u, core::find_ext("test.cpp"));
	should::is_equal(4u, core::find_ext("none"));

	should::is_equal(3u, core::find_last_slash("src/file.cpp"));
	should::is_equal(3u, core::find_last_slash("src\\file.cpp"));

	const core::file_path p("C:\\code\\project");
	const auto combined = core::folder_path{p.str()}.combine_file("file.txt");
	should::is_equal(spelled("C:\\code\\project\\file.txt"), combined.str());

	should::is_equal_true(core::is_path_sep('/'));
	should::is_equal_true(core::is_path_sep('\\'));
	should::is_equal(false, core::is_path_sep('x'));

	// Path separator normalization: either separator in, the platform's own out
	should::is_equal_true(core::file_path{"c:\\folder"} == core::file_path{"c:/folder"}, "slash vs backslash");
	const auto native = core::windows_path_semantics ? "c:\\folder" : "c:/folder";
	const auto foreign = core::windows_path_semantics ? "c:/folder" : "c:\\folder";
	should::is_equal(native, core::file_path{foreign}.str(), "the other separator normalized");
	should::is_equal(native, core::file_path{"c:\\folder\\"}.str(), "trailing sep stripped");
	const auto root = core::windows_path_semantics ? "C:\\" : "/";
	should::is_equal(root, core::file_path{root}.str(), "root preserved");
}

// ── encoding detection tests ───────────────────────────────────────────────────

static void check_encoding(const uint8_t* data, const size_t size, file_encoding expected_enc,
                           const int expected_header, const std::string_view msg)
{
	int headerLen = 0;
	const auto enc = detect_encoding(data, size, headerLen);
	should::is_equal(static_cast<int>(expected_enc), static_cast<int>(enc), msg);
	should::is_equal(expected_header, headerLen, std::string(msg) + " header");
}

static void should_detect_utf8_bom()
{
	constexpr uint8_t data[] = {0xEF, 0xBB, 0xBF, 'H', 'e', 'l', 'l', 'o'};
	check_encoding(data, sizeof(data), file_encoding::utf8, 3, "UTF-8 BOM");
}

static void should_detect_utf16le_bom()
{
	constexpr uint8_t data[] = {0xFF, 0xFE, 'H', 0x00, 'i', 0x00};
	check_encoding(data, sizeof(data), file_encoding::utf16, 2, "UTF-16 LE BOM");
}

static void should_detect_utf16be_bom()
{
	constexpr uint8_t data[] = {0xFE, 0xFF, 0x00, 'H', 0x00, 'i'};
	check_encoding(data, sizeof(data), file_encoding::utf16be, 2, "UTF-16 BE BOM");
}

static void should_detect_utf32le_bom()
{
	constexpr uint8_t data[] = {0xFF, 0xFE, 0x00, 0x00, 'H', 0x00, 0x00, 0x00};
	check_encoding(data, sizeof(data), file_encoding::utf32, 4, "UTF-32 LE BOM");
}

static void should_detect_utf32be_bom()
{
	constexpr uint8_t data[] = {0x00, 0x00, 0xFE, 0xFF, 0x00, 0x00, 0x00, 'H'};
	check_encoding(data, sizeof(data), file_encoding::utf32be, 4, "UTF-32 BE BOM");
}

static void should_detect_utf16le_no_bom()
{
	constexpr uint8_t data[] = {'H', 0x00, 'i', 0x00};
	check_encoding(data, sizeof(data), file_encoding::utf16, 0, "UTF-16 LE no BOM");
}

static void should_detect_utf16be_no_bom()
{
	constexpr uint8_t data[] = {0x00, 'H', 0x00, 'i'};
	check_encoding(data, sizeof(data), file_encoding::utf16be, 0, "UTF-16 BE no BOM");
}

static void should_detect_utf8_default()
{
	constexpr uint8_t data[] = {'H', 'e', 'l', 'l', 'o'};
	check_encoding(data, sizeof(data), file_encoding::utf8, 0, "default UTF-8");
}

static void should_detect_utf8_without_bom()
{
	constexpr uint8_t data[] = {'H', 'e', 'l', 'l', 'o', ' ', 'W', 'o', 'r', 'l', 'd'};
	check_encoding(data, sizeof(data), file_encoding::utf8, 0, "UTF-8 without BOM");
}

static void should_detect_small_files()
{
	constexpr uint8_t one[] = {'A'};
	check_encoding(one, 1, file_encoding::utf8, 0, "1-byte file");

	constexpr uint8_t bom16[] = {0xFF, 0xFE};
	check_encoding(bom16, 2, file_encoding::utf16, 2, "2-byte UTF-16 LE BOM");

	constexpr uint8_t bom8[] = {0xEF, 0xBB, 0xBF};
	check_encoding(bom8, 3, file_encoding::utf8, 3, "3-byte UTF-8 BOM");
}

static void should_prioritize_utf32_over_utf16_bom()
{
	const uint8_t data[] = {0xFF, 0xFE, 0x00, 0x00, 0x41, 0x00, 0x00, 0x00};
	check_encoding(data, sizeof(data), file_encoding::utf32, 4, "UTF-32 LE over UTF-16 LE");
}

// ── encoding conversion tests ──────────────────────────────────────────────────

static void should_utf8_to_utf16_ascii()
{
	// Pure ASCII round-trips through UTF-8 conversion
	should::is_equal_true(core::utf8_to_utf16("Hello") == L"Hello", "ascii utf8 to utf16");
	should::is_equal_true(core::utf8_to_utf16("").empty(), "empty utf8 to utf16");
}

static void should_utf8_to_utf16_multibyte()
{
	// Em-dash U+2014 is encoded as E2 80 94 in UTF-8
	const std::string utf8_emdash = "\xE2\x80\x94";
	const auto result = core::utf8_to_utf16(utf8_emdash);
	should::is_equal(1, static_cast<int>(result.size()), "em-dash length");
	should::is_equal(0x2014, result[0], "em-dash codepoint");
}

static void should_utf16_to_utf8_roundtrip()
{
	// Em-dash U+2014 round-trip through UTF-16 -> UTF-8 -> UTF-16
	const std::wstring emdash(1, 0x2014);
	const auto utf8 = core::utf16_to_utf8(emdash);
	should::is_equal(3, static_cast<int>(utf8.size()), "em-dash UTF-8 byte count");
	should::is_equal(0xE2, static_cast<uint8_t>(utf8[0]), "em-dash byte 0");
	should::is_equal(0x80, static_cast<uint8_t>(utf8[1]), "em-dash byte 1");
	should::is_equal(0x94, static_cast<uint8_t>(utf8[2]), "em-dash byte 2");

	const auto back = core::utf8_to_utf16(utf8);
	should::is_equal_true(emdash == back, "em-dash round-trip");
}

static void should_utf8_to_utf16_mixed()
{
	// Mixed ASCII and multi-byte: "key — value"
	// U+2014 em-dash = E2 80 94 in UTF-8
	const std::string utf8 = "key \xE2\x80\x94 value";
	const auto result = core::utf8_to_utf16(utf8);
	// Should be: 'k','e','y',' ', U+2014, ' ','v','a','l','u','e'
	should::is_equal(11, static_cast<int>(result.size()), "mixed UTF-8 length");
	should::is_equal(L'k', result[0], "mixed char 0");
	should::is_equal(0x2014, result[4], "mixed em-dash");
	should::is_equal(L'v', result[6], "mixed char after em-dash");
}

static void should_utf8_to_utf16_various_symbols()
{
	// Euro sign U+20AC = E2 82 AC
	should::is_equal(0x20AC, core::utf8_to_utf16("\xE2\x82\xAC")[0], "euro sign");

	// Copyright U+00A9 = C2 A9
	should::is_equal(0x00A9, core::utf8_to_utf16("\xC2\xA9")[0], "copyright sign");

	// Japanese Hiragana 'A' U+3042 = E3 81 82
	{
		const std::string hiragana_utf8 = "\xE3\x81\x82";
		should::is_equal(0x3042, core::utf8_to_utf16(hiragana_utf8)[0], "hiragana A");
	}
}

// ── line ending detection tests ────────────────────────────────────────────────

static void check_line_ending(const uint8_t* data, const size_t size, line_endings expected, const std::string_view msg)
{
	const auto le = detect_line_endings(data, static_cast<int>(size));
	should::is_equal(static_cast<int>(expected), static_cast<int>(le), msg);
}

static void should_detect_crlf_line_endings()
{
	constexpr uint8_t data[] = {'H', 'e', 'l', 'l', 'o', 0x0D, 0x0A, 'W', 'o', 'r', 'l', 'd'};
	check_line_ending(data, sizeof(data), line_endings::crlf_style_dos, "CRLF detection");
}

static void should_detect_lf_line_endings()
{
	constexpr uint8_t data[] = {'H', 'e', 'l', 'l', 'o', 0x0A, 'W', 'o', 'r', 'l', 'd'};
	check_line_ending(data, sizeof(data), line_endings::crlf_style_unix, "LF detection");
}

static void should_detect_lfcr_line_endings()
{
	constexpr uint8_t data[] = {'H', 'e', 'l', 'l', 'o', 0x0A, 0x0D, 'W', 'o', 'r', 'l', 'd'};
	check_line_ending(data, sizeof(data), line_endings::crlf_style_unix, "LFCR detection");
}

static int test_md_parse(const char* text, const std::span<text_block> blocks)
{
	int count = 0;
	const document_line line(std::string_view{text});
	const auto highlighter = select_highlighter(doc_type::markdown, {});
	std::string line_view;
	line.render(line_view);
	highlighter(0, line_view, blocks, count);
	return count;
}

static void should_md_highlight_heading()
{
	text_block blocks[64];

	const auto h1_count = test_md_parse("# Hello", blocks);
	should::is_equal(2, h1_count, "md h1 block count");
	should::is_equal(0, blocks[0].pos, "md h1 marker pos");
	should::is_equal(2, blocks[1].pos, "md h1 content pos");

	const auto h2_count = test_md_parse("## World", blocks);
	should::is_equal(2, h2_count, "md h2 block count");
	should::is_equal(0, blocks[0].pos, "md h2 marker pos");
	should::is_equal(3, blocks[1].pos, "md h2 content pos");
}

static void should_md_highlight_bold()
{
	text_block blocks[64];
	const auto count = test_md_parse("some **bold** text", blocks);
	should::is_equal_true(count >= 3, "md bold block count");
}

static void should_md_highlight_italic()
{
	text_block blocks[64];
	const auto count = test_md_parse("some *italic* text", blocks);
	should::is_equal_true(count >= 3, "md italic block count");
}

static void should_md_highlight_link()
{
	text_block blocks[64];
	const auto count = test_md_parse("click [here](http://example.com) now", blocks);
	should::is_equal_true(count >= 5, "md link block count");
}

static void should_md_highlight_list()
{
	text_block blocks[64];
	const auto count = test_md_parse("- list item", blocks);
	should::is_equal_true(count >= 2, "md list block count");
	should::is_equal(0, blocks[0].pos, "md list bullet pos");
}

// ── Code highlighting ──────────────────────────────────────────────────────────────────

struct highlight_result
{
	text_block blocks[256];
	int count = 0;
	uint32_t cookie = 0;

	[[nodiscard]] style style_at(const int char_pos) const
	{
		auto result = style::normal_text;
		for (int i = 0; i < count && blocks[i].pos <= char_pos; i++) result = blocks[i].style;
		return result;
	}
};

static highlight_result run_highlighter(const core::file_path& path, const std::string_view text,
                                        const uint32_t cookie_in = 0)
{
	highlight_result result;
	const auto highlighter = select_highlighter(doc_type::text, path);
	result.cookie = highlighter(cookie_in, text, result.blocks, result.count);
	return result;
}

static void should_highlight_cpp()
{
	const auto path = test_file_path("a.cpp");

	const auto keyword = run_highlighter(path, "int x = 42;");
	should::is_equal(static_cast<int>(style::code_keyword), static_cast<int>(keyword.style_at(0)), "cpp keyword");
	should::is_equal(static_cast<int>(style::code_number), static_cast<int>(keyword.style_at(8)), "cpp number");

	const auto comment = run_highlighter(path, "x = 1; // trailing");
	should::is_equal(static_cast<int>(style::code_comment), static_cast<int>(comment.style_at(8)), "cpp line comment");

	const auto str = run_highlighter(path, "auto s = \"text\";");
	should::is_equal(static_cast<int>(style::code_string), static_cast<int>(str.style_at(10)), "cpp string");

	const auto prep = run_highlighter(path, "#include <vector>");
	should::is_equal(static_cast<int>(style::code_preprocessor), static_cast<int>(prep.style_at(1)),
	                 "cpp preprocessor");

	// A block comment carries into the next line through the cookie
	const auto opened = run_highlighter(path, "/* start");
	should::is_equal_true(opened.cookie != 0, "cpp block comment opens");
	const auto carried = run_highlighter(path, "still comment", opened.cookie);
	should::is_equal(static_cast<int>(style::code_comment), static_cast<int>(carried.style_at(0)),
	                 "cpp block comment carries");
	const auto closed = run_highlighter(path, "end */", opened.cookie);
	should::is_equal(0, static_cast<int>(closed.cookie), "cpp block comment closes");

	// An escaped quote does not end the string
	const auto escaped = run_highlighter(path, "\"a\\\"b\" + c");
	should::is_equal(static_cast<int>(style::code_string), static_cast<int>(escaped.style_at(4)),
	                 "cpp escaped quote stays in string");
}

static void should_highlight_rust()
{
	const auto path = test_file_path("a.rs");

	const auto keyword = run_highlighter(path, "fn main() {}");
	should::is_equal(static_cast<int>(style::code_keyword), static_cast<int>(keyword.style_at(0)), "rust keyword");

	const auto comment = run_highlighter(path, "let x = 1; // note");
	should::is_equal(static_cast<int>(style::code_comment), static_cast<int>(comment.style_at(12)),
	                 "rust line comment");

	// Rust has no preprocessor: an attribute is not a directive
	const auto attribute = run_highlighter(path, "#[derive(Debug)]");
	should::is_equal(0, static_cast<int>(attribute.cookie), "rust attribute is not preprocessor");
	should::is_equal(false, attribute.style_at(1) == style::code_preprocessor,
	                 "rust attribute not coloured as preprocessor");

	const auto opened = run_highlighter(path, "/* start");
	should::is_equal_true(opened.cookie != 0, "rust block comment opens");
}

static void should_highlight_python()
{
	const auto path = test_file_path("a.py");

	const auto keyword = run_highlighter(path, "def main():");
	should::is_equal(static_cast<int>(style::code_keyword), static_cast<int>(keyword.style_at(0)), "python keyword");

	const auto comment = run_highlighter(path, "x = 1  # note");
	should::is_equal(static_cast<int>(style::code_comment), static_cast<int>(comment.style_at(7)), "python comment");

	// '#' is a comment, not a C-style preprocessor directive
	const auto hash_first = run_highlighter(path, "# whole line");
	should::is_equal(static_cast<int>(style::code_comment), static_cast<int>(hash_first.style_at(0)),
	                 "python leading hash is a comment");

	// A slash pair is division, not a comment
	const auto div = run_highlighter(path, "y = a // b");
	should::is_equal(false, div.style_at(7) == style::code_comment, "python floor division is not a comment");

	const auto str = run_highlighter(path, "s = 'text'");
	should::is_equal(static_cast<int>(style::code_string), static_cast<int>(str.style_at(5)), "python string");
}

static void should_highlight_powershell()
{
	const auto path = test_file_path("a.ps1");

	const auto keyword = run_highlighter(path, "function Get-Thing {}");
	should::is_equal(static_cast<int>(style::code_keyword), static_cast<int>(keyword.style_at(0)), "ps1 keyword");

	// PowerShell keywords are case-insensitive
	const auto upper = run_highlighter(path, "FUNCTION Get-Thing {}");
	should::is_equal(static_cast<int>(style::code_keyword), static_cast<int>(upper.style_at(0)),
	                 "ps1 keyword is case insensitive");
	const auto loop = run_highlighter(path, "FOREACH ($x in $y) {}");
	should::is_equal(static_cast<int>(style::code_control), static_cast<int>(loop.style_at(0)),
	                 "ps1 control flow is set apart, whatever its case");

	const auto comment = run_highlighter(path, "$x = 1 # note");
	should::is_equal(static_cast<int>(style::code_comment), static_cast<int>(comment.style_at(7)), "ps1 comment");

	// Backtick is the escape character, so a backslash does not escape a quote
	const auto backslash = run_highlighter(path, "\"a\\\" + $b");
	should::is_equal(false, backslash.style_at(8) == style::code_string, "ps1 backslash does not escape a quote");

	const auto opened = run_highlighter(path, "<# start");
	should::is_equal_true(opened.cookie != 0, "ps1 block comment opens");
	const auto closed = run_highlighter(path, "end #>", opened.cookie);
	should::is_equal(0, static_cast<int>(closed.cookie), "ps1 block comment closes");
}

static void should_highlight_plain_text()
{
	const auto result = run_highlighter(test_file_path("a.txt"), "value 42 here");
	should::is_equal(static_cast<int>(style::code_number), static_cast<int>(result.style_at(6)), "plain text number");
	should::is_equal(0, static_cast<int>(result.cookie), "plain text has no cookie");
}

// A word scan must never stop between the bytes of one codepoint, or the spell
// checker sees fragments and flags correctly spelled words
static void should_treat_utf8_bytes_as_word_bytes()
{
	constexpr std::string_view cafe = "caf\xC3\xA9 au lait";

	int end = 0;
	while (end < static_cast<int>(cafe.size()) && is_spell_word_byte(cafe[end])) end++;

	should::is_equal(5, end, "accented word scanned whole");
	should::is_equal(false, is_spell_word_byte(' '), "space is not a word byte");
	should::is_equal_true(is_spell_word_byte('a'), "letter is a word byte");
}

static void should_find_text_ignoring_case_for_non_ascii()
{
	// A hex escape swallows following hex digits, so the literals are split at each boundary
	constexpr std::string_view ecole_upper = "\xC3\x89"
											 "COLE";
	constexpr std::string_view ecole_lower = "\xC3\xA9"
											 "cole";

	should::is_equal(static_cast<size_t>(0), find_in_text(ecole_upper, ecole_lower), "accented match folds case");
	should::is_equal(static_cast<size_t>(4), find_in_text("the caf\xC3\x89 here", "caf\xC3\xA9"),
	                 "accented match at offset");
	should::is_equal(std::string_view::npos, find_in_text("caf\xC3\xA9", "caf\xC3\xA8"),
	                 "different accent does not match");
	should::is_equal(std::string_view::npos, find_in_text(ecole_upper, ecole_lower, true),
	                 "case sensitive rejects the fold");

	// A multi-byte character must not be matched from inside its own bytes
	should::is_equal(static_cast<size_t>(0), find_in_text("\xC3\xA9\xC3\xA9", "\xC3\xA9"),
	                 "match starts on a codepoint boundary");

	should::is_equal(static_cast<size_t>(6), find_in_text("plain ASCII text", "ascii"), "ascii path still folds case");
}

static void should_apply_gitignore_rules()
{
	gitignore_rules rules;
	rules.add_file("# comment\n\nbin/\n*.obj\n/root-only.txt\ndocs/*.tmp\n!keep.obj\n", {});

	should::is_equal_true(rules.is_ignored("bin", true), "directory rule ignores the folder");
	should::is_equal(false, rules.is_ignored("bin", false), "directory rule spares a file");
	should::is_equal_true(rules.is_ignored("src/deep/bin", true), "directory rule applies at any depth");

	should::is_equal_true(rules.is_ignored("a.obj", false), "extension rule");
	should::is_equal_true(rules.is_ignored("src/a.obj", false), "extension rule at depth");
	should::is_equal(false, rules.is_ignored("keep.obj", false), "negation re-includes");

	should::is_equal_true(rules.is_ignored("root-only.txt", false), "anchored rule at the root");
	should::is_equal(false, rules.is_ignored("src/root-only.txt", false), "anchored rule not at depth");

	should::is_equal_true(rules.is_ignored("docs/notes.tmp", false), "path rule matches");
	should::is_equal(false, rules.is_ignored("docs/sub/notes.tmp", false), "'*' does not cross a slash");

	should::is_equal(false, rules.is_ignored("src/main.cpp", false), "unmatched file is kept");
}

static void should_apply_nested_gitignore_relative_to_its_folder()
{
	gitignore_rules rules;
	rules.add_file("/local.txt\n", "src");

	should::is_equal_true(rules.is_ignored("src/local.txt", false), "anchored to its own folder");
	should::is_equal(false, rules.is_ignored("local.txt", false), "does not apply above its folder");
	should::is_equal(false, rules.is_ignored("other/local.txt", false), "does not apply to a sibling");
}

static void should_match_gitignore_double_star()
{
	gitignore_rules rules;
	rules.add_file("**/build\nlogs/**\n", {});

	should::is_equal_true(rules.is_ignored("build", true), "'**/' matches at the root");
	should::is_equal_true(rules.is_ignored("a/b/build", true), "'**/' matches at depth");
	should::is_equal_true(rules.is_ignored("logs/a/b.txt", false), "trailing '**' matches everything below");
}

// ── app_state tests ────────────────────────────────────────────────────────────────────

// Holds the work it is handed until pump() runs it, as the message loop would, so a test sees production's order rather
// than each piece run at once, as platform::executor::immediate() runs it
struct deferred_executor
{
	std::vector<core::move_only_function<void()>> background;
	std::vector<core::move_only_function<void()>> foreground;

	platform::executor executor()
	{
		const auto holds = [](std::vector<core::move_only_function<void()>>& held)
		{
			return [&held](core::move_only_function<void()> task)
			{
				if (!task) return false;
				held.push_back(std::move(task));
				return true;
			};
		};
		return {holds(background), holds(foreground)};
	}

	void pump()
	{
		for (int round = 0; round < 32 && !(background.empty() && foreground.empty()); round++)
		{
			for (auto& task : std::exchange(background, {})) task();
			for (auto& task : std::exchange(foreground, {})) task();
		}
	}
};

// Refuses every launch, so a test never starts git
static platform::child_process_ptr refuse_spawn(const core::file_path&, std::span<const std::string>,
                                                const core::file_path&, const platform::child_process_callbacks&,
                                                std::span<const std::string>)
{
	return nullptr;
}

static std::unique_ptr<app_state> create_test_app()
{
	auto state = std::make_unique<app_state>(platform::executor::immediate());
	state->spawn_git = refuse_spawn;
	// No test opens a console, reads a baseline through git or asks a registry
	state->open_terminal = [](const core::folder_path&, std::string_view, std::string_view)
	{
		return false;
	};
	state->open_object_reader = [](const core::file_path&, const core::file_path&)
	{
		return trends::object_reader{};
	};
	state->check_dependency_online = [](deps::ecosystem, std::string_view)
	{
		deps::verdict v;
		v.error = "not asked in a test";
		return v;
	};
	return state;
}

// Recycling these left two Recycle Bin entries per test on every run, so they are deleted outright,
// and only a folder this made can be: a wrong path then removes nothing. Each is made in the run's own folder, which
// the run removes, so a test that fails before removing its root leaves nothing behind.
static platform::test::temp_files test_temps;
static std::vector<std::string> s_test_roots;

static core::file_path create_temp_test_root()
{
	const auto temp_path = platform::temp_file(".ddt", test_temps.folder());
	platform::create_folder(core::folder_path{temp_path.str()});
	s_test_roots.emplace_back(temp_path.str());
	return temp_path;
}

static void remove_test_root(const core::file_path& root)
{
	if (std::ranges::find(s_test_roots, root.str()) == s_test_roots.end()) return;

	std::error_code ec;
	std::filesystem::remove_all(platform::to_stream_path(root), ec);
}

static void write_test_text_file(const core::file_path& path, const std::string_view text)
{
	const auto handle = platform::open_file(path, platform::file_open_mode::create);
	should::is_equal_true(handle != nullptr, "test file opened for write");
	const auto written = handle->write(reinterpret_cast<const uint8_t*>(text.data()),
	                                   static_cast<uint32_t>(text.size()));
	should::is_equal_true(written == text.size(), "test file written");
}

static std::string read_test_text_file(const core::file_path& path)
{
	const auto handle = platform::open_file(path, platform::file_open_mode::read);
	should::is_equal_true(handle != nullptr, "test file opened for read");
	if (!handle) return {};
	std::vector<uint8_t> data(handle->size());
	uint32_t total = 0;
	while (total < data.size())
	{
		const auto read = handle->read(data.data() + total, static_cast<uint32_t>(data.size() - total));
		if (read == 0) break;
		total += static_cast<uint32_t>(read);
	}
	return std::string(reinterpret_cast<const char*>(data.data()), total);
}

static index_item_ptr find_test_item(const index_item_ptr& item, const core::file_path& path)
{
	if (!item) return nullptr;
	if (item->path == path) return item;

	for (const auto& child : item->children)
	{
		if (auto found = find_test_item(child, path)) return found;
	}

	return nullptr;
}

static void should_app_state_new_doc_is_markdown()
{
	const auto state = create_test_app();
	const auto root = std::make_shared<index_item>(rooted_test_folder("folder"), "folder", true);
	state->set_root(root);

	const auto result = state->create_new_file(core::folder_path{state->save_folder().str()}.combine_file_ext("new",
	                                                                                                          "md"),
	                                           "");

	should::is_equal_true(result.created, "new doc created");
	should::is_equal_true(is_markdown_path(state->active_item()->path), "new doc is markdown");
	should::is_equal_true(state->active_item()->path.is_save_valid(), "new doc has save path");
	should::is_equal(static_cast<int>(view_mode::edit_text_files), static_cast<int>(state->get_mode()),
	                 "new empty doc mode is edit");
}

static void should_app_state_is_markdown_path()
{
	should::is_equal_true(is_markdown_path(test_file_path("readme.md")));
	should::is_equal_true(is_markdown_path(test_file_path("DOC.MARKDOWN")));
	should::is_equal(false, is_markdown_path(test_file_path("code.cpp")));
	should::is_equal(false, is_markdown_path(test_file_path("noext")));
}

static void should_cap_search_results()
{
	// First file alone produces more matches than the cap; the second file must
	// not push the total above max_search_results.
	std::string many_lines;
	for (int i = 0; i < max_search_results + 50; i++) many_lines += "x\n";

	std::vector<app_state::search_input> inputs;
	inputs.push_back({core::file_path{"c:\\folder\\a.txt"}, std::make_shared<document>(null_ev, many_lines), {}});
	inputs.push_back({core::file_path{"c:\\folder\\b.txt"}, std::make_shared<document>(null_ev, "x\nx\nx"), {}});

	const auto results = app_state::perform_search(inputs, "x");

	int total = 0;
	for (const auto& entry : results) total += static_cast<int>(entry.second.size());

	should::is_equal(max_search_results, total, "search results capped");
}

// The header shows the number of matches, which must not change when a group is collapsed
static void should_count_search_results_when_group_collapsed()
{
	const auto state = create_test_app();
	const auto root = std::make_shared<index_item>(core::file_path{"c:\\folder"}, "folder", true);
	const auto file = std::make_shared<index_item>(core::file_path{"c:\\folder\\a.txt"}, "a.txt", false);
	file->search_results = {
		{"one", 0, 0, 0, 3},
		{"two", 1, 0, 0, 3},
		{"three", 2, 0, 0, 3},
	};
	root->children.push_back(file);
	state->set_root(root);

	auto& view = *state->_search_view;
	view.populate();
	should::is_equal(3, view.result_count(), "matches counted while expanded");

	view._key_to_item[view.make_key(file)]->expanded = false;
	view.populate();
	should::is_equal(3, view.result_count(), "matches still counted while collapsed");
}

// A longer query is answered from the previous hits, so files that already failed are not reread
static void should_narrow_search_to_previous_matches()
{
	const auto state = create_test_app();
	const auto root = std::make_shared<index_item>(core::file_path{"c:\\folder"}, "folder", true);

	const auto hit = std::make_shared<index_item>(core::file_path{"c:\\folder\\hit.txt"}, "hit.txt", false,
	                                              std::make_shared<document>(null_ev, "alpha beta", true));
	const auto miss = std::make_shared<index_item>(core::file_path{"c:\\folder\\miss.txt"}, "miss.txt", false,
	                                               std::make_shared<document>(null_ev, "nothing here", true));
	root->children.push_back(hit);
	root->children.push_back(miss);
	state->set_root(root);

	state->execute_search("alp");
	should::is_equal(1, static_cast<int>(hit->search_results.size()), "prefix matched the one file");
	should::is_equal(0, static_cast<int>(miss->search_results.size()), "prefix missed the other");

	state->execute_search("alpha");
	should::is_equal(1, static_cast<int>(hit->search_results.size()), "narrowed search still matches");
	should::is_equal(0, static_cast<int>(miss->search_results.size()), "narrowed search clears the rest");

	// Backspacing widens the query again, so the full folder must be rescanned
	state->execute_search("nothing");
	should::is_equal(0, static_cast<int>(hit->search_results.size()), "widened search rescans");
	should::is_equal(1, static_cast<int>(miss->search_results.size()), "widened search finds the other file");
}

// Writing a truncated document back would replace the file with only the part that was read
static void should_refuse_to_save_truncated_document()
{
	const auto root = create_temp_test_root();
	const auto path = core::folder_path{root.str()}.combine_file("big.txt");
	write_test_text_file(path, "original contents");

	const auto d = std::make_shared<document>(null_ev, "partial");
	loaded_file_data data;
	data.lines.emplace_back(std::string_view{"partial"});
	data.truncated = true;
	data.disk_modified_time = 1; // apply_loaded_data ignores data that never came from disk
	d->apply_loaded_data(path, std::move(data));

	should::is_equal_true(d->is_truncated(), "document reports truncation");
	should::is_equal(false, d->save_to_file(path), "save refused");
	should::is_equal("original contents", read_test_text_file(path), "file left untouched");

	remove_test_root(root);
}

static void should_evict_unused_documents()
{
	const auto state = create_test_app();
	const auto disk_root = create_temp_test_root();
	const auto root = std::make_shared<index_item>(disk_root, std::string(disk_root.name().sv()), true);
	state->set_root(root);

	constexpr int file_count = 30;

	for (int i = 0; i < file_count; i++)
	{
		const auto path = core::folder_path{disk_root.str()}.combine_file(std::format("f{}.txt", i));
		write_test_text_file(path, "contents");

		auto item = std::make_shared<index_item>(path, std::string(path.name().sv()), false,
		                                         std::make_shared<document>(null_ev, "contents"));
		root->children.push_back(item);
		state->set_active_item(item);
	}

	// The active document is kept on top of the budget
	should::is_equal(static_cast<int>(app_state::max_resident_documents) + 1,
	                 static_cast<int>(state->resident_document_count()), "resident documents capped");

	should::is_equal_true(root->children.back()->doc != nullptr, "active document kept");
	should::is_equal_true(root->children.front()->doc == nullptr, "least recently used dropped");

	// Unsaved work is never dropped, however old it is
	const auto modified = std::make_shared<index_item>(core::folder_path{disk_root.str()}.combine_file("dirty.txt"),
	                                                   "dirty.txt", false,
	                                                   std::make_shared<document>(null_ev, "edited", true));
	write_test_text_file(modified->path, "contents");
	root->children.push_back(modified);

	for (int i = 0; i < file_count; i++) state->set_active_item(root->children[i]);

	should::is_equal_true(modified->doc != nullptr, "modified document pinned");

	remove_test_root(disk_root);
}

// Dragging text deletes the selection before reinserting it, which shifts any target below
static void should_adjust_drop_target_for_removed_selection()
{
	const text_selection same_line(5, 0, 10, 0);

	should::is_equal(2, doc_view::adjust_for_removal(same_line, text_location(2, 0)).x,
	                 "target before the selection is unchanged");
	should::is_equal(6, doc_view::adjust_for_removal(same_line, text_location(11, 0)).x,
	                 "target after the selection shifts back by its width");
	should::is_equal(0, doc_view::adjust_for_removal(same_line, text_location(11, 0)).y,
	                 "same line stays on the same line");

	const text_selection multi_line(2, 1, 4, 3);

	const auto later_line = doc_view::adjust_for_removal(multi_line, text_location(7, 5));
	should::is_equal(7, later_line.x, "a target on a later line keeps its column");
	should::is_equal(3, later_line.y, "a target on a later line moves up by the line count");

	const auto last_line = doc_view::adjust_for_removal(multi_line, text_location(9, 3));
	should::is_equal(7, last_line.x, "a target on the final selected line is rebased");
	should::is_equal(1, last_line.y, "a target on the final selected line joins the first");

	const auto earlier = doc_view::adjust_for_removal(multi_line, text_location(1, 0));
	should::is_equal(1, earlier.x, "a target above the selection is unchanged");
	should::is_equal(0, earlier.y, "a target above the selection keeps its line");
}

static void should_create_new_file_with_content()
{
	const auto state = create_test_app();
	const auto root = std::make_shared<index_item>(core::file_path{"c:\\folder"}, "folder", true);
	state->set_root(root);

	const auto result = state->create_new_file(core::folder_path{state->save_folder().str()}.combine_file_ext("notes",
	                                                                                                          "md"),
	                                           "# Hello");

	should::is_equal_true(result.created, "new file created");
	should::is_equal("# Hello", state->doc()->str(), "new file content");
	should::is_equal(static_cast<int>(view_mode::edit_text_files), static_cast<int>(state->get_mode()),
	                 "non-empty content mode is edit");
	should::is_equal(1, static_cast<int>(root->children.size()), "file added to root");
}

static void should_create_new_file_added_to_tree()
{
	const auto state = create_test_app();
	const auto root = std::make_shared<index_item>(core::file_path{"c:\\folder"}, "folder", true);
	const auto existing = std::make_shared<index_item>(core::file_path{"c:\\folder\\old.txt"}, "old.txt", false,
	                                                   std::make_shared<document>(null_ev, "old"));
	root->children.push_back(existing);
	state->set_root(root);
	state->set_active_item(existing);

	const auto result = state->create_new_file(core::folder_path{state->save_folder().str()}.combine_file_ext("new",
	                                                                                                          "md"),
	                                           "");

	// New file should be added alongside existing
	should::is_equal_true(result.created, "new file created");
	should::is_equal(2, static_cast<int>(root->children.size()), "two files in root");
	// Active item should be the new file
	should::is_equal_true(state->active_item()->path != existing->path, "active switched to new");
	should::is_equal_true(is_markdown_path(state->active_item()->path), "new file is markdown");
}

static void should_create_new_file_with_unique_name()
{
	const auto state = create_test_app();
	const auto root = std::make_shared<index_item>(core::file_path{"c:\\folder"}, "folder", true);
	root->children.push_back(std::make_shared<index_item>(core::file_path{"c:\\folder\\new.md"}, "new.md", false,
	                                                      std::make_shared<document>(null_ev, "old")));
	state->set_root(root);

	const auto result = state->create_new_file(core::folder_path{state->save_folder().str()}.combine_file_ext("new",
	                                                                                                          "md"),
	                                           "");

	should::is_equal_true(result.created, "unique new file created");
	should::is_equal("new-2.md", result.name, "collision resolved with numbered name");
	should::is_equal("new-2.md", state->active_item()->name, "active item uses resolved name");
	should::is_equal(2, static_cast<int>(root->children.size()), "unique file added to tree");
}

// The mode decides how a document shows: navigating, Markdown and CSV read as they render; editing, as their text; and
// plain text is the code view either way. Escape leaves the mode alone
static void should_show_previews_while_navigating_and_text_while_editing()
{
	const auto state = create_test_app();
	const auto root = std::make_shared<index_item>(core::file_path{"c:\\folder"}, "folder", true);
	const auto add = [&](const std::string_view name, const std::string_view text)
	{
		const auto path = core::folder_path{"c:\\folder"}.combine_file(name);
		const auto d = std::make_shared<document>(null_ev, text);
		d->path(path);
		auto item = std::make_shared<index_item>(path, std::string(name), false, d);
		root->children.push_back(item);
		return item;
	};
	const auto markdown_item = add("notes.md", "# Notes");
	const auto csv_item = add("table.csv", "a,b\n1,2");
	const auto text_item = add("other.txt", "plain text");
	state->set_root(root);
	const auto mode = [&]
	{
		return static_cast<int>(state->get_mode());
	};

	state->set_navigating(true);
	state->set_active_item(markdown_item);
	should::is_equal(static_cast<int>(view_mode::markdown_files), mode(), "navigating, Markdown reads as it renders");
	state->on_escape();
	should::is_equal(static_cast<int>(view_mode::markdown_files), mode(), "Escape leaves the mode alone");

	state->set_navigating(false);
	should::is_equal(static_cast<int>(view_mode::edit_text_files), mode(), "editing shows its text");
	state->set_active_item(csv_item);
	should::is_equal(static_cast<int>(view_mode::edit_text_files), mode(), "and a CSV's text");
	state->set_navigating(true);
	should::is_equal(static_cast<int>(view_mode::csv_files), mode(), "which navigating reads as a table");
	state->set_active_item(text_item);
	should::is_equal(static_cast<int>(view_mode::edit_text_files), mode(), "plain text is the code view either way");
	state->set_active_item(markdown_item);
	should::is_equal(static_cast<int>(view_mode::markdown_files), mode(), "and the mode holds across documents");
}

// A link pressed in a Markdown preview opens what it names: a file beside it, a heading by its anchor, and Back returns
static void should_follow_links_in_a_markdown_preview()
{
	const auto root_path = create_temp_test_root();
	const auto folder = core::folder_path{root_path.str()};
	platform::create_folder(core::folder_path{folder.combine_file("docs").str()});
	const auto readme = folder.combine_file("README.md");
	const auto design = core::folder_path{folder.combine_file("docs").str()}.combine_file("design.md");
	write_test_text_file(readme, "# Read me\n\nSee [the design](docs/design.md#how-it-works-today).\n");
	write_test_text_file(design, "# Design\n\nIntro.\n\n## How it works, today\n\nDetail.\n");

	const auto state = create_test_app();
	const auto root = std::make_shared<index_item>(root_path, std::string(root_path.name().sv()), true);
	state->set_root(root);
	state->set_navigating(true);
	state->load_doc(readme);
	should::is_equal_true(state->active_item()->path == readme && is_markdown(state->get_mode()),
	                      "the README reads as it renders");

	should::is_equal("how-it-works-today", app_state::heading_anchor("How it works, today"),
	                 "a heading's anchor is GitHub's");
	state->follow_markdown_link("docs/design.md#how-it-works-today");
	should::is_equal_true(state->active_item()->path == design, "a link opens the file it names");
	should::is_equal(4, state->doc()->cursor_pos().y, "at the heading its anchor names");

	state->follow_markdown_link("#design");
	should::is_equal(0, state->doc()->cursor_pos().y, "an anchor alone is a heading in the same document");

	state->follow_markdown_link("missing.md");
	should::is_equal_true(state->message_bar_text().contains("was not found"), "a file that is not there says so");

	state->go_back();
	state->go_back();
	should::is_equal_true(state->active_item()->path == readme, "Back returns to the README");
	remove_test_root(root_path);
}

static void should_create_multiple_new_files()
{
	const auto state = create_test_app();
	const auto root = std::make_shared<index_item>(core::file_path{"c:\\folder"}, "folder", true);
	state->set_root(root);

	const auto first = state->create_new_file(core::folder_path{state->save_folder().str()}.combine_file_ext("a", "md"),
	                                          "aaa");
	const auto second = state->create_new_file(core::folder_path{state->save_folder().str()}.combine_file_ext("b",
	                                                                                                          "md"),
	                                           "bbb");

	should::is_equal_true(first.created, "first file created");
	should::is_equal_true(second.created, "second file created");
	should::is_equal(2, static_cast<int>(root->children.size()), "two files created");
	should::is_equal("bbb", state->doc()->str(), "active is second file");
}

static void should_create_new_file_sorted_in_tree()
{
	const auto state = create_test_app();
	const auto root = std::make_shared<index_item>(core::file_path{"c:\\folder"}, "folder", true);
	root->children.push_back(std::make_shared<index_item>(core::file_path{"c:\\folder\\zeta.md"}, "zeta.md", false,
	                                                      std::make_shared<document>(null_ev, "z")));
	root->children.push_back(std::make_shared<index_item>(core::file_path{"c:\\folder\\beta.md"}, "beta.md", false,
	                                                      std::make_shared<document>(null_ev, "b")));
	state->set_root(root);

	const auto result = state->create_new_file(core::folder_path{state->save_folder().str()}.combine_file_ext("alpha",
	                                                                                                          "md"),
	                                           "");

	should::is_equal_true(result.created, "sorted file created");
	should::is_equal("alpha.md", root->children[0]->name, "new file inserted in sorted position");
	should::is_equal("beta.md", root->children[1]->name, "existing file order preserved");
	should::is_equal("zeta.md", root->children[2]->name, "later file remains last");
}

static void should_create_new_folder_with_unique_name()
{
	const auto state = create_test_app();
	const auto root_path = create_temp_test_root();
	const auto existing_path = core::folder_path{root_path.str()}.combine_file("new-folder");
	should::is_equal_true(platform::create_folder(core::folder_path{existing_path.str()}).success(),
	                      "existing folder created");
	state->set_root(app_state::load_index(root_path, {}));

	const auto result = state->create_new_folder(root_path);

	should::is_equal_true(result.created, "new folder created");
	should::is_equal("new-folder-2", result.name, "folder collision resolved with numbered name");
	should::is_equal_true(platform::is_directory(result.path), "resolved folder exists on disk");

	remove_test_root(root_path);
}

static void should_refresh_index_preserve_unsaved_doc_folder()
{
	const auto state = create_test_app();
	const auto root_path = create_temp_test_root();
	const auto notes_path = core::folder_path{root_path.str()}.combine_file("notes");
	should::is_equal_true(platform::create_folder(core::folder_path{notes_path.str()}).success(),
	                      "notes folder created");

	state->set_root(app_state::load_index(root_path, {}));
	const auto created = state->create_new_file(core::folder_path{notes_path.str()}.combine_file_ext("draft", "md"),
	                                            "draft");
	should::is_equal_true(created.created, "draft file created in nested folder");

	state->refresh_index(root_path);

	const auto refreshed_notes = find_test_item(state->root_item(), notes_path);
	const auto refreshed_draft = find_test_item(state->root_item(), created.path);

	should::is_equal_true(refreshed_notes != nullptr, "notes folder still exists after refresh");
	should::is_equal_true(refreshed_draft != nullptr, "draft file preserved after refresh");
	should::is_equal_true(refreshed_draft != state->root_item(), "draft file not promoted to root");
	should::is_equal_true(find_test_item(refreshed_notes, created.path) != nullptr,
	                      "draft file remains under original folder");

	remove_test_root(root_path);
}

static void should_remember_recent_root_folders_most_recent_first()
{
	const auto state = create_test_app();
	state->_recent_root_folders.clear();
	state->_recent_root_documents.clear();

	state->remember_root_folder(core::file_path{"c:\\one"});
	state->remember_root_folder(core::file_path{"c:\\two"});
	state->remember_root_folder(core::file_path{"c:\\one"});

	should::is_equal(2, static_cast<int>(state->recent_root_folders().size()), "deduped list size");
	should::is_equal(spelled("c:\\one"), state->recent_root_folders()[0].str(), "latest folder moved to front");
	should::is_equal(spelled("c:\\two"), state->recent_root_folders()[1].str(), "older folder shifted back");
}

static void should_cap_recent_root_folders_at_eight()
{
	const auto state = create_test_app();
	state->_recent_root_folders.clear();
	state->_recent_root_documents.clear();

	for (int i = 0; i < 10; ++i) state->remember_root_folder(core::file_path{std::format("c:\\folder{}", i)});

	should::is_equal(8, static_cast<int>(state->recent_root_folders().size()), "capped at eight");
	should::is_equal(spelled("c:\\folder9"), state->recent_root_folders()[0].str(), "newest folder kept first");
	should::is_equal(spelled("c:\\folder2"), state->recent_root_folders()[7].str(), "oldest retained folder kept last");
}

// rethinkify.ini is read as the types Rethinkify holds: what an earlier version wrote, every value as text, and what it writes now
static void should_read_the_settings_it_wrote()
{
	const auto root = create_temp_test_root();
	const auto store = platform::create_ini_file_settings(core::folder_path{root.str()});
	// As earlier versions wrote them before its settings were typed: a ratio with six decimals, a flag as 1 or 0
	store->write("Font", "TextSize", "30");
	store->write("Font", "ListSize", "100");
	store->write("Splitter", "PanelRatio", "0.300000");
	store->write("View", "WordWrap", "0");
	store->write("View", "SpellCheck", "1");
	store->write("Review", "CheckDependenciesOnline", "1");
	store->write("Projects", "Count", "1");
	store->write("Projects", "Folder1", R"(C:\work\demo)");
	store->write("Projects", "Run1", "cargo run --release");

	const auto state = create_test_app();
	should::is_equal_true(state->load_settings(store), "the store it is given is read");
	should::is_equal(30, state->_styles.text_font_height, "a size");
	should::is_equal(72, state->_styles.list_font_height, "kept within its range");
	should::is_equal_true(state->_panel_splitter._ratio == 0.3, "a ratio");
	should::is_equal_true(state->_check_dependencies_online, "a flag set");
	should::is_equal_true(state->_send_crash_reports, "crash reports sent until the user turns them off");
	should::is_equal(false, state->word_wrap(), "and one cleared");
	should::is_equal_true(state->_spell_check_mode == spell_check_mode::enabled, "the spell check mode");
	const auto run = state->_run_overrides.find(R"(C:\work\demo)");
	should::is_equal_true(run != state->_run_overrides.end() && run->second == "cargo run --release",
	                      "a project's own run command");

	state->_panel_splitter._ratio = 0.25;
	state->_review_splitter._ratio = 0.4;
	state->_check_dependencies_online = false;
	state->_send_crash_reports = false;
	state->_run_overrides[R"(C:\work\demo)"] = "cargo run";
	state->save_config();
	const auto next = create_test_app();
	(void)next->load_settings(store);
	should::is_equal(30, next->_styles.text_font_height, "what it writes reads back: a size");
	should::is_equal_true(next->_panel_splitter._ratio == 0.25, "a ratio");
	should::is_equal_true(next->_review_splitter._ratio == 0.4, "the Review queue's own");
	should::is_equal(false, next->_check_dependencies_online, "a flag");
	should::is_equal(false, next->_send_crash_reports, "the choice not to send crash reports");
	should::is_equal(false, next->word_wrap(), "another");
	const auto next_run = next->_run_overrides.find(R"(C:\work\demo)");
	should::is_equal_true(next_run != next->_run_overrides.end() && next_run->second == "cargo run",
	                      "and the run command round-trips");

	remove_test_root(root);
}

static void should_say_what_a_crash_report_tells_of_the_run()
{
	const auto state = create_test_app();
	const auto text = state->crash_report_text();
	const auto run = platform::read_crashed_run(text);
	should::is_equal(std::string(RETHINKIFY_VERSION), run.release, "a report names the release that crashed");
	should::is_equal_true(run.build.empty() && run.reports, "and that a run of the user's sends reports");
	should::is_equal_true(text.size() < platform::max_crash_report_text, "in the room a report has for it");

	(void)state->parse_command_line("/test");
	should::is_equal(false, platform::read_crashed_run(state->crash_report_text()).reports,
	                 "a self-test reports nothing, its crashes being the developer's to see");
	(void)state->parse_command_line("-mcp");
	should::is_equal(false, state->reports_crashes(), "nor does an agent's session that may not reach the network");
	(void)state->parse_command_line("-mcp -mcp-allow:network");
	should::is_equal_true(state->reports_crashes(), "while one that may reports as any run does");
}

static void should_select_word_containing_non_ascii()
{
	// "café latte" — é is two bytes, so a byte-wise scan would stop inside it
	const auto d = std::make_shared<document>(null_ev, "caf\xC3\xA9 latte");

	const auto sel = d->word_selection(text_location(1, 0), false);
	should::is_equal(0, sel.start.x, "word starts at line start");
	should::is_equal(5, sel.end.x, "word ends after the two-byte codepoint");

	d->move_to(text_location(0, 0), false);
	d->move_word_right(false);
	should::is_equal(6, d->cursor_pos().x, "word right lands past the trailing space");

	d->move_word_left(false);
	should::is_equal(0, d->cursor_pos().x, "word left returns to the start of the word");
}

static void should_insert_non_ascii_codepoint_as_utf8()
{
	const auto d = std::make_shared<document>(null_ev, "");

	{
		undo_group ug(d);
		d->insert_text(ug, text_location(0, 0),
		               ([]
		{
			std::string value;
			core::char32_to_utf8(std::back_inserter(value), U'\u00e9');
			return value;
		})());
	}

	should::is_equal("\xC3\xA9", d->str(), "codepoint stored as UTF-8");

	{
		undo_group ug(d);
		d->insert_text(ug, text_location(2, 0),
		               ([]
		{
			std::string value;
			core::char32_to_utf8(std::back_inserter(value), U'\U0001F600');
			return value;
		})());
	}

	should::is_equal("\xC3\xA9\xF0\x9F\x98\x80", d->str(), "supplementary codepoint stored as UTF-8");

	d->edit_undo();
	should::is_equal("\xC3\xA9", d->str(), "undo removes the whole codepoint");
}

static void should_keep_max_line_length_after_editing_a_short_line()
{
	const std::string long_line(50, 'x');
	const auto d = std::make_shared<document>(null_ev, "ab\n" + long_line);

	{
		undo_group ug(d);
		d->insert_text(ug, text_location(2, 0), "c"); // edit the short first line
	}

	should::is_equal(50, d->max_line_length(), "longest line still drives the max");
}

static void should_block_edits_to_read_only_document()
{
	const auto state = create_test_app();
	const auto root = std::make_shared<index_item>(core::file_path{"c:\\folder"}, "folder", true);
	state->set_root(root);
	state->create_new_file(core::folder_path{state->save_folder().str()}.combine_file_ext("data", "txt"), "b\na\nb\n");

	should::is_equal_true(state->can_edit_document(), "writable document allows editing commands");

	state->doc()->read_only(true);
	should::is_equal_true(!state->can_edit_document(), "read-only document blocks editing commands");

	const auto before = state->doc()->str();
	state->doc()->sort_remove_duplicates();
	should::is_equal(before, state->doc()->str(), "sort leaves a read-only document unchanged");
}

static void should_restore_recent_root_folders_in_saved_order()
{
	const auto state = create_test_app();
	state->_recent_root_folders.clear();
	state->_recent_root_documents.clear();

	const app_state::recent_root_entry entries[] = {
		{core::file_path{"c:\\newest"}, core::file_path{"c:\\newest\\a.md"}},
		{core::file_path{"c:\\middle"}, core::file_path{"c:\\middle\\b.md"}},
		{core::file_path{"c:\\oldest"}, core::file_path{"c:\\oldest\\c.md"}},
	};

	state->restore_recent_root_folders(entries);

	should::is_equal(3, static_cast<int>(state->recent_root_folders().size()), "all entries restored");
	should::is_equal(spelled("c:\\newest"), state->recent_root_folders()[0].str(), "most recent stays first");
	should::is_equal(spelled("c:\\middle"), state->recent_root_folders()[1].str(), "middle entry keeps position");
	should::is_equal(spelled("c:\\oldest"), state->recent_root_folders()[2].str(), "oldest stays last");
	should::is_equal(spelled("c:\\newest\\a.md"), state->recent_root_document(core::file_path{"c:\\newest"}).str(),
	                 "document restored alongside its folder");
}

static void should_restore_last_open_file_when_switching_recent_root_folder()
{
	const auto state = create_test_app();
	state->_recent_root_folders.clear();
	state->_recent_root_documents.clear();

	const auto first_root = create_temp_test_root();
	const auto second_root = create_temp_test_root();
	const auto first_file = core::folder_path{first_root.str()}.combine_file_ext("alpha", "md");
	const auto second_file = core::folder_path{second_root.str()}.combine_file_ext("beta", "md");

	write_test_text_file(first_file, "alpha");
	write_test_text_file(second_file, "beta");

	state->refresh_index(first_root);
	state->load_doc(first_file);
	state->refresh_index(second_root);
	state->load_doc(second_file);

	const auto menu = state->build_recent_menu();
	should::is_equal_true(!menu.empty() && menu[0] && menu[0]->text.ends_with(first_root.str()),
	                      "Open Recent offers the folder before, and not the one open");
	menu[0]->invoke();

	should::is_equal(first_root.str(), state->root_item()->path.str(), "recent folder switch restored root");
	should::is_equal(first_file.str(), state->active_item()->path.str(),
	                 "recent folder switch restored last open file");
	should::is_equal_true(find_test_item(state->root_item(), second_file) == nullptr,
	                      "recent folder switch does not carry old root file into new tree");

	remove_test_root(first_root);
	remove_test_root(second_root);
}

static void should_say_a_recent_root_folder_is_out_of_reach()
{
	const auto state = create_test_app();
	const auto root = create_temp_test_root();
	write_test_text_file(core::folder_path{root.str()}.combine_file_ext("alpha", "md"), "alpha");
	state->refresh_index(root);

	const auto gone = create_temp_test_root();
	remove_test_root(gone);
	std::vector<app_state::recent_root_entry> entries = {{gone, {}}};
#ifdef _WIN32
	// A path with no drive, as a Linux run of the same build remembers one: no folder here
	entries.push_back({core::file_path{"\\tmp\\tmp.rethinkify-gone"}, {}});
#endif
	state->restore_recent_root_folders(entries);
	const auto remembered = state->recent_root_folders().size();

	const auto menu = state->recent_folder_items(app_state::max_recent_root_folders);
	should::is_equal(entries.size(), menu.size(), "the folders out of reach are offered");
	for (const auto& item : menu)
	{
		state->_message_bar_text.clear();
		item->invoke();
		should::is_equal_true(state->message_bar_text().contains("is not a folder"),
		                      "choosing one says it is no folder");
		should::is_equal(root.str(), state->root_item()->path.str(), "and the folder open stays");
	}
	should::is_equal(remembered, state->recent_root_folders().size(), "and each keeps its place in the list");

	remove_test_root(root);
}

static void should_select_search_match_after_deferred_load()
{
	const auto root = create_temp_test_root();
	const auto file = core::folder_path{root.str()}.combine_file_ext("match", "txt");
	write_test_text_file(file, "alpha\r\nbeta needle gamma\r\n");

	deferred_executor deferred;
	const auto state = std::make_unique<app_state>(deferred.executor());
	state->refresh_index(root);
	deferred.pump();

	const auto item = find_test_item(state->root_item(), file);
	should::is_equal_true(item != nullptr, "indexed file found");

	// "needle" begins at byte 5 of line 1 and the document has not been read yet
	state->open_path_and_select(item, 1, 5, 6);
	should::is_equal_true(state->active_item()->doc->size() == 1, "document not yet loaded");

	deferred.pump();

	const auto sel = state->active_item()->doc->selection();
	should::is_equal(1, sel.start.y, "match line selected after load");
	should::is_equal(5, sel.start.x, "match start selected after load");
	should::is_equal(11, sel.end.x, "match end selected after load");

	remove_test_root(root);
}

static void should_scroll_to_search_match_after_deferred_load()
{
	const auto root = create_temp_test_root();
	const auto file = core::folder_path{root.str()}.combine_file_ext("scroll", "txt");

	std::string text;
	for (int i = 0; i < 200; i++) text += std::format("line {}\r\n", i);
	text += "beta needle gamma\r\n";
	write_test_text_file(file, text);

	deferred_executor deferred;
	const auto state = std::make_unique<app_state>(deferred.executor());
	state->refresh_index(root);
	deferred.pump();

	const auto item = find_test_item(state->root_item(), file);
	should::is_equal_true(item != nullptr, "indexed file found");

	state->open_path_and_select(item, 200, 5, 6);
	deferred.pump();

	// The view metrics still described the placeholder document, so the scroll clamped to zero
	should::is_equal_true(state->_doc_view->scroll_offset().y > 0, "view scrolled to the match");

	remove_test_root(root);
}

static void should_doc_is_json()
{
	const auto d1 = std::make_shared<document>(null_ev, "{\"key\":\"value\"}");
	should::is_equal_true(d1->is_json());

	const auto d2 = std::make_shared<document>(null_ev, "hello world");
	should::is_equal(false, d2->is_json());

	const auto d3 = std::make_shared<document>(null_ev, "  \t{}");
	should::is_equal_true(d3->is_json());
}

static void should_doc_sort_remove_duplicates()
{
	const auto d = std::make_shared<document>(null_ev, "banana\napple\nbanana\ncherry\napple");
	d->sort_remove_duplicates();

	should::is_equal("apple\nbanana\ncherry", d->str());
}

static void should_doc_sort_remove_duplicates_keeps_case()
{
	const auto d = std::make_shared<document>(null_ev, "Apple\napple\nApple\nbanana");
	d->sort_remove_duplicates();

	should::is_equal("Apple\napple\nbanana", d->str());
}

// Most text files end with a newline; the empty line after it must stay at the end, not sort to the top
static void should_doc_sort_remove_duplicates_keeps_the_final_newline()
{
	const auto d = std::make_shared<document>(null_ev, "pear\napple\n\nbanana\napple\n");
	d->sort_remove_duplicates();

	should::is_equal("\napple\nbanana\npear\n", d->str(), "a blank line inside sorts first, the final newline stays");

	const auto one = std::make_shared<document>(null_ev, "\n");
	one->sort_remove_duplicates();
	should::is_equal("\n", one->str(), "a lone newline is left as it is");
}

static void should_save_preserves_bom_presence()
{
	const auto root = create_temp_test_root();

	const auto no_bom_path = core::folder_path{root.str()}.combine_file("no_bom.txt");
	write_test_text_file(no_bom_path, "hello\r\nworld");

	const auto without_bom = std::make_shared<document>(null_ev);
	without_bom->apply_loaded_data(no_bom_path, load_lines(no_bom_path));
	should::is_equal_true(without_bom->save_to_file(no_bom_path), "saved BOM-less file");
	should::is_equal("hello\r\nworld", read_test_text_file(no_bom_path), "no BOM added on save");

	const auto bom_path = core::folder_path{root.str()}.combine_file("bom.txt");
	write_test_text_file(bom_path, "\xEF\xBB\xBF"
	                               "hello");

	const auto with_bom = std::make_shared<document>(null_ev);
	with_bom->apply_loaded_data(bom_path, load_lines(bom_path));
	should::is_equal_true(with_bom->save_to_file(bom_path), "saved BOM file");
	should::is_equal("\xEF\xBB\xBF"
	                 "hello",
	                 read_test_text_file(bom_path), "BOM preserved on save");

	remove_test_root(root);
}

// A UTF-16 file used to come back as UTF-8, silently changing the encoding
static void should_save_preserves_utf16_encoding()
{
	const auto root = create_temp_test_root();
	const auto path = core::folder_path{root.str()}.combine_file("utf16.txt");

	// FF FE BOM followed by "hi" in UTF-16 LE
	write_test_text_file(path, std::string_view("\xFF\xFE\x68\x00\x69\x00", 6));

	const auto d = std::make_shared<document>(null_ev);
	d->apply_loaded_data(path, load_lines(path));

	should::is_equal(static_cast<int>(file_encoding::utf16), static_cast<int>(d->encoding()), "loaded as UTF-16");
	should::is_equal("hi", d->str(), "decoded to UTF-8 in memory");

	should::is_equal_true(d->save_to_file(path), "saved UTF-16 file");
	should::is_equal(std::string("\xFF\xFE\x68\x00\x69\x00", 6), read_test_text_file(path),
	                 "written back as UTF-16 with its BOM");

	// Each unit goes out as two bytes in the file's order, a surrogate pair's too, whatever the size of wchar_t
	const auto big_endian = core::folder_path{root.str()}.combine_file("utf16be.txt");
	const std::string be_bytes("\xFE\xFF\x00\x68\xD8\x3D\xDE\x00", 8);
	write_test_text_file(big_endian, be_bytes);
	const auto be = std::make_shared<document>(null_ev);
	be->apply_loaded_data(big_endian, load_lines(big_endian));
	should::is_equal("h\xF0\x9F\x98\x80", be->str(), "big-endian decoded to UTF-8 in memory");
	should::is_equal_true(be->save_to_file(big_endian), "saved UTF-16 BE file");
	should::is_equal(be_bytes, read_test_text_file(big_endian), "written back big-endian, byte for byte");

	remove_test_root(root);
}

// A document with no line ending of its own, a new one, is written with the system's
static void should_write_a_new_document_with_the_systems_line_ending()
{
	const auto root = create_temp_test_root();
	const auto path = core::folder_path{root.str()}.combine_file("new.txt");

	const auto d = std::make_shared<document>(null_ev, "one\ntwo");
	should::is_equal_true(d->save_to_file(path), "saved");
	should::is_equal(windows_host ? "one\r\ntwo" : "one\ntwo", read_test_text_file(path),
	                 "CRLF on Windows, LF elsewhere");

	remove_test_root(root);
}

static void should_doc_reformat_json()
{
	const auto reformat = [](const std::string_view text, const bool is_json, const std::string_view expected,
	                         const std::string_view message)
	{
		const auto d = std::make_shared<document>(null_ev, text);
		should::is_equal(is_json, d->reformat_json(), message);
		should::is_equal(expected, d->str(), message);
	};

	const auto compact = R"({"name":"sample","items":[1,2.5e3,-0],"nested":{"a":true,"b":null},"none":{},"list":[]})";
	const auto laid_out = "{\n"
						  "\t\"name\": \"sample\",\n"
						  "\t\"items\": [\n\t\t1,\n\t\t2.5e3,\n\t\t-0\n\t],\n"
						  "\t\"nested\": {\n\t\t\"a\": true,\n\t\t\"b\": null\n\t},\n"
						  "\t\"none\": {},\n"
						  "\t\"list\": []\n"
						  "}\n";
	reformat(compact, true, laid_out, "a member or element to a line, as VS Code lays JSON out");

	const auto again = std::make_shared<document>(null_ev, laid_out);
	should::is_equal_true(again->reformat_json() && !again->can_undo() && again->str() == laid_out,
	                      "reformatting laid-out JSON again changes nothing");

	reformat("{\n  // the theme\n  \"theme\" :\"dark\", // or light\n  \"tabs\":[ 4 , ], /* spare */\n}", true,
	         "{\n\t// the theme\n\t\"theme\": \"dark\", // or light\n\t\"tabs\": [\n\t\t4,\n\t], /* spare */\n}\n",
	         "comments stay on their lines and a trailing comma stays, as in VS Code's settings");

	for (const auto* text : {"[section]\nkey=value", "{\"a\":1", "{\"a\" 1}", "{'a':1}", "hello world", "{}{}"})
		reformat(text, false, text, "what is not JSON is left alone");
}

static void should_undo_back_to_clean()
{
	const auto d = std::make_shared<document>(null_ev, "hello");
	should::is_equal(false, d->is_modified());

	// Make an edit
	{
		undo_group ug(d);
		d->insert_text(ug, text_location(5, 0), " world");
	}
	should::is_equal_true(d->is_modified());

	// Undo → back to saved state
	d->edit_undo();
	should::is_equal(false, d->is_modified(), "undo to clean");

	// Redo → modified again
	d->edit_redo();
	should::is_equal_true(d->is_modified(), "redo is modified");

	// Undo again
	d->edit_undo();
	should::is_equal(false, d->is_modified(), "undo again to clean");
}

static void should_undo_multiple_to_clean()
{
	const auto d = std::make_shared<document>(null_ev, "abc");

	// Two edits
	{
		undo_group ug(d);
		d->insert_text(ug, text_location(3, 0), "d");
	}
	{
		undo_group ug(d);
		d->insert_text(ug, text_location(4, 0), "e");
	}
	should::is_equal_true(d->is_modified());

	// Undo one → still modified
	d->edit_undo();
	should::is_equal_true(d->is_modified(), "undo one still modified");

	// Undo two → clean
	d->edit_undo();
	should::is_equal(false, d->is_modified(), "undo two clean");
}

static void should_undo_delete_back_to_clean()
{
	const auto d = std::make_shared<document>(null_ev, "hello world");
	should::is_equal(false, d->is_modified());

	{
		undo_group ug(d);
		d->delete_text(ug, text_selection(5, 0, 11, 0));
	}
	should::is_equal("hello", d->str());
	should::is_equal_true(d->is_modified(), "delete is modified");

	d->edit_undo();
	should::is_equal("hello world", d->str(), "undo restores deleted text");
	should::is_equal(false, d->is_modified(), "undo of delete returns to clean");

	d->edit_redo();
	should::is_equal_true(d->is_modified(), "redo is modified");
}

// ── Search model tests ─────────────────────────────────────────────────────────

static void should_search_doc_basic()
{
	const auto state = create_test_app();

	const auto item =
		std::make_shared<index_item>(test_file_path("test.txt"), "test.txt", false,
	                                 std::make_shared<document>(null_ev, "hello world\ngoodbye world\nhello again"));

	const auto root = std::make_shared<index_item>(core::file_path{"root"}, "root", true);
	root->children.push_back(item);
	state->set_root(root);

	state->execute_search("hello");

	should::is_equal(2, static_cast<int>(item->search_results.size()), "search result count");
	should::is_equal(0, item->search_results[0].line_number, "first result line");
	should::is_equal(2, item->search_results[1].line_number, "second result line");
}

static void should_search_doc_match_positions()
{
	const auto state = create_test_app();

	const auto item = std::make_shared<index_item>(test_file_path("test.txt"), "test.txt", false,
	                                               std::make_shared<document>(null_ev, "\tone two one"));

	const auto root = std::make_shared<index_item>(core::file_path{"root"}, "root", true);
	root->children.push_back(item);
	state->set_root(root);

	state->execute_search("one");

	should::is_equal(2, static_cast<int>(item->search_results.size()), "match count");

	// First match at position 1 (after tab), trimmed text starts at 0
	should::is_equal(1, item->search_results[0].line_match_pos, "first match pos");
	should::is_equal(0, item->search_results[0].text_match_start, "first trimmed pos");
	should::is_equal(3, item->search_results[0].text_match_length, "first match len");

	// Second match
	should::is_equal(9, item->search_results[1].line_match_pos, "second match pos");
	should::is_equal(8, item->search_results[1].text_match_start, "second trimmed pos");
}

static void should_clip_context_of_a_very_long_result_line()
{
	const auto state = create_test_app();

	auto line = std::string(4000, 'a');
	line.replace(3000, 6, "needle");

	const auto item = std::make_shared<index_item>(test_file_path("long.txt"), "long.txt", false,
	                                               std::make_shared<document>(null_ev, line));

	const auto root = std::make_shared<index_item>(core::file_path{"root"}, "root", true);
	root->children.push_back(item);
	state->set_root(root);

	state->execute_search("needle");

	should::is_equal(1, static_cast<int>(item->search_results.size()), "match count");

	const auto& result = item->search_results.front();
	should::is_equal_true(result.line_text.size() <= 400, "context clipped to a bounded window");
	should::is_equal(3000, result.line_match_pos, "match position within the whole line is kept");
	should::is_equal("needle", result.line_text.substr(result.text_match_start, 6),
	                 "match offset still points at the match");
}

// ── Word wrap tests ────────────────────────────────────────────────────────────
//
// Structural edits splice the per-line wrap arrays instead of rebuilding them, so
// every case here checks the spliced result against a forced full rebuild.

static std::unique_ptr<app_state> create_wrapped_test_app()
{
	auto state = create_test_app();
	stub_control_host host;
	ui::input_manager input(host);
	stub_measure_context measure;

	state->set_word_wrap(true);
	state->_doc_view->found(input, {}, true);
	static_cast<ui::element&>(*state->_doc_view).layout(measure, {0, 0, 400, 320});

	const auto doc = state->doc();
	undo_group ug(doc);
	doc->insert_text(ug, text_location(0, 0),
	                 "the quick brown fox jumps over the lazy dog and keeps on running for a while\n"
	                 "short\n"
	                 "another long line that will certainly need to wrap more than once inside this view\n"
	                 "\n"
	                 "a final line that is also long enough to wrap onto more than a single visual row");
	return state;
}

static std::string wrap_shape(app_state& state)
{
	std::string shape;
	for (int i = 0; i < static_cast<int>(state.doc()->size()); i++)
		shape += std::format("{},", state._doc_view->line_visual_rows(i));
	return shape;
}

static void should_match_a_full_rebuild(app_state& state, const std::string_view message)
{
	state._doc_view->layout();
	const auto spliced = wrap_shape(state);

	state._doc_view->mark_wrap_dirty_all();
	state._doc_view->layout();

	should::is_equal(wrap_shape(state), spliced, message);
}

static void should_wrap_long_lines_onto_several_rows()
{
	const auto state = create_wrapped_test_app();
	state->_doc_view->layout();

	should::is_equal_true(state->_doc_view->line_visual_rows(0) > 1, "a long line occupies several rows");
	should::is_equal(1, state->_doc_view->line_visual_rows(1), "a short line occupies one row");
	should::is_equal(1, state->_doc_view->line_visual_rows(3), "an empty line occupies one row");
}

static void should_splice_wrap_when_a_line_is_split()
{
	const auto state = create_wrapped_test_app();
	state->_doc_view->layout();

	const auto doc = state->doc();
	const auto long_line_rows = state->_doc_view->line_visual_rows(2);
	should::is_equal_true(long_line_rows > 1, "the line below the edit wraps");

	undo_group ug(doc);
	doc->insert_text(ug, text_location(20, 0), u8'\n');

	should::is_equal(6, static_cast<int>(doc->size()), "a line was added");

	// Before any re-layout the tail has already moved down a row, which it could only
	// do if the arrays were spliced rather than thrown away and rebuilt
	should::is_equal(long_line_rows, state->_doc_view->line_visual_rows(3),
	                 "the untouched line kept its rows at its new index");

	should_match_a_full_rebuild(*state, "wrap after splitting a line");
}

static void should_splice_wrap_when_lines_are_joined()
{
	const auto state = create_wrapped_test_app();
	state->_doc_view->layout();

	const auto doc = state->doc();
	const auto last_line_rows = state->_doc_view->line_visual_rows(4);
	should::is_equal_true(last_line_rows > 1, "the last line wraps");

	undo_group ug(doc);
	doc->delete_text(ug, text_location(0, 2));

	should::is_equal(4, static_cast<int>(doc->size()), "a line was removed");
	should::is_equal(last_line_rows, state->_doc_view->line_visual_rows(3),
	                 "the untouched last line kept its rows at its new index");

	should_match_a_full_rebuild(*state, "wrap after joining two lines");
}

static void should_splice_wrap_when_a_block_is_deleted()
{
	const auto state = create_wrapped_test_app();
	state->_doc_view->layout();

	const auto doc = state->doc();
	const auto last_line_rows = state->_doc_view->line_visual_rows(4);

	undo_group ug(doc);
	doc->delete_text(ug, text_selection(text_location(10, 0), text_location(4, 3)));

	should::is_equal(2, static_cast<int>(doc->size()), "three lines were removed");
	should::is_equal(last_line_rows, state->_doc_view->line_visual_rows(1),
	                 "the untouched last line kept its rows at its new index");

	should_match_a_full_rebuild(*state, "wrap after deleting a multi-line selection");
}

static void should_splice_wrap_when_a_block_is_inserted()
{
	const auto state = create_wrapped_test_app();
	state->_doc_view->layout();

	const auto doc = state->doc();
	const auto last_line_rows = state->_doc_view->line_visual_rows(4);

	{
		undo_group ug(doc);
		doc->insert_text(ug, text_location(5, 1),
		                 "\nan inserted line long enough that it has to wrap across more than one row\nand another\n");
	}

	should::is_equal(8, static_cast<int>(doc->size()), "three lines were added");
	should::is_equal(last_line_rows, state->_doc_view->line_visual_rows(7),
	                 "the untouched last line kept its rows at its new index");

	should_match_a_full_rebuild(*state, "wrap after inserting a block");
}

static void should_splice_wrap_when_an_edit_is_undone()
{
	const auto state = create_wrapped_test_app();
	state->_doc_view->layout();

	const auto doc = state->doc();
	{
		undo_group ug(doc);
		doc->insert_text(ug, text_location(20, 0), u8'\n');
	}
	state->_doc_view->layout();

	doc->undo();

	should::is_equal(5, static_cast<int>(doc->size()), "the split was undone");
	should_match_a_full_rebuild(*state, "wrap after undo");
}

static void should_rewrap_a_dirty_line_that_a_later_split_moved()
{
	const auto state = create_wrapped_test_app();
	state->_doc_view->layout();

	const auto doc = state->doc();

	// Two edits reach the view before layout runs, so the dirty line index recorded
	// by the first is in the old numbering by the time the second has moved that line
	{
		undo_group ug(doc);
		doc->insert_text(ug, text_location(0, 4), "extra words that push this line onto one more visual row ");
		doc->insert_text(ug, text_location(0, 0), u8'\n');
	}

	should::is_equal(6, static_cast<int>(doc->size()), "a line was added");
	should_match_a_full_rebuild(*state, "wrap after an edit below a later split");
}

static void should_search_doc_case_insensitive()
{
	const auto state = create_test_app();

	const auto item = std::make_shared<index_item>(test_file_path("test.txt"), "test.txt", false,
	                                               std::make_shared<document>(null_ev, "Hello HELLO hello"));

	const auto root = std::make_shared<index_item>(core::file_path{"root"}, "root", true);
	root->children.push_back(item);
	state->set_root(root);

	state->execute_search("hello");

	should::is_equal(3, static_cast<int>(item->search_results.size()), "case insensitive count");
}

static void should_search_doc_empty_clears()
{
	const auto state = create_test_app();

	const auto item = std::make_shared<index_item>(test_file_path("test.txt"), "test.txt", false,
	                                               std::make_shared<document>(null_ev, "hello world"));

	const auto root = std::make_shared<index_item>(core::file_path{"root"}, "root", true);
	root->children.push_back(item);
	state->set_root(root);

	state->execute_search("hello");
	should::is_equal(1, static_cast<int>(item->search_results.size()), "before clear");

	state->execute_search("");
	should::is_equal(0, static_cast<int>(item->search_results.size()), "after clear");
}

static void should_search_multiple_files()
{
	const auto state = create_test_app();

	const auto item1 = std::make_shared<index_item>(test_file_path("a.txt"), "a.txt", false,
	                                                std::make_shared<document>(null_ev, "foo bar"));
	const auto item2 = std::make_shared<index_item>(test_file_path("b.txt"), "b.txt", false,
	                                                std::make_shared<document>(null_ev, "bar baz"));

	const auto root = std::make_shared<index_item>(core::file_path{"root"}, "root", true);
	root->children.push_back(item1);
	root->children.push_back(item2);
	state->set_root(root);

	state->execute_search("bar");

	should::is_equal(1, static_cast<int>(item1->search_results.size()), "file1 results");
	should::is_equal(1, static_cast<int>(item2->search_results.size()), "file2 results");
}

static void should_search_no_match()
{
	const auto state = create_test_app();

	const auto item = std::make_shared<index_item>(test_file_path("test.txt"), "test.txt", false,
	                                               std::make_shared<document>(null_ev, "hello world"));

	const auto root = std::make_shared<index_item>(core::file_path{"root"}, "root", true);
	root->children.push_back(item);
	state->set_root(root);

	state->execute_search("xyz");

	should::is_equal(0, static_cast<int>(item->search_results.size()), "no match");
}

// A right-click on a search result or a file's header offers Copy first, where every right-click menu has it
static void should_offer_copy_first_on_a_search_result()
{
	const auto state = create_test_app();
	const auto item = std::make_shared<index_item>(test_file_path("a.txt"), "a.txt", false,
	                                               std::make_shared<document>(null_ev, "foo bar"));
	const auto root = std::make_shared<index_item>(core::file_path{"root"}, "root", true);
	root->children.push_back(item);
	state->set_root(root);
	state->execute_search("bar");

	auto& search = *state->_search_view;
	stub_measure_context measure;
	static_cast<ui::element&>(search).layout(measure, {0, 0, 300, 400});
	search.populate();
	headless_control_fixture controls{*state->_search_view};

	list_view_item_ptr last;
	auto header = false;
	auto result = false;
	for (auto y = 0; y < 400; y += 2)
	{
		const auto row = search.selection_from_point({20, y});
		if (!row || row == last) continue;
		last = row;
		controls.input->context_menu({20, y});
		const auto& menu = controls.host.last_menu;
		should::is_equal_true(!menu.empty() && menu.front() && menu.front()->id == command_name(command_id::edit_copy),
		                      std::format("Copy comes first on {}", row->is_group ? "a file's header" : "a result"));
		(row->is_group ? header : result) = true;
	}
	should::is_equal_true(header && result, "on a file's header and on a result");
}

static void should_json_read_every_kind()
{
	const auto parsed = json::parse(
		R"({"id":7,"ok":true,"none":null,"ratio":0.5,"tags":["a","b"],"nested":{"deep":[1,2,3]}})");
	should::is_equal_true(parsed.ok, "parsed");

	const auto& root = parsed.root;
	should::is_equal(7, static_cast<int>(root["id"].integer()), "integer");
	should::is_equal_true(root["ok"].boolean(), "boolean");
	should::is_equal_true(root["none"].is_null() && root.contains("none"), "null is present but null");
	should::is_equal_true(root["ratio"].number() == 0.5, "real");
	should::is_equal(size_t{2}, root["tags"].size(), "array");
	should::is_equal("b", root["tags"][1].text(), "array item");
	should::is_equal(3, static_cast<int>(root["nested"]["deep"][2].integer()), "nested array item");
	should::is_equal("tags", root.members()[4].key, "members keep their order");
}

static void should_json_read_members()
{
	const auto parsed = json::parse(R"({"schema":1,"id":42,"project":{"name":"rethinkify"}})");
	should::is_equal_true(parsed.ok, "parsed");

	const auto& root = parsed.root;
	should::is_equal(1, static_cast<int>(root["schema"].integer()), "first member");
	should::is_equal(42, static_cast<int>(root["id"].integer()), "integer member");
	should::is_equal("rethinkify", root["project"]["name"].text(), "nested member");
	should::is_equal_true(root.contains("project"), "contains");
	should::is_equal(size_t{3}, root.size(), "member count");
}

// Accessors are total so reading a manifest never needs a type check before a read
static void should_json_accessors_fall_back()
{
	const auto parsed = json::parse(R"({"n":1})");
	should::is_equal_true(parsed.ok, "parsed");

	const auto& root = parsed.root;
	should::is_equal_true(root["missing"].is_null(), "missing key is null");
	should::is_equal("fallback", root["missing"].text("fallback"), "missing text");
	should::is_equal(9, static_cast<int>(root["missing"].integer(9)), "missing integer");
	should::is_equal_true(root["n"].boolean(true), "wrong type keeps fallback");
	should::is_equal("", root["n"].text(), "number as text is empty");
	should::is_equal_true(root[7].is_null(), "index on object is null");
}

static void should_json_parse_escapes()
{
	const auto parsed = json::parse(R"(["a\"b","c\\d","e\/f","g\nh","\u0041\u00e9\u4e2d","\ud83d\ude00"])");
	should::is_equal_true(parsed.ok, "parsed");

	const auto& a = parsed.root;
	should::is_equal("a\"b", a[0].text(), "quote");
	should::is_equal("c\\d", a[1].text(), "backslash");
	should::is_equal("e/f", a[2].text(), "solidus");
	should::is_equal("g\nh", a[3].text(), "newline");
	should::is_equal("A\xC3\xA9\xE4\xB8\xAD", a[4].text(), "bmp escapes as utf8");
	should::is_equal("\xF0\x9F\x98\x80", a[5].text(), "surrogate pair as utf8");
}

// A lone surrogate cannot be encoded, so it becomes U+FFFD rather than failing the read
static void should_json_replace_lone_surrogates()
{
	const auto lead = json::parse(R"(["\ud83d"])");
	should::is_equal_true(lead.ok, "lead parsed");
	should::is_equal("\xEF\xBF\xBD", lead.root[0].text(), "lone lead");

	const auto trail = json::parse(R"(["\udc00"])");
	should::is_equal_true(trail.ok, "trail parsed");
	should::is_equal("\xEF\xBF\xBD", trail.root[0].text(), "lone trail");

	const auto unpaired = json::parse(R"(["\ud83dZ"])");
	should::is_equal_true(unpaired.ok, "unpaired parsed");
	should::is_equal("\xEF\xBF\xBDZ", unpaired.root[0].text(), "lead then plain text");
}

static void should_json_keep_integers_exact()
{
	const auto parsed = json::parse(R"([0,-1,7,9007199254740993,-9007199254740993])");
	should::is_equal_true(parsed.ok, "parsed");
	should::is_equal_true(parsed.root[3].integer() == 9007199254740993LL, "a large integer survives exactly");
	should::is_equal_true(parsed.root[4].integer() == -9007199254740993LL, "and so does its negative");

	const auto real = json::parse("1.5");
	should::is_equal_true(real.ok, "real parsed");
	should::is_equal_true(real.root.number() == 1.5, "real value");

	const auto exponent = json::parse("2e3");
	should::is_equal_true(exponent.ok, "exponent parsed");
	should::is_equal(2000, static_cast<int>(exponent.root.integer()), "exponent value");
}

static void should_json_reject_bad_numbers()
{
	constexpr std::string_view bad[] = {"01",  "-",   "+1",   ".5",  "1.",  "1.e3",    "1e",
	                                    "1e+", "--1", "0x10", "nan", "inf", "Infinity"};

	for (const auto& text : bad)
	{
		const auto parsed = json::parse(text);
		should::is_equal(false, parsed.ok, std::format("rejects '{}'", text));
	}

	// Out of range rather than silently becoming infinity
	should::is_equal(false, json::parse("1e309").ok, "rejects overflow");

	// Too large for int64, so it degrades to a double rather than failing
	const auto huge = json::parse("99999999999999999999");
	should::is_equal_true(huge.ok, "huge parsed");
	should::is_equal_true(huge.root.is_number(), "huge is number");
}

static void should_json_reject_malformed_input()
{
	// clang-format off
	constexpr std::string_view bad[] = {
		"", "   ", "{", "}", "[", "]", "[1,]", "{\"a\":}", "{\"a\" 1}", "{a:1}", "{\"a\":1,}",
		"\"unterminated", "\"bad\\escape\"", "tru", "nulll", "[1] extra", "{}{}", "\"\x01\""
	};
	// clang-format on

	for (const auto& text : bad)
	{
		const auto parsed = json::parse(text);
		should::is_equal(false, parsed.ok, std::format("rejects '{}'", text));
		should::is_equal_true(!parsed.error.empty(), "reports an error");
		should::is_equal_true(parsed.root.is_null(), "yields null on failure");
	}
}

// A hostile file must not be able to exhaust the stack
static void should_json_limit_nesting_depth()
{
	const auto build = [](const int depth)
	{
		return std::string(depth, '[') + std::string(depth, ']');
	};

	should::is_equal_true(json::parse(build(json::max_parse_depth - 1)).ok, "accepts allowed depth");
	should::is_equal(false, json::parse(build(json::max_parse_depth + 10)).ok, "rejects excessive depth");
	should::is_equal(false, json::parse(build(10000)).ok, "rejects extreme depth");
}

// Members keep insertion order, and a repeated key updates in place rather than appending
static void should_json_replace_duplicate_keys()
{
	const auto parsed = json::parse(R"({"a":1,"b":2,"a":3})");
	should::is_equal_true(parsed.ok, "parsed");
	should::is_equal(size_t{2}, parsed.root.size(), "no duplicate member");
	should::is_equal("a", parsed.root.members()[0].key, "updated in place");
	should::is_equal(3, static_cast<int>(parsed.root["a"].integer()), "last wins");
}

static void should_json_pass_through_utf8()
{
	// U+00E9 arrives escaped, the rest as raw UTF-8 bytes
	const std::string text = "{\"s\":\"\\u00e9 \xE4\xB8\xAD \xF0\x9F\x98\x80\"}";
	const auto parsed = json::parse(text);
	should::is_equal_true(parsed.ok, "parsed");
	should::is_equal("\xC3\xA9 \xE4\xB8\xAD \xF0\x9F\x98\x80", parsed.root["s"].text(),
	                 "raw utf8 kept, escape decoded");
}

// Every pane rectangle has to survive every window size, not just a comfortable one.
// A rectangle that inverts reaches MoveWindow as a negative width.
static void should_keep_every_pane_valid_at_any_window_size()
{
	const auto state = create_test_app();

	const auto check_panes = [&](const core::recti& bounds, const char* where)
	{
		const auto panes = state->layout_bounds(bounds);
		const std::pair<const core::recti*, const char*> all[] = {{&panes.panel, "panel"},
		                                                          {&panes.document, "document"}};

		for (const auto& [rect, name] : all)
		{
			should::is_equal_true(rect->right >= rect->left,
			                      std::format("{} pane never inverts horizontally {}", name, where));
			should::is_equal_true(rect->bottom >= rect->top,
			                      std::format("{} pane never inverts vertically {}", name, where));
			should::is_equal_true(rect->left >= bounds.left && rect->right <= bounds.right,
			                      std::format("{} pane stays inside the window {}", name, where));
		}
	};

	for (const auto ratio : {ui::split_element::min_ratio, 0.2, 0.5, 0.72, ui::split_element::max_ratio})
	{
		state->_panel_splitter._ratio = ratio;

		// Narrow windows are the interesting ones: a splitter bar is a fixed
		// number of pixels while the split itself is a fraction of the width,
		// so below some width the bar is wider than the pane beside it.
		for (int width = 0; width <= 320; ++width) check_panes(core::recti{0, 0, width, 600}, "in a narrow window");

		for (const auto height : {0, 1, 8, 600}) check_panes(core::recti{0, 0, 1000, height}, "in a short window");
	}
}

// A thumb held at its minimum length still has to fit inside the track at either end
static void should_keep_the_scrollbar_thumb_inside_the_track()
{
	ui::scrollbar bar{ui::scrollbar::orientation::vertical};

	constexpr auto track_top = 20;
	constexpr auto track_extent = 400;
	constexpr auto page = 400;
	constexpr auto content = 40000; // long enough that the thumb hits its minimum length

	bar.update(content, page, 0);
	auto thumb = bar.thumb(track_top, track_extent);
	should::is_equal(track_top, thumb.start, "starts at the top of the track");
	should::is_equal(bar.thumb_thickness(), thumb.length, "clamped to the minimum length");

	bar.update(content, page, content - page);
	thumb = bar.thumb(track_top, track_extent);
	should::is_equal(track_top + track_extent, thumb.start + thumb.length, "ends flush with the track");
	should::is_equal_true(thumb.start >= track_top, "never above the track");

	// Half way is still proportional
	bar.update(content, page, (content - page) / 2);
	thumb = bar.thumb(track_top, track_extent);
	should::is_equal_true(thumb.start > track_top, "moved down");
	should::is_equal_true(thumb.start + thumb.length < track_top + track_extent, "not yet at the end");

	// Nothing to scroll means nothing to draw
	bar.update(page, page, 0);
	should::is_equal(0, bar.thumb(track_top, track_extent).length, "no thumb when it all fits");
}

// The save prompt lists files with a bullet, and the message box reads the text as UTF-8
static void should_list_unsaved_files_with_a_utf8_bullet()
{
	const std::vector<std::string> names{"a.txt", "r\xC3\xA9sum\xC3\xA9.md"};
	const auto text = core::utf8_to_utf16(app_state::save_prompt_text(names));

	should::is_equal_true(text.find(L"  \u2022 a.txt\n") != std::wstring::npos, "first file bulleted");
	should::is_equal_true(text.find(L"  \u2022 r\u00e9sum\u00e9.md\n") != std::wstring::npos, "second file bulleted");
	should::is_equal_true(text.find(L'?', text.find(L"\n\n")) == std::wstring::npos, "no character was lost");
}

// The shared list selects a run of rows with Shift; a copy gives every one of them, each as
// the path it stands for, rather than only the row clicked last
static void should_copy_every_selected_row_as_a_path()
{
	const auto state = create_test_app();
	const auto root = std::make_shared<index_item>(core::file_path{"c:\\folder"}, "folder", true);
	const auto file = std::make_shared<index_item>(core::file_path{"c:\\folder\\a.txt"}, "a.txt", false);
	const auto other = std::make_shared<index_item>(core::file_path{"c:\\folder\\b.txt"}, "b.txt", false);
	file->search_results = {{"one x", 0, 4, 4, 1}, {"five x", 4, 5, 5, 1}};
	root->children = {file, other};
	state->set_root(root);

	auto& search = *state->_search_view;
	search.populate();
	search.navigate_next(true);
	search.navigate_next(true, false, true);
	search.navigate_next(true, false, true);
	const auto a = spelled("c:\\folder\\a.txt");
	should::is_equal(std::format("{0}\r\n{0}:1\r\n{0}:5", a), search.selected_rows_text(),
	                 "the header and both results, as path and path:line");

	search.navigate_next(false);
	should::is_equal(a + ":1", search.selected_rows_text(), "one row is one path, as before");

	// Populating selects the open document, which the search above opened: a.txt
	auto& files = *state->_files_view;
	files.populate();
	files.navigate_next(true, false, true);
	should::is_equal(std::format("{}\r\n{}", a, spelled("c:\\folder\\b.txt")), files.selected_rows_text(),
	                 "the folder browser too");
}

// The shared list leaves a Shift range alone when a right-click lands inside it, so the menu's Copy
// Path takes every row. Rename and Delete act on one file — the selected one, which inside a range
// need not be the row under the pointer — so a range offers neither
static void should_keep_a_shift_range_when_right_clicked_inside_it()
{
	const auto state = create_test_app();
	const auto root = std::make_shared<index_item>(core::file_path{"c:\\folder"}, "folder", true);
	for (const auto* name : {"a.txt", "b.txt", "c.txt", "d.txt"})
		root->children.push_back(
			std::make_shared<index_item>(core::folder_path{root->path.str()}.combine_file(name), name, false));
	state->set_root(root);

	auto& files = *state->_files_view;
	stub_measure_context measure;
	static_cast<ui::element&>(files).layout(measure, {0, 0, 300, 400});
	files.populate();
	headless_control_fixture controls{*state->_files_view};

	const auto point_of = [&](const std::string_view name)
	{
		for (auto y = 0; y < 400; y += 2)
		{
			const auto row = files.selection_from_point({20, y});
			const auto source = row ? row->as<index_item>() : nullptr;
			if (source && source->name == name) return core::pointi{20, y};
		}
		return core::pointi{-1, -1};
	};

	const auto menu_at = [&](const std::string_view name)
	{
		const auto point = point_of(name);
		should::is_equal_true(point.y >= 0, std::format("{} is on screen", name));
		controls.input->context_menu(point);
		return controls.host.last_menu;
	};

	const auto enabled = [&](const std::vector<ui::command_ptr>& menu, const std::string_view text)
	{
		const auto found = std::ranges::find_if(menu, [&](const ui::command_ptr& command)
		{ return command && ui::parse_mnemonic(command->text).text.find(text) != std::string::npos; });
		should::is_equal_true(found != menu.end(), std::format("the menu offers {}", text));
		return found != menu.end() && (*found)->enable;
	};

	files.navigate_next(true);
	files.navigate_next(true, false, true);
	files.navigate_next(true, false, true);
	const auto range = std::format("{}\r\n{}\r\n{}", spelled("c:\\folder\\a.txt"), spelled("c:\\folder\\b.txt"),
	                               spelled("c:\\folder\\c.txt"));
	should::is_equal(range, files.selected_rows_text(), "a, b and c are selected");

	auto menu = menu_at("b.txt");
	should::is_equal(range, files.selected_rows_text(), "a right-click inside the range keeps it");
	should::is_equal_true(enabled(menu, "Copy"), "so Copy Path copies all three");
	should::is_equal(false, enabled(menu, "Rename"), "Rename would act on c.txt, not the row clicked");
	should::is_equal(false, enabled(menu, "Delete"), "and so would Delete");

	menu = menu_at("d.txt");
	should::is_equal(spelled("c:\\folder\\d.txt"), files.selected_rows_text(),
	                 "a right-click outside it selects that row");
	should::is_equal_true(enabled(menu, "Rename") && enabled(menu, "Delete"), "which can then be renamed or deleted");
}

// A row dragged in the browser onto a folder - the folder's row, or a file's in it - moves there
static void should_drag_a_file_onto_a_folder()
{
	const auto state = create_test_app();
	const auto root = create_temp_test_root();
	const auto docs = core::folder_path{root.str()}.combine_file("docs");
	platform::create_folder(core::folder_path{docs.str()});
	write_test_text_file(core::folder_path{root.str()}.combine_file("a.txt"), "a\n");
	state->set_root(app_state::load_index(root, {}));

	auto& files = *state->_files_view;
	stub_measure_context measure;
	static_cast<ui::element&>(files).layout(measure, {0, 0, 300, 400});
	files.populate();
	headless_control_fixture controls{*state->_files_view};

	const auto point_of = [&](const std::string_view name)
	{
		for (auto y = 0; y < 400; y += 2)
		{
			const auto row = files.selection_from_point({20, y});
			const auto source = row ? row->as<index_item>() : nullptr;
			if (source && source->name == name) return core::pointi{20, y};
		}
		return core::pointi{-1, -1};
	};

	const auto from = point_of("a.txt");
	const auto to = point_of("docs");
	controls.input->pointer_down({.loc = from});
	controls.input->pointer_move({.loc = {from.x, from.y - 1}});
	should::is_equal(false, files.is_dragging(), "a shaky press is no drag");
	controls.input->pointer_move({.loc = to});
	should::is_equal_true(files.is_dragging(), "a press moved a few pixels is");
	should::is_equal_true(files.drop_folder() && files.drop_folder()->name == "docs", "over the folder it would go to");
	controls.input->pointer_up({.loc = to});
	should::is_equal_true(platform::exists(core::folder_path{docs.str()}.combine_file("a.txt")), "and let go, it goes");
	should::is_equal(false, files.is_dragging(), "the drag over");
	const auto selected = src_of(files.selected_item());
	should::is_equal_true(selected && selected->name == "a.txt" && files.selected_item()->depth == 1,
	                      "showing where it went, its folder opened");
	should::is_equal_true(state->active_item() != selected, "a file dragged is not opened");
	remove_test_root(root);
}

static void run_enabled_command(app_state& state, const command_id id, const std::string_view what)
{
	const auto* def = state.get_commands().find(id);
	should::is_equal_true(def && ui::run_command(def->command), std::format("{} is enabled", what));
}

static bool is_command_enabled(app_state& state, const command_id id)
{
	const auto* def = state.get_commands().find(id);
	if (!def) return false;
	ui::update_command(*def->command);
	return def->command->enable;
}

// Delete names where a file goes - the system's wastebasket, the Recycle Bin on Windows and the Trash on Linux - where
// a file the wastebasket cannot take is destroyed only once that has been agreed to, as nothing else asks
static void should_say_where_a_deleted_file_goes()
{
	const auto state = create_test_app();
	const auto root = create_temp_test_root();
	const auto file = core::folder_path{root.str()}.combine_file("gone.txt");
	write_test_text_file(file, "x");
	state->set_root(app_state::load_index(root, {}));
	std::string asked;
	state->ask_user = [&](const std::string_view text, uint32_t)
	{
		asked = text;
		return static_cast<int>(platform::message_box_result::no);
	};

	state->delete_item(find_test_item(state->root_item(), file));

	const auto wastebasket = platform::wastebasket_name();
	const auto expected = platform::can_recycle({file}, {})
	                          ? std::format("Move 'gone.txt' to the {}?", wastebasket)
	                          : std::format("'gone.txt' cannot be moved to the {}. Delete it permanently?",
	                                        wastebasket);
	should::is_equal(expected, asked, "the question names the wastebasket");
	should::is_equal_true(platform::exists(file), "and No leaves the file where it is");
	remove_test_root(root);
}

// Rows dragged onto a folder move there, on disk and in the tree, a document open in them with them
static void should_move_files_and_folders_into_a_folder()
{
	const auto state = create_test_app();
	const auto root = create_temp_test_root();
	const auto in = [](const core::file_path& folder, const std::string_view name)
	{
		return core::folder_path{folder.str()}.combine_file(name);
	};
	const auto docs = in(root, "docs");
	const auto src = in(root, "src");
	platform::create_folder(core::folder_path{docs.str()});
	platform::create_folder(core::folder_path{src.str()});
	platform::create_folder(core::folder_path{in(docs, "inner").str()});
	write_test_text_file(in(root, "a.txt"), "a\n");
	write_test_text_file(in(root, "b.txt"), "root's b\n");
	write_test_text_file(in(src, "b.txt"), "src's b\n");
	state->set_root(app_state::load_index(root, {}));
	const auto item = [&](const core::file_path& path)
	{
		return find_test_item(state->root_item(), path);
	};

	const auto a = item(in(root, "a.txt"));
	state->load_doc(a);
	should::is_equal_true(state->move_items({a}, item(docs)), "a.txt moves into docs");
	should::is_equal_true(platform::exists(in(docs, "a.txt")) && !platform::exists(in(root, "a.txt")), "on disk");
	should::is_equal_true(item(in(docs, "a.txt")) == a, "and in the tree");
	should::is_equal(in(docs, "a.txt").str(), a->doc->path().str(), "the document open in it going with it");

	should::is_equal(false, state->move_items({item(docs)}, item(docs)), "a folder never moves into itself");
	should::is_equal(false, state->move_items({item(docs)}, item(in(docs, "inner"))), "nor below itself");
	should::is_equal(false, state->move_items({a}, item(docs)), "nor anything to where it is");

	should::is_equal(false, state->move_items({item(in(root, "b.txt"))}, item(src)), "a name taken there is kept");
	should::is_equal("'src' already holds something named 'b.txt'.", std::string(state->message_bar_text()),
	                 "which says so");
	should::is_equal_true(platform::exists(in(root, "b.txt")), "leaving the file where it was");

	const auto moved_folder = item(src);
	should::is_equal_true(state->move_items({moved_folder}, item(docs)), "a folder moves");
	should::is_equal_true(platform::exists(in(in(docs, "src"), "b.txt")), "with what it holds");
	should::is_equal(in(in(docs, "src"), "b.txt").str(), moved_folder->children.front()->path.str(),
	                 "which the tree has where it went");
	remove_test_root(root);
}

// Windows gives an activated window the focus itself; the pane that had it must get it back
static void should_restore_the_focused_pane_when_the_window_is_activated()
{
	const auto state = create_test_app();
	state->set_focus(view_focus::list);
	state->focus_changed(false, {});
	state->focus_changed(true, {});
	should::is_equal(static_cast<int>(view_focus::list), static_cast<int>(state->_focus),
	                 "the folder browser gets focus back after activation");

	state->set_focus(view_focus::text);
	state->focus_changed(false, {});
	state->focus_changed(true, {});
	should::is_equal(static_cast<int>(view_focus::text), static_cast<int>(state->_focus),
	                 "and the editor gets it back");
}

// A refresh rebuilds the tree. The open document must stay the tree's own item, or the
// browser loses it and a rename or save acts on a copy; and a search must not go blank.
static void should_keep_the_open_document_and_the_search_across_a_refresh()
{
	const auto state = create_test_app();
	const auto root_path = create_temp_test_root();
	const auto a_path = core::folder_path{root_path.str()}.combine_file("a.txt");
	const auto b_path = core::folder_path{root_path.str()}.combine_file("b.txt");
	write_test_text_file(a_path, "alpha needle\n");
	write_test_text_file(b_path, "beta\n");

	state->set_root(app_state::load_index(root_path, {}));
	const auto b = find_test_item(state->root_item(), b_path);
	state->load_doc(b);
	should::is_equal_true(state->active_item() == b, "b.txt is open");

	// The match is in a file that is not open, so keeping the open item cannot keep the result
	state->on_search("needle");
	state->run_pending_search();
	should::is_equal(1, state->_search_view->result_count(), "one match before the refresh");

	state->refresh_index(root_path);

	should::is_equal_true(find_test_item(state->root_item(), b_path) == state->active_item(),
	                      "the open document is still the item in the tree");
	state->_files_view->populate();
	should::is_equal_true(src_of(state->selected_file_list_item()) == state->active_item(),
	                      "so the folder browser still selects it");

	// What on_idle does for the search_populate a refresh raises
	state->_search_view->populate();
	should::is_equal(1, state->_search_view->result_count(), "the search still shows its match");

	remove_test_root(root_path);
}

// At 200% both splitter bars are twice as wide
static void should_scale_both_splitters_with_the_display()
{
	ui::split_element panel(ui::split_element::orientation::vertical);
	ui::split_element output(ui::split_element::orientation::vertical);
	panel.set_dpi_scale(2.0);
	output.set_dpi_scale(2.0);

	should::is_equal(ui::split_element::base_bar_width * 2, panel.bar_width(), "panel splitter scaled");
	should::is_equal(ui::split_element::base_bar_width * 2, output.bar_width(), "Output splitter scaled");
}

// The search header draws the result count under the box, so no row may sit where it goes
static void should_leave_room_for_the_search_result_count()
{
	const auto state = create_test_app();
	const auto root = std::make_shared<index_item>(core::file_path{"c:\\folder"}, "folder", true);
	const auto file = std::make_shared<index_item>(core::file_path{"c:\\folder\\a.txt"}, "a.txt", false,
	                                               std::make_shared<document>(null_ev, "one x"));
	root->children.push_back(file);
	state->set_root(root);

	auto& view = *state->_search_view;
	stub_measure_context measure;
	static_cast<ui::element&>(view).layout(measure, {0, 0, 300, 600});
	headless_control_fixture controls{*state->_search_view};
	controls.input->pointer_down({.loc = {10, 10}});
	controls.input->text_input("x");
	view.populate();
	const auto& styles = state->styles();
	const auto count_top = styles.edit_box_margin + measure.metrics.char_height + styles.edit_box_inner_pad * 2 + 2;
	const auto count_bottom = count_top + measure.metrics.char_height;

	for (auto y = count_top; y < count_bottom; ++y)
		should::is_equal_true(view.selection_from_point({10, y}) == nullptr,
		                      std::format("no row under the result count at y={}", y));

	bool row_after_count = false;
	for (auto y = count_bottom; y < 600; ++y) row_after_count |= view.selection_from_point({10, y}) != nullptr;
	should::is_equal_true(row_after_count, "the rows follow it");
}

// A file named on the command line opens with the window; a switch names none
static void should_open_a_file_named_on_the_command_line()
{
	const auto state = create_test_app();
	should::is_equal_true(state->parse_command_line("/test"), "a test run opens no window");
	should::is_equal_true(state->_command_line_file.is_empty(), "and names no file");

	const auto file = core::windows_path_semantics ? std::string(R"(C:\My Files\a.cpp)") : "/my files/a.cpp";
	should::is_equal(false, state->parse_command_line(std::format("--x \"{}\"", file)), "a file opens the window");
	should::is_equal(file, state->_command_line_file.str(), "from its whole path, the root included");

	should::is_equal(false, state->parse_command_line(std::format("-mcp -mcp-allow:write,capture \"{}\"", file)),
	                 "an agent's session opens a window");
	should::is_equal_true(state->_agent && !state->_agent->is_console(), "which it serves");
	should::is_equal(file, state->_command_line_file.str(), "with the file open");
	should::is_equal_true(state->parse_command_line("-tool:status"), "a single tool call opens none");
	should::is_equal_true(state->_agent && state->_agent->is_console(), "and is answered in the console");

	// As a document in the folder's index is: in the folder the path names, by its own name
	const auto relative = core::windows_path_semantics ? std::string(R"(src\b.cpp)") : "src/b.cpp";
	should::is_equal(false, state->parse_command_line(relative), "a path from the current folder opens the window");
	should::is_equal_true(state->_command_line_file ==
	                          core::file_path{platform::current_directory().combine("src"), "b.cpp"},
	                      "with the file in the folder it names");
}

static void should_recognise_indexable_sources()
{
	should::is_equal_true(app_state::is_indexable_source(R"(C:\a\b.cpp)"), "a source file");
	should::is_equal_true(app_state::is_indexable_source("b.H"), "case does not matter");
	should::is_equal(false, app_state::is_indexable_source("readme.md"), "markdown is not C++");
	should::is_equal(false, app_state::is_indexable_source("Makefile"), "nor a file with no extension");
	should::is_equal(false, app_state::is_indexable_source(R"(C:\a.h\b)"), "a dot in a folder is not one");
}

static void should_name_the_header_and_source_counterparts()
{
	const auto from_source = app_state::counterpart_names("app.cpp");
	should::is_equal_true(!from_source.empty(), "a source file has counterparts");
	should::is_equal("app.h", from_source[0], "the header is tried first");

	const auto from_header = app_state::counterpart_names("app.h");
	should::is_equal("app.cpp", from_header[0], "and the source from the header");
	should::is_equal_true(std::ranges::find(from_header, "app.ixx") != from_header.end(),
	                      "module interfaces are also sources");

	should::is_equal_true(app_state::counterpart_names("Makefile").empty(), "no extension, no counterpart");
}

static void should_rank_a_definition_above_a_declaration()
{
	const auto state = std::make_unique<app_state>(platform::executor::immediate());
	auto idx = std::make_shared<cpp::index>();

	idx->update_file(idx->add_file("a.h"), "void f();");
	idx->update_file(idx->add_file("b.cpp"), "void f() {}");
	state->_cpp_index = idx;

	const auto ranked = state->rank_candidates(idx->find("f"));
	should::is_equal(size_t{2}, ranked.size(), "both are candidates");
	should::is_equal_true((ranked[0].flags & cpp::symbol_flag::definition) != 0, "the definition comes first");
}

static void should_track_back_and_forward()
{
	const auto state = std::make_unique<app_state>(platform::executor::immediate());

	should::is_equal(false, state->can_go_back(), "nowhere to go back to at first");
	should::is_equal(false, state->can_go_forward());

	state->go_back(); // reports, and does not reach for an empty stack

	state->_active_item = std::make_shared<index_item>(core::file_path{R"(C:\root\a.cpp)"}, "a.cpp", false, nullptr);
	state->record_location();

	should::is_equal_true(state->can_go_back(), "a jump remembers where it left");
	should::is_equal(false, state->can_go_forward(), "and discards anything that was ahead");
}

static std::unique_ptr<app_state> create_navigation_app(platform::executor executor = platform::executor::immediate())
{
	auto state = std::make_unique<app_state>(std::move(executor));
	state->set_root(std::make_shared<index_item>(core::file_path{R"(C:\navigation-unit-tests)"}, "root", true));
	state->set_focus(view_focus::text);
	return state;
}

static index_item_ptr add_navigation_document(app_state& state, const std::string_view name,
                                              const std::string_view text)
{
	const auto path = core::folder_path{state.root_item()->path.str()}.combine_file(name);
	const auto d = std::make_shared<document>(null_ev, text);
	d->path(path);
	const auto item = std::make_shared<index_item>(path, std::string(path.name().sv()), false, d);
	state.root_item()->children.push_back(item);
	return item;
}

static void should_gate_navigation_to_the_cpp_editor()
{
	const auto state = create_navigation_app();
	const auto item = add_navigation_document(*state, "test.cpp", "void f();");
	state->set_active_item(item);
	auto definition = state->command_menu_item(command_id::nav_go_to_definition);
	auto counterpart = state->command_menu_item(command_id::nav_switch_header_source);
	should::is_equal_true(definition->enable && counterpart->enable, "C++ editor is enabled");
	item->doc->read_only(true);
	should::is_equal_true(definition->enable, "read-only source still supports navigation");

	state->focus_changed(true, state->_files_view.get());
	definition = state->command_menu_item(command_id::nav_go_to_definition);
	should::is_equal(false, definition->enable, "file and search lists do not navigate an invisible caret");
	state->focus_changed(true, state->_doc_view.get());
	state->set_mode(view_mode::markdown_files);
	definition = state->command_menu_item(command_id::nav_go_to_definition);
	should::is_equal(false, definition->enable, "previews have no source caret");
	state->set_active_item(add_navigation_document(*state, "test.txt", "f"));
	counterpart = state->command_menu_item(command_id::nav_switch_header_source);
	should::is_equal(false, counterpart->enable, "plain text is not a source file");
	should::is_equal_true(app_state::counterpart_names("test.txt").empty(), "unsupported extension has no counterpart");
}

static void should_display_navigation_shortcuts_as_named_keys()
{
	for (unsigned int i = 0; i < 12; ++i)
		should::is_equal(std::format("F{}", i + 1),
		                 platform::format_keyboard_accelerator(
							 {{static_cast<platform::key>(std::to_underlying(platform::key::f1) + i), 0}}),
		                 "function key name");
	should::is_equal("ctrl+F12", platform::format_keyboard_accelerator(
									 {{platform::key::f12, platform::keyboard_accelerator_t::control}}));
	should::is_equal("shift+F8", platform::format_keyboard_accelerator(
									 {{platform::key::f8, platform::keyboard_accelerator_t::shift}}));
	should::is_equal("alt+left", platform::format_keyboard_accelerator(
									 {{platform::key::left, platform::keyboard_accelerator_t::alt}}));
	should::is_equal("alt+right", platform::format_keyboard_accelerator(
									  {{platform::key::right, platform::keyboard_accelerator_t::alt}}));
}

class navigation_test_view final : public edit_doc_view
{
public:
	explicit navigation_test_view(app_events& events) : edit_doc_view(events, events.styles(), events) {}

	using doc_view::text_to_client;
};

// Whether a menu's row is a copy of the table's command
static bool is_command(const ui::command_ptr& command, const command_id id)
{
	return command && command->id == command_name(id);
}

static std::vector<ui::command_ptr> ui_command_children(const ui::command_ptr& command)
{
	return command && command->menu ? command->menu() : std::vector<ui::command_ptr>{};
}

static void should_navigate_the_right_clicked_name_without_losing_copy_selection()
{
	const auto state = create_navigation_app();
	const auto caller = add_navigation_document(*state, "caller.cpp", "caf\xC3\xA9 target other");
	const auto target = add_navigation_document(*state, "target.cpp", "void target() {}");
	state->set_active_item(caller);
	state->_cpp_index = std::make_shared<cpp::index>();
	state->reindex_open_documents();
	state->_doc_view = std::make_unique<navigation_test_view>(*state);
	auto* const view = static_cast<navigation_test_view*>(state->_doc_view.get());
	view->set_buffer(caller->doc, highlight_for(caller->doc));
	stub_measure_context measure;
	static_cast<ui::element&>(*view).layout(measure, {0, 0, 480, 320});
	headless_control_fixture controls{*view, [&](const bool focused, ui::control* const child)
	{ state->focus_changed(focused, child); }};
	caller->doc->select(caller->doc->all());
	const auto selected = caller->doc->selection();
	const auto point = view->text_to_client({7, 0});
	controls.input->context_menu(point);
	const auto menu = controls.host.last_menu;
	should::is_equal(static_cast<int>(view_focus::text), static_cast<int>(state->_focus),
	                 "right-click focuses its pane through the view policy");
	should::is_equal(selected.start.x, caller->doc->selection().start.x, "copy selection start retained");
	should::is_equal(selected.end.x, caller->doc->selection().end.x, "copy selection end retained");
	const auto lookup = [&](const command_id id) -> ui::command_ptr
	{
		for (const auto& command : menu)
		{
			if (is_command(command, id)) return command;
			if (!command) continue;
			for (const auto& button : command->buttons)
				if (is_command(button, id)) return button;
		}
		should::is_equal_true(false, "menu command exists");
		return {};
	};
	should::is_equal_true(!menu.empty() && menu.front() && menu.front()->buttons.size() == 3 &&
	                          is_command(menu.front()->buttons[0], command_id::edit_cut) &&
	                          is_command(menu.front()->buttons[2], command_id::edit_paste),
	                      "Cut, Copy and Paste come first, one row of buttons");
	should::is_equal(static_cast<int>(platform::key::f12),
	                 static_cast<int>(lookup(command_id::nav_go_to_definition)->accelerators.front().key),
	                 "popup retains the command binding");
	(void)lookup(command_id::nav_switch_header_source);
	(void)lookup(command_id::edit_copy);
	(void)lookup(command_id::edit_undo);
	(void)lookup(command_id::edit_select_all);
	lookup(command_id::nav_go_to_definition)->invoke();
	should::is_equal_true(state->active_item() == target, "clicked name wins over the caret at selection end");
	should::is_equal("target", target->doc->copy(), "definition selected");
	should::is_equal(7, state->_back.back().column, "history uses the clicked UTF-8 byte offset");

	state->set_active_item(caller);
	caller->doc->select(text_location{1, 0});
	controls.input->context_menu(view->text_to_client({7, 0}));
	should::is_equal(7, caller->doc->cursor_pos().x, "click outside selection moves to the UTF-8 byte target");
	controls.input->context_menu(view->text_to_client(caller->doc->cursor_pos()));
	const auto keyboard_menu = controls.host.last_menu;
	const auto keyboard_definition = std::ranges::find_if(keyboard_menu, [](const ui::command_ptr& command)
	{ return is_command(command, command_id::nav_go_to_definition); });
	should::is_equal_true(keyboard_definition != keyboard_menu.end(), "keyboard popup also offers navigation");
	if (keyboard_definition != keyboard_menu.end()) (*keyboard_definition)->invoke();
	should::is_equal_true(state->active_item() == target, "keyboard popup uses the current caret");

	// Dimmed, each says what is missing
	state->set_focus(view_focus::list);
	should::is_equal("Only in the text editor", state->disabled_reason(command_id::nav_go_to_definition),
	                 "a C or C++ source on screen waits for the keyboard in the editor");
	state->set_focus(view_focus::text);
	should::is_equal("The clipboard holds no text", state->disabled_reason(command_id::edit_paste),
	                 "and the editor, which takes text, for text to paste");
	state->set_focus(view_focus::list);
	should::is_equal("Nothing here takes text", state->disabled_reason(command_id::edit_paste),
	                 "which the folder browser does not take");
}

static void should_cycle_definitions_without_reranking_the_destination_first()
{
	const auto state = create_navigation_app();
	const auto a = add_navigation_document(*state, "a.cpp", "void f() {}");
	const auto b = add_navigation_document(*state, "b.cpp", "void f() {}");
	const auto c = add_navigation_document(*state, "c.cpp", "void f() {}\nvoid g() { f(); }");
	state->set_active_item(c);
	c->doc->select(text_location{11, 1});
	state->_cpp_index = std::make_shared<cpp::index>();
	state->go_to_definition();
	should::is_equal_true(state->active_item() == c && state->doc()->cursor_pos().y == 0, "current file wins first");
	state->go_to_definition();
	should::is_equal_true(state->active_item() == a, "next candidate");
	state->go_to_definition();
	should::is_equal_true(state->active_item() == b, "third candidate does not repeat the current file");
	state->go_to_definition();
	should::is_equal_true(state->active_item() == c, "cycle wraps");
	c->doc->select(text_location{11, 1});
	state->go_to_definition();
	should::is_equal_true(state->active_item() == c && state->doc()->cursor_pos().y == 0,
	                      "moving the caret starts a fresh lookup");
	should::is_equal_true(state->message_bar_text().contains("1 of 3") &&
	                          state->message_bar_text().contains("press F12 for the next"),
	                      "the message names the key for the next, however Go to Definition was reached");
}

// A qualified name means what its qualifier's scope declares, so std::string never lands on some other string in the
// folder, and after . or -> a member of what it is reached through is meant rather than a free function of the same
// name
static void should_follow_a_qualified_name_to_its_scope()
{
	const auto state = create_navigation_app();
	const auto header = add_navigation_document(
		*state, "json.h",
		"namespace json\n{\n\tstruct value\n\t{\n\t\tstd::string string() const;\n\t\tint size() const;\n\t};\n}\n"
		"int size(int n);\n");
	const auto caller = add_navigation_document(*state, "caller.cpp",
	                                            "#include \"json.h\"\nstd::string s = text();\njson::value v;\n"
	                                            "auto n = v.size();\nauto t = &json::value::string;\n");
	state->set_active_item(caller);
	state->_cpp_index = std::make_shared<cpp::index>();

	caller->doc->select(text_location{7, 1});
	state->go_to_definition();
	should::is_equal_true(state->active_item() == caller, "std::string does not go to json's string");
	should::is_equal("std::string is in the C++ standard library, outside this folder.",
	                 std::string(state->message_bar_text()), "and says where std::string is");

	caller->doc->select(text_location{24, 4});
	state->go_to_definition();
	should::is_equal_true(state->active_item() == header, "json::value::string goes to json's string");
	should::is_equal(4, header->doc->cursor_pos().y, "on the line declaring it");

	state->set_active_item(caller);
	caller->doc->select(text_location{12, 3});
	state->go_to_definition();
	should::is_equal_true(state->active_item() == header, "v.size() goes to the member");
	should::is_equal(5, header->doc->cursor_pos().y, "rather than the free function of the same name");
}

static void should_refresh_unsaved_and_undone_inactive_sources()
{
	const auto state = create_navigation_app();
	const auto header = add_navigation_document(*state, "test.h", "void before();");
	const auto caller = add_navigation_document(*state, "test.cpp", "after");
	state->set_active_item(caller);
	state->_cpp_index = std::make_shared<cpp::index>();
	state->reindex_open_documents();
	{
		undo_group group(header->doc);
		header->doc->replace_text(group, header->doc->all(), "void after();");
	}
	state->go_to_definition();
	should::is_equal_true(state->active_item() == header, "lookup sees an inactive unsaved declaration");
	should::is_equal(size_t{0}, state->_cpp_index->find("before").size(), "old declaration removed");
	header->doc->undo();
	should::is_equal(false, header->doc->is_modified(), "undo reached saved text");
	state->reindex_open_documents();
	should::is_equal(size_t{1}, state->_cpp_index->find("before").size(), "clean undo updates the index");
	should::is_equal(size_t{0}, state->_cpp_index->find("after").size(), "undone declaration removed");
}

static void should_discard_cpp_index_work_for_a_previous_root()
{
	deferred_executor deferred;
	const auto state = create_navigation_app(deferred.executor());
	const auto old = add_navigation_document(*state, "old.cpp", "void old_name();");
	state->set_active_item(old);
	state->record_location();
	state->rebuild_cpp_index();
	state->set_root(std::make_shared<index_item>(core::file_path{R"(C:\another-navigation-root)"}, "next", true));
	state->rebuild_cpp_index();
	deferred.pump();
	should::is_equal_true(!state->_cpp_index, "empty new root cannot receive the previous worker result");
	should::is_equal(false, state->can_go_back(), "old root history is cleared");

	const auto fresh = add_navigation_document(*state, "fresh.cpp", "void initial();");
	state->rebuild_cpp_index();
	{
		undo_group group(fresh->doc);
		fresh->doc->replace_text(group, fresh->doc->all(), "void latest();");
	}
	deferred.pump();
	should::is_equal(size_t{1}, state->_cpp_index->find("latest").size(), "publish merges current unsaved text");
	should::is_equal(size_t{0}, state->_cpp_index->find("initial").size(), "stale snapshot cannot replace edits");
}

static void should_skip_stale_navigation_history_and_clamp_utf8_positions()
{
	const auto state = create_navigation_app();
	const auto a = add_navigation_document(*state, "a.cpp", "caf\xC3\xA9");
	const auto b = add_navigation_document(*state, "b.cpp", "void b();");
	state->set_active_item(b);
	state->_back = {{a->path, 100, 4},
	                {core::folder_path{state->root_item()->path.str()}.combine_file("missing.cpp"), 0, 0}};
	state->set_focus(view_focus::list);
	state->go_back();
	should::is_equal_true(state->active_item() == a, "stale entries are skipped");
	should::is_equal_true(state->_focus == view_focus::text, "history returns focus to the document");
	should::is_equal(0, a->doc->cursor_pos().y, "line clamped after document shrinks");
	should::is_equal(3, a->doc->cursor_pos().x, "column snaps to the UTF-8 leading byte");
	should::is_equal(size_t{1}, state->_forward.size(), "only a successful jump adds forward history");
	state->go_forward();
	should::is_equal_true(state->active_item() == b, "forward restores the destination");
	state->_forward.push_back({core::folder_path{state->root_item()->path.str()}.combine_file("gone.cpp"), 0, 0});
	const auto back_size = state->_back.size();
	state->go_forward();
	should::is_equal(back_size, state->_back.size(), "missing forward target adds no bogus back entry");
}

static void should_prefer_live_sibling_counterparts()
{
	const auto state = create_navigation_app();
	const auto header = add_navigation_document(*state, "test.h", "void f();");
	const auto deleted = add_navigation_document(*state, "test.cpp", "");
	deleted->is_deleted = true;
	const auto sibling = add_navigation_document(*state, "test.cc", "void f() {}");
	state->set_active_item(header);
	state->switch_header_source();
	should::is_equal_true(state->active_item() == sibling, "deleted preferred extension cannot hide a live sibling");
	should::is_equal(size_t{1}, state->_back.size(), "switch records the source position");
}

static void should_navigate_utf16_sources_after_deferred_and_repeated_loads()
{
	const auto scratch = platform::current_directory().combine("tmp");
	if (!platform::exists(scratch)) platform::create_folder(scratch);
	const auto unique = std::chrono::steady_clock::now().time_since_epoch().count();
	const auto path = scratch.combine_file(std::format("cpp-navigation-{}.cpp", unique));
	std::string encoded{"\xFF\xFE", 2};
	for (const auto c : std::string_view("void loaded() {}\r\nvoid other() {}\r\n"))
	{
		encoded += c;
		encoded += '\0';
	}
	write_test_text_file(path, encoded);

	deferred_executor deferred;
	const auto state = create_navigation_app(deferred.executor());
	state->set_root(std::make_shared<index_item>(core::file_path{scratch}, std::string(scratch.name().sv()), true));
	const auto target = std::make_shared<index_item>(path, std::string(path.name().sv()), false);
	state->root_item()->children.push_back(target);
	const auto caller = add_navigation_document(*state, "caller.cpp", "loaded");
	state->set_active_item(caller);
	state->rebuild_cpp_index();
	deferred.pump();
	should::is_equal(size_t{1}, state->_cpp_index->find("loaded").size(), "disk index decodes UTF-16");

	state->go_to_definition();
	deferred.pump();
	should::is_equal_true(state->active_item() == target, "deferred definition opens the target");
	should::is_equal("loaded", target->doc->copy(), "symbol is selected after disk load");
	should::is_equal_true(state->message_bar_text().contains("loaded"),
	                      "load completion retains the navigation description");

	state->set_active_item(caller);
	target->doc.reset();
	state->open_path_and_select(target, 0, 5, 6);
	state->open_path_and_select(target, 1, 5, 5, "latest navigation");
	deferred.pump();
	should::is_equal("other", target->doc->copy(), "newer jump waits for an already pending load");
	should::is_equal(1, target->doc->selection().start.y, "newer jump wins");
	should::is_equal("latest navigation", state->message_bar_text(), "newer description wins too");
	(void)platform::delete_file(path);
}

// ── Pure CMake, Review & DAP integration tests ─────────────────────────────────────────

// clang-format off
constexpr std::string_view sample_presets_json = R"json({
  "version": 3,
  "configurePresets": [
    {
      "name": "base",
      "hidden": true,
      "generator": "Ninja",
      "binaryDir": "${sourceDir}/build/${presetName}"
    },
    {
      "name": "windows",
      "hidden": true,
      "inherits": "base",
      "condition": { "type": "equals", "lhs": "${hostSystemName}", "rhs": "Windows" },
      "cacheVariables": { "CMAKE_C_COMPILER": "cl", "CMAKE_CXX_COMPILER": "cl" }
    },
    {
      "name": "linux",
      "hidden": true,
      "inherits": "base",
      "condition": { "type": "equals", "lhs": "${hostSystemName}", "rhs": "Linux" },
      "cacheVariables": { "CMAKE_C_COMPILER": "gcc", "CMAKE_CXX_COMPILER": "g++" }
    },
    {
      "name": "debug",
      "displayName": "Debug (x64 Windows)",
      "inherits": "windows",
      "cacheVariables": { "CMAKE_BUILD_TYPE": "Debug" }
    },
    {
      "name": "release",
      "displayName": "Release (x64 Windows)",
      "inherits": "windows",
      "cacheVariables": { "CMAKE_BUILD_TYPE": "Release" }
    },
    {
      "name": "linux-debug",
      "displayName": "Debug (x64 Linux)",
      "inherits": "linux",
      "cacheVariables": { "CMAKE_BUILD_TYPE": "Debug" }
    },
    {
      "name": "linux-release",
      "displayName": "Release (x64 Linux)",
      "inherits": "linux",
      "cacheVariables": { "CMAKE_BUILD_TYPE": "Release" }
    }
  ],
  "buildPresets": [
    { "name": "debug", "configurePreset": "debug" },
    { "name": "release", "configurePreset": "release" },
    { "name": "linux-debug", "configurePreset": "linux-debug" },
    { "name": "linux-release", "configurePreset": "linux-release" }
  ],
  "testPresets": [
    { "name": "debug", "configurePreset": "debug" },
    { "name": "debug-checks", "displayName": "Debug Checks", "configurePreset": "debug" },
    { "name": "release", "configurePreset": "release" },
    { "name": "linux-debug", "configurePreset": "linux-debug" }
  ]
})json";
// clang-format on

static void write_fake_file_api_reply(const core::file_path& binary_dir, const std::string_view target_name,
                                      const std::string_view target_type, const std::string_view artifact_rel,
                                      const std::string_view config_name = "Debug")
{
	auto dir = core::folder_path{binary_dir.str()};
	for (const auto part : {".cmake", "api", "v1", "reply"})
	{
		dir = dir.combine(part);
		platform::create_folder(dir);
	}
	write_test_text_file(
		dir.combine_file("index-2026-12-10T00-00-00-0001.json"),
		R"json({"objects":[{"kind":"codemodel","version":{"major":2,"minor":6},"jsonFile":"codemodel-v2-test.json"}]})json");
	write_test_text_file(
		dir.combine_file("codemodel-v2-test.json"),
		std::format(
			R"json({{"configurations":[{{"name":"{}","targets":[{{"name":"{}","jsonFile":"target-{}.json"}}]}}]}})json",
			config_name, target_name, target_name));
	write_test_text_file(
		dir.combine_file(std::format("target-{}.json", target_name)),
		std::format(
			R"json({{"name":"{}","type":"{}","paths":{{"source":".","build":"."}},"artifacts":[{{"path":"{}"}}]}})json",
			target_name, target_type, artifact_rel));
}

static void should_parse_cmake_presets_and_conditions()
{
	const core::file_path root{R"(C:\work\sample)"};
	const auto win = cmake::parse_presets_json(root, sample_presets_json, {}, "Windows");
	should::is_equal_true(win.valid && win.has_presets, "valid CMakePresets project");
	should::is_equal(size_t{2}, win.configure_presets.size(), "only Windows visible presets");
	should::is_equal("debug", win.configure_presets[0].name, "debug preset kept");
	should::is_equal("release", win.configure_presets[1].name, "release preset kept");
	should::is_equal("Ninja", win.configure_presets[0].generator, "generator inherited from hidden base");
	should::is_equal_true(win.configure_presets[0].needs_msvc_env("Windows"), "Ninja + cl needs MSVC env on Windows");
	should::is_equal(size_t{2}, win.test_presets_for("debug").size(),
	                 "debug has both debug and debug-checks test presets");

	const auto lin = cmake::parse_presets_json(root, sample_presets_json, {}, "Linux");
	should::is_equal(size_t{2}, lin.configure_presets.size(), "only Linux visible presets");
	should::is_equal("linux-debug", lin.configure_presets[0].name);
	should::is_equal(false, lin.configure_presets[0].needs_msvc_env("Linux"), "Linux never needs MSVC env");

	// Visual Studio vendor.hostOS filters presets when no explicit condition is written (as in libdesktop)
	const std::string_view vendor_only = R"json({
		"version": 3,
		"configurePresets": [
			{"name":"win-only","generator":"Ninja","vendor":{"microsoft.com/VisualStudioSettings/CMake/1.0":{"hostOS":["Windows"]}}}
		]
	})json";
	should::is_equal(size_t{1}, cmake::parse_presets_json(root, vendor_only, {}, "Windows").configure_presets.size(),
	                 "vendor hostOS matches Windows");
	should::is_equal(size_t{0}, cmake::parse_presets_json(root, vendor_only, {}, "Linux").configure_presets.size(),
	                 "vendor hostOS excludes Linux");

	// User presets extend repo presets
	const std::string_view user_json = R"json({
		"version": 3,
		"configurePresets": [
			{"name":"local-asan","inherits":"debug","displayName":"Local ASan"}
		]
	})json";
	const auto merged = cmake::parse_presets_json(root, sample_presets_json, user_json, "Windows");
	should::is_equal(size_t{3}, merged.configure_presets.size(), "CMakeUserPresets merges with CMakePresets");
	should::is_equal("Ninja", merged.find_configure("local-asan")->generator, "user preset inherits from repo preset");

	// Plain CMakeLists.txt without CMakePresets.json synthesizes Debug and Release
	const auto fallback_root = create_temp_test_root();
	write_test_text_file(core::folder_path{fallback_root.str()}.combine_file("CMakeLists.txt"),
	                     "cmake_minimum_required(VERSION 3.21)\nproject(plain)\n");
	const auto plain = cmake::discover_project(fallback_root, "Linux");
	should::is_equal_true(plain.valid && !plain.has_presets && plain.has_cmakelists, "fallback CMakeLists.txt");
	should::is_equal(size_t{2}, plain.configure_presets.size(), "synthesized Debug and Release");
	should::is_equal_true(plain.configure_presets[0].synthetic, "marked synthetic");
	remove_test_root(fallback_root);
}

static void should_read_cmake_file_api_targets_and_includes()
{
	const auto root = create_temp_test_root();
	const auto bin = core::folder_path{root.str()}.combine("build").combine("debug");
	platform::create_folder(core::folder_path{root.str()}.combine("build"));
	platform::create_folder(bin);

	should::is_equal_true(cmake::ensure_file_api_query(core::file_path{bin}), "File API query written");
	should::is_equal_true(platform::exists(
							  bin.combine(".cmake").combine("api").combine("v1").combine("query").combine_file(
								  "codemodel-v2")),
	                      "codemodel-v2 query exists");

	write_fake_file_api_reply(core::file_path{bin}, "demo", "EXECUTABLE", "../../exe/demo.exe", "Debug");
	const auto targets = cmake::read_file_api_targets(core::file_path{bin}, "Debug");
	should::is_equal(size_t{1}, targets.size(), "one target read from codemodel-v2");
	should::is_equal("demo", targets[0].name);
	should::is_equal_true(targets[0].is_runnable(), "EXECUTABLE with artifact is runnable");
	should::is_equal_true(targets[0].artifact_path.contains("demo.exe"), "artifact path resolved");

	// compile_commands.json include extraction + #include directive parsing
	const auto incs = cmake::parse_compile_commands_includes(R"json([
		{"directory": "C:/work/build/debug", "command": "cl.exe /IC:/work/include -I../libdesktop/include -isystem C:/ext/inc main.cpp"}
	])json");
	should::is_equal(size_t{3}, incs.size(), "extracted /I, -I and -isystem include dirs");

	const auto inc_q = cmake::parse_include_directive("  #include \"foo/bar.h\" // comment");
	should::is_equal_true(inc_q && inc_q->name == "foo/bar.h" && !inc_q->angled, "quoted include parsed");
	const auto inc_a = cmake::parse_include_directive("#include <libdesktop/core.h>");
	should::is_equal_true(inc_a && inc_a->name == "libdesktop/core.h" && inc_a->angled, "angled include parsed");

	remove_test_root(root);
}

// What the agent changed is read against HEAD, then against a checkpoint: each file analysed, what needs eyes first,
// a file marked reviewed back in the queue once it changes again, and the notes handed back as a prompt
static void should_review_changes_since_the_checkpoint()
{
	const auto root = create_temp_test_root();
	platform::create_folder(core::folder_path{root.str()}.combine(".git"));
	const auto a = core::folder_path{root.str()}.combine_file("a.cpp");
	const auto b = core::folder_path{root.str()}.combine_file("b.cpp");
	const std::string a_head = "int parse(const char* s)\n{\n\treturn std::stoi(s);\n}\n";
	write_test_text_file(a, "int parse(const char* s)\n{\n\ttry\n\t{\n\t\treturn std::stoi(s);\n\t}\n\tcatch (...)\n"
	                        "\t{\n\t}\n\treturn 0;\n}\n");
	write_test_text_file(b, "int b = 2;\n");

	const auto state = create_test_app();
	state->spawn_git = refuse_spawn;
	state->_git_searched = true;
	state->_git_path = core::file_path{"git"};
	// HEAD's texts, as git cat-file --batch gives them
	const std::map<std::string, std::string> head{{"a.cpp", a_head}, {"b.cpp", "int b = 1;\n"}};
	std::vector<std::string> revs;
	state->open_object_reader = [&](const core::file_path&, const core::file_path&) -> trends::object_reader
	{
		return [&](const std::string_view rev, const std::string_view path) -> std::optional<std::string>
		{
			revs.emplace_back(rev);
			const auto it = head.find(std::string(path));
			return it == head.end() ? std::nullopt : std::optional<std::string>(it->second);
		};
	};
	state->refresh_index(root);

	git::status st;
	st.branch = "main";
	st.head_oid = "1111111111111111111111111111111111111111";
	st.changed = 2;
	st.files = {{"a.cpp", 'M', 8, 1}, {"b.cpp", 'M', 1, 1}};
	st.finish();
	state->on_git_status(root, st);
	state->rebuild_review();

	should::is_equal_true(state->_review && state->_review->files.size() == 2, "both changed files are reviewed");
	should::is_equal_true(!revs.empty() && revs.front() == "HEAD", "against HEAD before a checkpoint");
	const auto* entry = state->review_entry(a);
	should::is_equal_true(entry && entry->has_findings(), "a swallowed error needs eyes");
	should::is_equal_true(state->_review->files.front().path == a, "and comes first");
	should::is_equal_true(state->has_findings(), "which Next Finding goes to");

	state->toggle_changes_panel();
	should::is_equal_true(state->_changes_panel, "the Review queue opens");
	should::is_equal(2, state->_changes_view->total_files(), "listing both files");
	should::is_equal(1, state->_changes_view->group_count(review::group::needs_eyes), "one needing eyes");
	should::is_equal(1, state->_changes_view->group_count(review::group::skim), "and one to skim");
	should::is_equal(size_t{2}, state->all_changed_files().size(), "both in the queue's order");

	// Marked reviewed as it is now; changed again, it is back in the queue
	state->toggle_file_reviewed(b);
	should::is_equal_true(state->is_file_reviewed(b), "b marked reviewed");
	write_test_text_file(b, "int b = 3;\n");
	state->rebuild_review();
	should::is_equal(false, state->is_file_reviewed(b), "a file changed again is back in the queue");

	// A checkpoint takes what is on disk now as the baseline
	state->set_checkpoint();
	should::is_equal_true(state->_checkpoint.has_value(), "the checkpoint is set");
	state->rebuild_review();
	should::is_equal_true(state->_review && state->_review->files.empty(), "nothing changed since the checkpoint");
	should::is_equal_true(state->baseline_label().starts_with("the checkpoint"), "which the queue names");

	// The agent's next turn is all that shows
	write_test_text_file(b, "int b = 3;\nint c = 4;\n");
	state->rebuild_review();
	should::is_equal_true(state->_review && state->_review->files.size() == 1, "only what changed after it");
	should::is_equal_true(state->is_review_changed_line(b, 1) && !state->is_review_changed_line(b, 0),
	                      "the line it added is marked, the one before is not");

	// A note and the findings left go back to the agent as a prompt
	state->_notes.push_back({b, "b.cpp", 1, "Name the constant", "int c = 4;"});
	const auto prompt = review::make_prompt(state->_notes, *state->_review, state->baseline_label(), {});
	should::is_equal_true(prompt.contains("b.cpp:2 - Name the constant") && prompt.contains("> int c = 4;"),
	                      "the note, its place and its line");

	state->clear_checkpoint();
	state->rebuild_review();
	should::is_equal_true(state->_review && state->_review->files.size() == 2, "cleared, HEAD is the baseline again");

	// Live-reload marks changed lines in gutter and clears them once edited locally
	state->load_doc(find_test_item(state->root_item(), a));
	state->_reloaded_lines[a.str()] = {0};
	should::is_equal_true(state->is_reloaded_changed_line(a, 0), "reloaded line marked");
	{
		undo_group ug(state->doc());
		state->doc()->insert_text(ug, {0, 0}, "// edit\n");
	}
	should::is_equal(false, state->is_reloaded_changed_line(a, 0), "local edit clears reload marker");

	remove_test_root(root);
}

// A folder whose a.cpp swallows an error the review finds, and whose b.cpp changed with nothing found, reviewed
// against the texts HEAD gave them
struct review_with_a_finding
{
	core::file_path root = create_temp_test_root();
	core::file_path a = core::folder_path{root.str()}.combine_file("a.cpp");
	core::file_path b = core::folder_path{root.str()}.combine_file("b.cpp");
	std::string a_now = "int parse(const char* s)\n{\n\ttry\n\t{\n\t\treturn std::stoi(s);\n\t}\n\tcatch (...)\n"
						"\t{\n\t}\n\treturn 0;\n}\n";
	std::map<std::string, std::string> head{{"a.cpp", "int parse(const char* s)\n{\n\treturn std::stoi(s);\n}\n"},
	                                        {"b.cpp", "int b = 1;\n"}};
	std::unique_ptr<app_state> state = create_test_app();
	int line = -1;

	review_with_a_finding()
	{
		platform::create_folder(core::folder_path{root.str()}.combine(".git"));
		write_test_text_file(a, a_now);
		write_test_text_file(b, "int b = 2;\n");
		state->spawn_git = refuse_spawn;
		state->_git_searched = true;
		state->_git_path = core::file_path{"git"};
		state->open_object_reader = [this](const core::file_path&, const core::file_path&) -> trends::object_reader
		{
			return [this](const std::string_view, const std::string_view path) -> std::optional<std::string>
			{
				const auto it = head.find(std::string(path));
				return it == head.end() ? std::nullopt : std::optional<std::string>(it->second);
			};
		};
		state->refresh_index(root);
		git::status st;
		st.branch = "main";
		st.head_oid = "1111111111111111111111111111111111111111";
		st.changed = 2;
		st.files = {{"a.cpp", 'M', 8, 1}, {"b.cpp", 'M', 1, 1}};
		st.finish();
		state->on_git_status(root, st);
		state->rebuild_review();
		if (const auto* entry = state->review_entry(a))
			for (const auto& s : entry->report.signals)
				if (s.kind == review::signal_kind::error_swallowed) line = s.line;
	}

	~review_with_a_finding()
	{
		state.reset();
		remove_test_root(root);
	}
};

// A finding chosen opens in the editor with why it needs a look on a row over its line - no part of the text - which
// shows wherever the file does until Escape, or its dot in the gutter, takes it away
static void should_show_why_a_finding_needs_a_look_over_its_line()
{
	review_with_a_finding fixture;
	const auto& state = fixture.state;
	const auto& a = fixture.a;
	const auto line = fixture.line;
	should::is_equal_true(line >= 0, "the empty catch is a finding");
	if (line < 0) return;

	state->open_finding(a, line);
	should::is_equal_true(state->active_item() && state->active_item()->path == a, "the finding opens in the editor");
	should::is_equal(line, state->doc()->cursor_pos().y, "at its line");
	const auto& rows = state->_doc_view->annotations();
	should::is_equal_true(!rows.empty() && rows.front().line == line && rows.front().text.starts_with("Needs eyes: ") &&
	                          rows.front().text.contains(review::why(review::signal_kind::error_swallowed)),
	                      "with what was found and why it needs a look over the line");
	should::is_equal(fixture.a_now, state->doc()->str(), "which is no part of the text");

	state->load_doc(find_test_item(state->root_item(), fixture.b));
	should::is_equal_true(state->_doc_view->annotations().empty(), "another file shows none");
	state->load_doc(find_test_item(state->root_item(), a));
	should::is_equal(false, state->_doc_view->annotations().empty(), "and the finding's file shows it again");

	state->set_focus(view_focus::text);
	state->on_escape();
	should::is_equal_true(state->_doc_view->annotations().empty(), "Escape takes it away");
	const auto hooks = state->make_view_hooks();
	hooks.on_finding_click(line);
	should::is_equal(false, state->_doc_view->annotations().empty(), "its dot in the gutter shows it");
	hooks.on_finding_click(line);
	should::is_equal_true(state->_doc_view->annotations().empty(), "and pressed again, takes it away");
}

// Back returns to the place before the last move - the document, its line, the sidebar's panel and the row chosen in
// it, and the finding's message over its line - and Forward goes on again
static void should_go_back_to_what_the_sidebar_chose()
{
	review_with_a_finding fixture;
	const auto& state = fixture.state;
	if (fixture.line < 0) return;

	state->set_changes_panel(true);
	state->open_finding(fixture.a, fixture.line);
	state->open_location(fixture.b);
	should::is_equal_true(state->active_item()->path == fixture.b, "the address box went to b");
	should::is_equal_true(state->_doc_view->annotations().empty(), "where no finding is chosen");
	state->set_changes_panel(false);

	state->go_back();
	should::is_equal_true(state->active_item()->path == fixture.a, "Back returns to the finding's file");
	should::is_equal(fixture.line, state->doc()->cursor_pos().y, "at its line");
	should::is_equal_true(state->_changes_panel, "with the Review queue it was chosen in");
	const auto chosen = state->_changes_view->selected_item();
	const auto row = chosen ? chosen->as<change_row>() : nullptr;
	should::is_equal_true(row && row->is_finding && row->line == fixture.line, "the finding's row chosen again");
	should::is_equal(false, state->_doc_view->annotations().empty(), "and its message over its line");

	state->go_forward();
	should::is_equal_true(state->active_item()->path == fixture.b, "Forward goes on to b again");
	should::is_equal(false, state->can_go_forward(), "and there is nothing further");
}

// /audit: each commit read against its first parent, as the review would have read it before the next was made
static void should_review_each_commit_against_its_parent()
{
	const auto newer = std::string(40, 'b');
	const auto older = std::string(40, 'a');
	const auto history = git::parse_history(std::format("@{}\t1765000000\tagent\tHandle bad numbers\n"
	                                                    "7\t1\tsrc/parse.cpp\n"
	                                                    "\n"
	                                                    "@{}\t1764900000\tagent\tAdd the parser\n"
	                                                    "4\t0\tsrc/parse.cpp\n",
	                                                    newer, older),
	                                        core::file_path{R"(C:\repo)"}, "repo");
	const std::string first = "int parse(const char* s)\n{\n\treturn std::stoi(s);\n}\n";
	const std::string second = "int parse(const char* s)\n{\n\ttry\n\t{\n\t\treturn std::stoi(s);\n\t}\n"
							   "\tcatch (...)\n\t{\n\t}\n\treturn 0;\n}\n";
	std::vector<std::string> asked;
	const trends::object_reader read = [&](const std::string_view rev, const std::string_view path)
	{
		asked.push_back(std::format("{}:{}", rev.substr(0, 1), path));
		if (path != "src/parse.cpp") return std::optional<std::string>{};
		if (rev.starts_with(newer.substr(0, 12)) && !rev.ends_with('^')) return std::optional(second);
		if (rev.starts_with(older.substr(0, 12)) && !rev.ends_with('^')) return std::optional(first);
		if (rev.starts_with(newer.substr(0, 12))) return std::optional(first);
		return std::optional<std::string>{};
	};

	const auto reviews = review::review_commits(history, read, {});
	should::is_equal(size_t{2}, reviews.size(), "each commit reviewed");
	const auto& latest = reviews.front();
	should::is_equal("Handle bad numbers", latest.subject, "newest first");
	should::is_equal_true(latest.result.files.size() == 1 &&
	                          std::ranges::any_of(latest.result.files.front().report.signals,
	                                              [](const review::signal& s)
	{ return s.kind == review::signal_kind::error_swallowed; }),
	                      "the swallowed error the commit brought in");
	should::is_equal_true(reviews.back().result.files.size() == 1 && reviews.back().result.files.front().is_new,
	                      "and the file the first commit added, against no parent");
	const auto report = review::audit_markdown(reviews, "C:\\repo", 1, 0.5);
	should::is_equal_true(report.contains("| `error_swallowed` | 1 |") && report.contains("Handle bad numbers"),
	                      "the report counts it and names the commit");
	const auto lines = review::audit_json_lines(reviews);
	should::is_equal_true(lines.contains("\"kind\":\"error_swallowed\"") &&
	                          lines.contains("\"path\":\"src/parse.cpp\""),
	                      "and a line of JSON a finding");
	should::is_equal(size_t{1},
	                 review::review_commits(history, read, {}, {.roots = {older}, .tests_referencing = {}}).size(),
	                 "a root commit has no parent to read against, and is passed over");
}

// A dependency the change adds is listed for a skim, and its registry is asked about it only once the user says so
static void should_flag_a_dependency_its_registry_does_not_know()
{
	const auto root = create_temp_test_root();
	platform::create_folder(core::folder_path{root.str()}.combine(".git"));
	const auto manifest = core::folder_path{root.str()}.combine_file("Cargo.toml");
	const std::string head = "[package]\nname = \"demo\"\n\n[dependencies]\nserde = \"1\"\n";
	write_test_text_file(manifest, head + "serde-jsonn = \"0.1\"\n");

	const auto state = create_test_app();
	state->_git_searched = true;
	state->_git_path = core::file_path{"git"};
	state->open_object_reader = [&](const core::file_path&, const core::file_path&) -> trends::object_reader
	{
		return [&](std::string_view, const std::string_view path) -> std::optional<std::string>
		{
			return path == "Cargo.toml" ? std::optional<std::string>(head) : std::nullopt;
		};
	};
	std::vector<std::string> asked;
	state->check_dependency_online = [&](deps::ecosystem, const std::string_view name)
	{
		asked.emplace_back(name);
		deps::verdict v;
		v.checked = true;
		v.exists = false;
		return v;
	};
	state->refresh_index(root);

	git::status st;
	st.branch = "main";
	st.head_oid = "2222222222222222222222222222222222222222";
	st.changed = 1;
	st.files = {{"Cargo.toml", 'M', 1, 0}};
	st.finish();
	state->on_git_status(root, st);
	state->rebuild_review();

	const auto* entry = state->review_entry(manifest);
	should::is_equal_true(entry && entry->new_dependencies.size() == 1 &&
	                          entry->new_dependencies.front().name == "serde-jsonn",
	                      "the dependency the change adds");
	should::is_equal_true(asked.empty(), "no registry is asked until the user turns it on");
	should::is_equal(false, entry && entry->has_findings(), "and added alone, it is for a skim");

	state->set_check_dependencies_online(true);
	should::is_equal_true(asked.size() == 1 && asked.front() == "serde-jsonn", "then its registry is asked, once");
	entry = state->review_entry(manifest);
	should::is_equal_true(entry && entry->has_findings() && entry->worst == review::level::warning,
	                      "and a name the registry does not know needs eyes");
	state->rebuild_review();
	should::is_equal(size_t{1}, asked.size(), "the answer is kept for the session");
	entry = state->review_entry(manifest);
	should::is_equal_true(entry && entry->worst == review::level::warning, "and applied to the next review");

	remove_test_root(root);
}

static void should_resolve_includes_via_compile_commands_on_f12()
{
	const auto root = create_temp_test_root();
	const auto ext_inc = create_temp_test_root();
	const auto ext_sub = core::folder_path{ext_inc.str()}.combine("ext");
	platform::create_folder(ext_sub);
	const auto ext_hdr = ext_sub.combine_file("widget.h");
	write_test_text_file(ext_hdr, "namespace ext { struct SuperWidget {}; }\n");

	const auto main_cpp = core::folder_path{root.str()}.combine_file("main.cpp");
	write_test_text_file(main_cpp, "#include <ext/widget.h>\next::SuperWidget w;\n");

	// A CMake project as a configure left it: its compile_commands.json names the external include folder
	write_test_text_file(core::folder_path{root.str()}.combine_file("CMakeLists.txt"), "project(demo)\n");
	const auto build = core::folder_path{root.str()}.combine("build");
	platform::create_folder(build);
	platform::create_folder(build.combine("debug"));
	auto include = ext_inc.str();
	std::ranges::replace(include, '\\', '/');
	write_test_text_file(
		build.combine("debug").combine_file("compile_commands.json"),
		std::format(R"json([{{"directory": "{0}", "command": "cl.exe -I{0} main.cpp", "file": "main.cpp"}}])json",
	                include));

	const auto state = create_test_app();
	state->refresh_index(root);
	const auto main_item = find_test_item(state->root_item(), main_cpp);
	state->load_doc(main_item);
	state->set_focus(view_focus::text);

	// F12 on #include <ext/widget.h> jumps directly to the external header
	state->doc()->select(text_location{12, 0});
	state->go_to_definition();
	should::is_equal_true(state->active_item() && state->active_item()->path == ext_hdr,
	                      "F12 on #include opens external header via compile_commands.json");

	// F12 on SuperWidget lazily indexes ext/widget.h and jumps to its struct declaration
	state->load_doc(main_item);
	state->set_focus(view_focus::text);
	state->doc()->select(text_location{7, 1}); // inside SuperWidget
	state->go_to_definition();
	should::is_equal_true(state->active_item() && state->active_item()->path == ext_hdr,
	                      "F12 on symbol lazily indexes included external header");

	remove_test_root(ext_inc);
	remove_test_root(root);
}

static void should_keep_every_binding_unique()
{
	const auto state = create_test_app();
	const auto& commands = state->get_commands();
	std::map<std::tuple<platform::key, uint32_t, platform::key, uint32_t>, std::string> seen;

	const auto same = [](const platform::keyboard_accelerator_t& a, const platform::keyboard_accelerator_t& b)
	{
		return a.key == b.key && a.key_state == b.key_state;
	};
	// The command a key runs alone, enabled or not: never a chord's
	const auto alone = [&](const platform::keyboard_accelerator_t& key) -> const command_def*
	{
		const auto found = std::ranges::find_if(commands.defs(), [&](const command_def& def)
		{
			return def.command->chord.key == platform::key::none &&
			       std::ranges::any_of(def.command->accelerators, [&](const auto& a) { return same(a, key); });
		});
		return found == commands.defs().end() ? nullptr : &*found;
	};

	for (const auto& def : commands.defs())
	{
		const auto& c = *def.command;
		for (const auto& binding : c.accelerators)
		{
			const auto [found, added] = seen.emplace(std::tuple{c.chord.key, c.chord.key_state, binding.key,
			                                                    binding.key_state},
			                                         c.text);
			should::is_equal_true(added, std::format("{} is bound to both '{}' and '{}'", ui::accelerator_text(c),
			                                         found->second, c.text));
		}

		if (c.chord.key != platform::key::none)
			should::is_equal_true(!alone(c.chord), std::format("{} starts '{}' and nothing else",
			                                                   rethinkify::format_accelerator(c.chord), c.text));
	}

	const auto check = [&](const auto& self, const std::vector<ui::command_ptr>& items) -> void
	{
		for (const auto& item : items)
		{
			if (!item) continue;
			if (!item->accelerators.empty())
			{
				should::is_equal_true(commands.find(item->id) != nullptr,
				                      std::format("'{}' takes its key from the command table", item->text));
			}
			self(self, ui_command_children(item));
			self(self, item->buttons);
		}
	};
	check(check, state->build_menu());

	const auto bound = [&](const platform::keyboard_accelerator_t binding, const command_id id)
	{
		const auto* def = commands.find(id);
		should::is_equal_true(def && std::ranges::any_of(def->command->accelerators,
		                                                 [&](const auto& b) { return same(b, binding); }),
		                      std::format("{} is {}", platform::format_keyboard_accelerator({binding}),
		                                  def ? def->command->text : std::string("missing")));
	};

	using platform::keyboard_accelerator_t;
	bound({platform::key::f8, rethinkify::key_mod::none}, command_id::review_next_finding);
	bound({platform::key::f8, rethinkify::key_mod::shift}, command_id::review_previous_finding);
	bound({platform::key::n, rethinkify::key_mod::ctrl | rethinkify::key_mod::shift}, command_id::review_add_note);
	bound({platform::key::f3, rethinkify::key_mod::none}, command_id::view_next_result);
	bound({platform::key::g, rethinkify::key_mod::ctrl | rethinkify::key_mod::shift}, command_id::view_toggle_changes);
	bound({platform::key::r, rethinkify::key_mod::ctrl | rethinkify::key_mod::shift}, command_id::view_refresh_folder);
	bound({platform::key::f, rethinkify::key_mod::alt | rethinkify::key_mod::shift}, command_id::edit_format_document);

	bound({platform::key::p, rethinkify::key_mod::ctrl}, command_id::nav_quick_open);
	bound({platform::key::p, rethinkify::key_mod::ctrl | rethinkify::key_mod::shift}, command_id::nav_command_palette);
	bound({platform::key::g, rethinkify::key_mod::ctrl}, command_id::nav_go_to_line);
	bound({platform::key::o, rethinkify::key_mod::ctrl | rethinkify::key_mod::shift}, command_id::nav_go_to_symbol);
	bound({platform::key::t, rethinkify::key_mod::ctrl}, command_id::nav_go_to_workspace_symbol);
	bound({platform::key::f7, rethinkify::key_mod::shift}, command_id::edit_spell_check);
	const auto* tests = commands.find(command_id::help_run_tests);
	should::is_equal_true(tests && tests->command->accelerators.empty(),
	                      "Run Tests is on the menu and in the palette, with no key");
	// A project's console opens from its row, its menu or the palette: no key reaches beyond the window
	for (const auto id :
	     {command_id::project_run, command_id::project_build, command_id::project_test, command_id::project_console})
	{
		const auto* def = commands.find(id);
		should::is_equal_true(def && def->command->accelerators.empty(),
		                      std::format("{} has no key", def ? def->command->text : std::string("missing")));
	}

	if constexpr (platform::alt_activates_menu_bar)
		bound({platform::key::f, rethinkify::key_mod::alt}, command_id::app_menu);
	bound({platform::key::f11, rethinkify::key_mod::none}, command_id::view_full_screen);
	const auto* folder = commands.find(command_id::file_open_folder);
	should::is_equal_true(folder &&
	                          same(folder->command->chord,
	                               rethinkify::accelerator(platform::key::k, rethinkify::key_mod::ctrl)) &&
	                          folder->command->accelerators.size() == 1 &&
	                          same(folder->command->accelerators.front(),
	                               rethinkify::accelerator(platform::key::o, rethinkify::key_mod::ctrl)),
	                      "Ctrl+K Ctrl+O is Open Folder");
	should::is_equal("ctrl+K ctrl+O", folder ? ui::accelerator_text(*folder->command) : std::string{},
	                 "and says so as two keys");
	should::is_equal_true(alone(rethinkify::accelerator(platform::key::o, rethinkify::key_mod::ctrl)) ==
	                          commands.find(command_id::file_open),
	                      "while Ctrl+O alone is still Open File");
	should::is_equal_true(!alone(rethinkify::accelerator(platform::key::k, rethinkify::key_mod::ctrl)),
	                      "and Ctrl+K only starts the chord");
}

// About lists the table's keys as the keyboard reference: a chord as its two keys, a second binding after "or"
static void should_offer_only_newer_stable_releases()
{
	const auto newer = updates::latest_version(200, R"({"tag_name":"v1.10.0"})", "1.9.9");
	const auto same = updates::latest_version(200, R"({"tag_name":"v1.9.9"})", "1.9.9");
	const auto preview = updates::latest_version(200, R"({"tag_name":"v2.0.0","prerelease":true})", "1.9.9");
	const auto missing = updates::latest_version(404, "", "1.9.9");
	should::is_equal_true(newer && *newer == "1.10.0", "version numbers compare numerically");
	should::is_equal_true(same && same->empty(), "the installed version is not an update");
	should::is_equal_true(preview && preview->empty(), "pre-releases are not offered");
	should::is_equal_true(missing && missing->empty(), "no published release is not an update");
	should::is_equal_true(!updates::latest_version(403, "", "1.9.9"), "HTTP failures are reported");
	should::is_equal_true(!updates::latest_version(200, R"({"tag_name":"v1.0"})", "1.9.9"),
	                      "malformed versions are reported");
}

static void should_list_every_key_in_about()
{
	const auto state = create_test_app();
	(void)state->on_about();
	const auto text = state->doc()->str();
	const auto lists = [&text](const std::string_view line)
	{
		return text.contains(line);
	};
	should::is_equal_true(lists("- **ctrl+N** Create a new document\n"), "a key and what it does");
	should::is_equal_true(lists("- **ctrl+K ctrl+O** Open a folder as the workspace\n"), "a chord as its two keys");
	should::is_equal_true(lists("- **ctrl+Z or alt+backspace** Undo the last edit\n"),
	                      "a second binding after the first");
	should::is_equal(false, lists("Run all tests"), "and a command with no key not at all");
}

// ── The window's bars, the workspace, git and quick open ──────────────────────────────

// A window with none behind it, as ImageWalker's tests have one: it lays its host out at its size when asked, as a
// window does, and keeps the menus dropped down from it for the test to choose from. Its host owns it.
class recording_frame final : public ui::null_frame
{
public:
	ui::frame_host& host;
	core::sizei extent{1280, 800};
	std::string shown_title;
	int layouts = 0;
	std::vector<std::vector<ui::command_ptr>> menus;

	explicit recording_frame(ui::frame_host& owner) : host(owner) {}

	std::string title() const override { return shown_title; }
	void title(const std::string_view value) override { shown_title = value; }
	core::sizei client_extent() const override { return extent; }
	void track_menu(core::recti, const std::vector<ui::command_ptr>& commands) override { menus.push_back(commands); }

	void layout() override
	{
		++layouts;
		ui::test::fake_measure_context measure;
		host.on_window_layout(measure, extent, false);
	}
};

static recording_frame& attach_recording_frame(app_state& state)
{
	auto frame = std::make_unique<recording_frame>(state);
	auto& attached = *frame;
	state._frame = std::move(frame);
	state.build_window_content();
	attached.layout();
	return attached;
}

static std::string target_name(const app_state& state)
{
	const auto* repo = state.target_repository();
	return repo ? repo->name : std::string("(none)");
}

static void should_put_the_menus_behind_the_title_bar()
{
	const auto state = create_test_app();
	auto& frame = attach_recording_frame(*state);

	std::vector<ui::element*> parts;
	state->_root_element->visit_children([&](ui::element& e) { parts.push_back(&e); });
	should::is_equal(size_t{3}, parts.size(), "the title bar, the panes and the status bar, and no menu bar");
	should::is_equal_true(parts[0] == state->_title_bar.get() && parts[2] == state->_status_bar.get(), "in that order");
	should::is_equal_true(state->_root_element->bounds == core::recti(frame.extent),
	                      "the resize hit band does not inset the window's layout");

	const auto& wide = state->_title_bar->arrangement();
	should::is_equal_true(wide.leading.get() == state->_history_bar.get(), "Back and Forward lead");
	should::is_equal_true(wide.trailing.get() == state->_actions_bar.get(),
	                      "Search, Review and Explore follow the address");
	should::is_equal_true(std::abs(wide.address.center().x - 640) <= 2, "the address box is centred in the window");
	should::is_equal_true(state->_title_bar->address() == state->_breadcrumbs.get(), "showing breadcrumbs");

	const auto shown = state->_menu_bar->buttons();
	should::is_equal_true(shown.size() == 1 && shown.front().command == state->_menu_command,
	                      "the main menu's button has its own place in the bar");
	should::is_equal_true(state->_caption_bar->buttons().size() == state->_caption_commands.size(),
	                      "apart from the window's own buttons");
	should::is_equal_true(wide.menu.left > wide.trailing_bounds.right && wide.menu.right < wide.caption.left &&
	                          wide.menu.left - wide.trailing_bounds.right < wide.caption.left - wide.menu.right,
	                      "the menu stays with the address tools rather than the window buttons");
	should::is_equal_true(state->_menu_command->icon == icon_index::more, "drawn as \"...\"");
	should::is_equal(platform::alt_activates_menu_bar ? "Settings and more (Alt+F)" : "Settings and more",
	                 state->_menu_command->tooltip_text, "and named as Edge names it");
	should::is_equal_true(state->_menu_command->menu && !state->_menu_command->invoke, "it drops the menu down");

	frame.extent = {560, 400};
	frame.layout();
	should::is_equal_true(state->_title_bar->arrangement().trailing.get() == state->_actions_compact.get(),
	                      "a narrow window keeps Review alone, the menu holding the rest");
	const auto& narrow = state->_title_bar->arrangement();
	should::is_equal_true(!narrow.menu.is_empty() && narrow.menu.left > narrow.address.right &&
	                          narrow.menu.right < narrow.caption.left,
	                      "and keeps \"...\" beside the address");
}

// The divider beside the sidebar is the scrollbar of the panel under the tabs, as Diffractor's sidebar has it: one
// column running the sidebar's whole height, beside the tabs too, which follows the panel the tabs choose
static void should_carry_the_sidebar_scrollbar_in_the_divider()
{
	const auto state = create_test_app();
	(void)attach_recording_frame(*state);

	const auto& split = *state->_panel_element;
	const auto bar = split.bar_rect(split.bounds);
	should::is_equal(bar.width(), state->_files_view->scroll_column(), "the Files panel scrolls by the divider");
	should::is_equal_true(bar.top == split.bounds.top && bar.bottom == split.bounds.bottom,
	                      "which runs the sidebar's whole height");
	should::is_equal(bar.left, state->_sidebar_nav->bounds.right, "the tabs keep clear of it");

	state->set_changes_panel(true);
	should::is_equal(bar.width(), state->_changes_view->scroll_column(), "the Review queue takes the divider over");
	should::is_equal(0, state->_files_view->scroll_column(), "from the Files panel");
}

static void should_dispatch_keys_from_the_command_table()
{
	const auto state = create_test_app();
	(void)attach_recording_frame(*state);

	should::is_equal_true(state->key_down(platform::key::p, {.control = true}), "Ctrl+P is taken");
	should::is_equal_true(state->_address->active(), "and opens quick open");
	should::is_equal_true(state->_title_bar->address() == state->_address->edit(), "in the title bar");

	should::is_equal(false, state->key_down(platform::key::f12, {}), "a disabled command leaves its key alone");

	state->_address->key(platform::key::escape, {});
	should::is_equal(false, state->_address->active(), "Escape closes the box");
	should::is_equal_true(state->_title_bar->address() == state->_breadcrumbs.get(), "and the breadcrumbs come back");

	should::is_equal_true(state->key_down(platform::key::p, {.control = true, .shift = true}), "Ctrl+Shift+P");
	should::is_equal(std::string(">"), state->_address->text(), "opens the box on the commands");
	should::is_equal(false, state->_address->key(platform::key::g, {.control = true}),
	                 "a shortcut typed in the box is not its own");
	should::is_equal_true(state->_address->edit()->traits.forwards_unhandled_keys,
	                      "the edit passes it on, as the window then does");
	should::is_equal_true(state->key_down(platform::key::g, {.control = true}), "to the table");
	should::is_equal(std::string(":"), state->_address->text(), "so Ctrl+G there goes to a line instead");
}

// A menu's text as it shows: its marked letter unmarked and && a single &
static std::string plain_menu_text(const std::string_view text)
{
	std::string result;
	for (size_t i = 0; i < text.size(); ++i)
	{
		if (text[i] == '&' && i + 1 < text.size() && text[i + 1] == '&') ++i;
		else if (text[i] == '&') continue;
		result += text[i];
	}
	return result;
}

// A menu as one line: each entry by its name - a button by its command's, as Reset Zoom rather than 100% - | for a
// separator and [ ] round a row of buttons
static std::string describe_menu(const app_state& state, const std::vector<ui::command_ptr>& items)
{
	const auto name = [](const ui::command_ptr& c)
	{
		return plain_menu_text(c->text);
	};
	const auto button = [&state, &name](const ui::command_ptr& c)
	{
		const auto* def = state.get_commands().find(c->id);
		return def ? plain_menu_text(def->command->text) : name(c);
	};
	std::vector<std::string> parts;
	for (const auto& c : items)
	{
		if (!c) parts.emplace_back("|");
		else if (!c->buttons.empty()) parts.push_back("[" + join(c->buttons, button, ", ") + "]");
		else parts.push_back(name(c));
	}
	return join(parts, [](const std::string& s) { return s; }, ", ");
}

static ui::command_ptr find_command(const std::vector<ui::command_ptr>& items, const command_id id)
{
	for (const auto& c : items)
	{
		if (!c) continue;
		if (is_command(c, id)) return c;
		if (const auto found = find_command(c->buttons, id)) return found;
	}
	return nullptr;
}

// Open Folder sits beside Back/Forward in the title bar, with its menu opening another or recent workspaces
// Navigating, a name the index declares is a link: the pointer over it underlines it and a click goes to the most
// relevant place - from a use to the definition, from a definition to its declaration and back - while the text cannot
// change; Edit gives the text back
static void should_follow_links_and_refuse_edits_while_navigating()
{
	const auto state = create_navigation_app();
	(void)attach_recording_frame(*state);
	const auto header = add_navigation_document(*state, "shape.h", "struct shape\n{\n\tint area() const;\n};\n");
	const auto source = add_navigation_document(
		*state, "shape.cpp",
		"int shape::area() const\n{\n\treturn 1;\n}\nint use(const shape& s) { return s.area(); }\n// the area\n");
	state->set_active_item(source);
	state->_cpp_index = std::make_shared<cpp::index>();
	state->reindex_open_documents();
	state->set_navigating(true);
	const auto view = [&]
	{
		return dynamic_cast<code_edit_view*>(state->_doc_view.get());
	};
	should::is_equal_true(view() && view()->navigating(), "the code view navigates");
	if (!view()) return;

	should::is_equal_true(state->link_at({36, 4}) == std::optional(text_selection{35, 4, 39, 4}),
	                      "a name the index declares is a link");
	should::is_equal(false, state->link_at({28, 4}).has_value(), "a keyword is not");
	should::is_equal(false, state->link_at({8, 5}).has_value(), "nor is a name in a comment");

	view()->layout();
	view()->recalc_vert_scrollbar();
	const auto at = view()->point_of({36, 4});
	const core::pointi over{at.x + view()->font_extent().cx / 2, at.y + view()->font_extent().cy / 2};
	(void)view()->send_event(ui::pointer_move_event{{.loc = over}});
	should::is_equal_true(view()->hovered_link() == std::optional(text_selection{35, 4, 39, 4}),
	                      "the pointer over a link underlines it");
	should::is_equal("Go to function shape::area \xC2\xB7 shape.cpp:1 (1 of 2)", state->_status_bar->text(),
	                 "and the status bar says where a click goes");
	(void)view()->send_event(ui::pointer_down_event{{.loc = over}});
	(void)view()->send_event(ui::pointer_up_event{{.loc = over}});
	should::is_equal_true(state->active_item() == source && state->doc()->cursor_pos().y == 0,
	                      "a click on a use goes to the definition");

	state->follow_link({12, 0});
	should::is_equal_true(state->active_item() == header && state->doc()->cursor_pos().y == 2,
	                      "a definition leads to its declaration");
	state->follow_link({6, 2});
	should::is_equal_true(state->active_item() == source && state->doc()->cursor_pos().y == 0,
	                      "and the declaration back to the definition");

	const auto before = state->doc()->str();
	(void)view()->send_event(ui::text_event{"x"});
	(void)view()->send_event(ui::key_event{platform::key::backspace, {}});
	should::is_equal(before, state->doc()->str(), "typing changes nothing while navigating");
	should::is_equal_true(state->message_bar_text().contains("does not change"), "and the status bar says so");
	should::is_equal(false, state->can_edit_document(), "the edit commands wait for Edit");

	state->set_navigating(false);
	(void)view()->send_event(ui::text_event{"x"});
	should::is_equal_true(state->doc()->str() != before, "Edit gives the text back");
	should::is_equal(false, state->link_at({36, 4}).has_value(), "and its names are names again");
}

// The status bar shows what applies and nothing dimmed: the caret's place and Word Wrap in the code view, the zoom once
// it is not 100%, the file's changes where it has some, and Navigate and Edit - the one in use checked - at its end,
// for any document
static void should_show_in_the_status_bar_only_what_applies()
{
	const auto state = create_navigation_app();
	(void)attach_recording_frame(*state);
	(void)state->refresh_bar_states();
	should::is_equal(false, state->_cursor_command->visible || state->_wrap_command->visible,
	                 "with nothing open there is no caret to report and nothing to wrap");
	{
		undo_group ug(state->doc());
		state->doc()->insert_text(ug, {0, 0}, "draft");
	}
	(void)state->refresh_bar_states();
	should::is_equal_true(state->_cursor_command->visible && state->_wrap_command->visible,
	                      "until the blank document is typed in");

	const auto code = add_navigation_document(*state, "a.cpp", "int a;\n");
	const auto notes = add_navigation_document(*state, "notes.md", "# Notes\n");
	notes->doc->path(notes->path);
	state->set_active_item(code);
	(void)state->refresh_bar_states();
	should::is_equal_true(state->_cursor_command->visible && state->_wrap_command->visible,
	                      "the code view has a caret and wraps");
	should::is_equal(false, state->_zoom_command->visible, "the zoom shows only once it is not 100%");
	should::is_equal(false, state->_diff_toggle_command->visible, "a file with no changes has none to show");
	should::is_equal_true(state->_edit_command->checked && !state->_navigate_command->checked,
	                      "a test edits, and the bar says so");

	state->set_navigating(true);
	state->set_active_item(notes);
	(void)state->refresh_bar_states();
	should::is_equal(false, state->_cursor_command->visible || state->_wrap_command->visible,
	                 "a preview has neither a caret nor a wrap to choose");
	should::is_equal_true(state->_navigate_command->checked && state->_navigate_command->enable,
	                      "and the mode is still there to choose");

	state->on_zoom(app_state::zoom_step, zoom_target::text);
	(void)state->refresh_bar_states();
	should::is_equal_true(state->_zoom_command->visible, "a zoom away from 100% shows");
	const auto shown = state->_status_bar->shown();
	should::is_equal_true(!shown.empty() && shown.back() == state->_mode_bar.get(), "the modes keep the bar's end");
}

// Navigate and Edit keep the line at the top between a preview and its text, though a Markdown preview's headings and
// wrapped paragraphs are taller than the text's rows
static void should_keep_the_place_between_a_preview_and_its_text()
{
	const auto state = create_navigation_app();
	(void)attach_recording_frame(*state);
	std::string text;
	for (int i = 0; i < 160; ++i)
		text += i % 8 == 0 ? std::format("## Part {}\n", i / 8)
		                   : std::format("Line {} {}\n", i, std::string(240, i % 2 ? 'w' : 'm'));
	const auto notes = add_navigation_document(*state, "notes.md", text);
	notes->doc->path(notes->path);
	state->set_navigating(true);
	state->set_active_item(notes);
	auto* preview = dynamic_cast<markdown_doc_view*>(state->_doc_view.get());
	should::is_equal_true(preview != nullptr, "navigating, the Markdown reads as it renders");
	preview->set_scroll_pixel(preview->line_offset(90));
	should::is_equal(90, preview->client_to_line({0, preview->text_top()}), "scrolled to line 90");

	state->set_navigating(false);
	auto* editor = dynamic_cast<code_edit_view*>(state->_doc_view.get());
	should::is_equal_true(editor != nullptr, "editing, its text");
	should::is_equal(90, editor->first_visible_line(), "with the same line at the top");

	editor->scroll_line_to_top(40);
	state->set_navigating(true);
	preview = dynamic_cast<markdown_doc_view*>(state->_doc_view.get());
	should::is_equal(40, preview ? preview->client_to_line({0, preview->text_top()}) : -1,
	                 "and back again, the preview at the line the text showed");
}

static void should_name_the_folder_in_the_status_bar()
{
	const auto state = create_test_app();
	(void)attach_recording_frame(*state);
	const auto nav_buttons = state->_history_bar->buttons();
	const auto visible = std::ranges::count_if(nav_buttons, [](const auto& button) { return button.command->visible; });
	should::is_equal_true(visible == 3 && nav_buttons.back().command == state->_folder_command,
	                      "Open Folder sits beside Back and Forward in the title bar");
	should::is_equal("Open Folder", state->_folder_command->text, "with no folder, how to open one");

	const std::vector<app_state::recent_root_entry> recent{{core::file_path{R"(C:\code\apps)"}, {}},
	                                                       {core::file_path{R"(C:\code\other)"}, {}}};
	state->restore_recent_root_folders(recent);
	state->set_root(std::make_shared<index_item>(core::file_path{R"(C:\code\apps)"}, "apps", true));
	should::is_equal("apps", state->_folder_command->text, "with one, its name");
	should::is_equal(std::format("Open Folder..., |, 1 {}, |, {}, Copy Path, Refresh", spelled(R"(C:\code\other)"),
	                             plain_menu_text(reveal_menu_text())),
	                 describe_menu(*state, state->_folder_command->menu()),
	                 "Open Folder, the folders opened before but the one open, and the folder open itself");

	// Explore's options are its own, over its lenses; the status bar keeps the repository and gives up the editor's
	should::is_equal(false, state->_status_bar_explore_mode, "starts with the editor's status bar");
	state->show_explore(true);
	should::is_equal(true, state->_status_bar_explore_mode, "Explore leaves only the repository in it");
	state->show_explore(false);
	should::is_equal(false, state->_status_bar_explore_mode, "and the editor's come back");
}

static void should_show_update_lightbulb_only_when_newer()
{
	const auto state = create_test_app();
	(void)attach_recording_frame(*state);
	should::is_equal_true(!state->_update_command->visible, "no update at startup");
	state->show_available_update("1.10.0");
	should::is_equal_true(state->_update_command->visible && state->_update_command->enable &&
	                      state->_update_command->tooltip_text.contains("1.10.0"), "new release shows its version");
	state->show_available_update({});
	should::is_equal_true(!state->_update_command->visible, "the current version hides the lightbulb again");
}

static void should_lay_the_main_menu_out_as_chrome_does()
{
	const auto state = create_test_app();
	(void)attach_recording_frame(*state);
	const auto menu = state->_menu_command->menu();

	should::is_equal(std::string(
						 "New File, Open File..., Open Folder..., Open Recent, |, Save, Save As..., Save All, |, "
						 "[Cut, Copy, Paste], |, [Zoom Out, Reset Zoom, Zoom In, Full Screen], |, Find in Files, "
						 "Command Palette..., File, Edit, View, Go, Review, Project, |, Help, Exit"),
	                 describe_menu(*state, menu), "VS Code's commands in groups, as Chrome's menu has them");
	should::is_equal_true(menu.size() <= 24, "few enough rows to fit a small screen");

	const auto submenu = [&](const std::string_view text)
	{
		const auto found = std::ranges::find_if(menu, [&](const ui::command_ptr& c)
		{ return c && plain_menu_text(c->text) == text; });
		return found == menu.end() ? std::vector<ui::command_ptr>{} : ui_command_children(*found);
	};
	should::is_equal(std::string(
						 "Undo, Redo, |, Find..., Find Next, Find Previous, |, Delete, Select All, |, "
						 "Format Document, Reformat JSON, Sort & Remove Duplicates, Calculate Selection, Spell Check"),
	                 describe_menu(*state, submenu("Edit")), "the editor's commands, in Edit");
	should::is_equal(std::string("Back, Forward, |, Go to File..., Go to Symbol in File..., "
	                             "Go to Symbol in Workspace..., Go to Line..., |, Go to Definition, Find References, "
	                             "Switch Header/Source, Go to Test"),
	                 describe_menu(*state, submenu("Go")), "where to go, in Go");
	should::is_equal(std::format("Rename..., New Folder, |, {}, Copy Path, Copy Relative Path, |, Compare with Disk, "
	                             "Reload from Disk, |, Refresh",
	                             plain_menu_text(reveal_menu_text())),
	                 describe_menu(*state, submenu("File")), "what the browser does to a file, in File");
	should::is_equal(std::string("Explore, Sidebar Overview, |, Navigate Mode, Word Wrap"),
	                 describe_menu(*state, submenu("View")), "what the window shows, in View");
	should::is_equal(std::string("Review, Show Changes, |, Next Finding, Previous Finding, Next Changed File, "
	                             "Previous Changed File, Next Change, Previous Change, |, Mark Reviewed and Next, "
	                             "Add Note..., Copy as Prompt, |, Set Checkpoint, Clear Checkpoint, |, "
	                             "Check New Dependencies Online, Refresh Git Status"),
	                 describe_menu(*state, submenu("Review")), "the review, in Review");
	should::is_equal(std::string("Run Project, Build Project, Test Project, Open Console, |, "
	                             "(No project found in this folder)"),
	                 describe_menu(*state, submenu("Project")), "and the document's project, in Project");
	should::is_equal(std::string("About Rethinkify, Check for Updates, Send Crash Reports, Run Tests"),
	                 describe_menu(*state, submenu("Help")), "and Help");

	// Each command in one place: the menu, its submenus and their rows of buttons hold none twice
	std::map<std::string, int> placed;
	const auto count = [&](const auto& self, const std::vector<ui::command_ptr>& items) -> void
	{
		for (const auto& c : items)
		{
			if (!c) continue;
			if (!c->id.empty()) ++placed[c->id];
			self(self, c->buttons);
			self(self, ui_command_children(c));
		}
	};
	count(count, menu);
	for (const auto& [id, times] : placed) should::is_equal(1, times, std::format("{} is in the menu once", id));

	// Each with its symbol and its keys
	const auto check = [&](const auto& self, const std::vector<ui::command_ptr>& items) -> void
	{
		for (const auto& c : items)
		{
			if (!c) continue;
			if (!c->buttons.empty())
			{
				self(self, c->buttons);
				continue;
			}
			should::is_equal_true(c->icon != icon_index::none || is_command(c, command_id::view_zoom_reset),
			                      std::format("'{}' has an icon", c->text));
			if (const auto* def = state->get_commands().find(c->id); def && !def->command->accelerators.empty())
				should::is_equal(ui::accelerator_text(*def->command), ui::accelerator_text(*c),
				                 std::format("'{}' shows its keys", c->text));
		}
	};
	check(check, menu);
	for (const auto* name : {"Edit", "Go", "File", "View", "Review"}) check(check, submenu(name));
	should::is_equal("ctrl+K ctrl+O", ui::accelerator_text(*find_command(menu, command_id::file_open_folder)),
	                 "Open Folder's chord, as two keys");

	// No label shows an ampersand it meant as the marker of its letter
	const auto marks = [&](const auto& self, const std::vector<ui::command_ptr>& items) -> void
	{
		for (const auto& c : items)
		{
			if (!c) continue;
			if (!c->text.contains("&&"))
				should::is_equal_true(ui::parse_mnemonic(c->text).text.find('&') == std::string::npos,
				                      std::format("'{}' shows no '&'", c->text));
			self(self, c->buttons);
			self(self, ui_command_children(c));
		}
	};
	marks(marks, menu);

	// A dimmed item says why, which the drawn menu shows beside it as the pointer rests on it
	should::is_equal("Cu&t", find_command(menu, command_id::edit_cut)->text,
	                 "a button marks its letter as VS Code's Cut does");
	const auto run = find_command(submenu("Project"), command_id::project_run);
	if (run) ui::update_command(*run);
	should::is_equal_true(run && !run->enable &&
	                          run->disabled_reason == "The document is in no project the folder holds",
	                      "Run Project says why it is dimmed");
	const auto clear = find_command(submenu("Review"), command_id::review_clear_checkpoint);
	if (clear) ui::update_command(*clear);
	should::is_equal_true(clear && !clear->enable && clear->disabled_reason == "No checkpoint is set",
	                      "as Clear Checkpoint does");

	// The zoom row: the editor's text, smaller, as it is, larger, and the window full screen
	const auto zoom_label = [&]
	{
		return find_command(state->build_menu(), command_id::view_zoom_reset)->text;
	};
	should::is_equal("100%", zoom_label(), "the editor's text at its usual size");
	find_command(menu, command_id::view_zoom_in)->invoke();
	should::is_equal("108%", zoom_label(), "Zoom In makes it larger");
	find_command(state->build_menu(), command_id::view_zoom_reset)->invoke();
	should::is_equal("100%", zoom_label(), "and the size, chosen, puts it back");
	find_command(menu, command_id::view_full_screen)->invoke();
	should::is_equal_true(state->_full_screen, "Full Screen fills the screen");
	should::is_equal("Exit Full Screen", find_command(state->build_menu(), command_id::view_full_screen)->text,
	                 "and is the way back");
	should::is_equal_true(state->key_down(platform::key::f11, {}) && !state->_full_screen, "as F11 is");

	// Open Recent: the folders opened before, then the files, then the rest in the address box
	const auto folder = create_temp_test_root();
	const auto file = core::folder_path{folder.str()}.combine_file("a.md");
	write_test_text_file(file, "a");
	state->remember_root_folder(folder);
	state->remember_file(file);
	should::is_equal(std::format("1 {}, |, {}, |, More...", folder.str(), file.str()),
	                 describe_menu(*state, submenu("Open Recent")), "folders, files, and more");
	remove_test_root(folder);
}

static void should_open_the_main_menu_with_alt_f()
{
	const auto state = create_test_app();
	auto& frame = attach_recording_frame(*state);
	if constexpr (!platform::alt_activates_menu_bar)
	{
		should::is_equal(false, state->key_down(platform::key::f, {.alt = true}),
		                 "Option+F is left free for text input on macOS");
		return;
	}

	should::is_equal_true(state->key_down(platform::key::f, {.alt = true}), "Alt+F is taken");
	should::is_equal(size_t{1}, frame.menus.size(), "and drops a menu down");
	should::is_equal(describe_menu(*state, state->_menu_command->menu()), describe_menu(*state, frame.menus.back()),
	                 "the one \"...\" drops down");

	(void)state->key_down(platform::key::p, {.control = true});
	should::is_equal_true(state->key_down(platform::key::f, {.alt = true}), "from the address box too");
	should::is_equal(size_t{2}, frame.menus.size(), "where the box passes it on");
	state->_address->cancel();
}

static void should_open_a_folder_with_a_chord()
{
	const auto folder = create_temp_test_root();
	write_test_text_file(core::folder_path{folder.str()}.combine_file("notes.md"), "notes");

	const auto state = create_test_app();
	(void)attach_recording_frame(*state);
	std::vector<std::string> asked;
	auto choice = std::optional<core::file_path>(folder);
	state->pick_folder = [&](core::folder_path& path)
	{
		asked.emplace_back(path.text().sv());
		if (choice) path = core::folder_path{choice->str()};
		return choice.has_value();
	};

	should::is_equal_true(state->key_down(platform::key::k, {.control = true}), "Ctrl+K is taken");
	should::is_equal_true(state->message_bar_text().contains("Waiting for the second key"),
	                      "and waits for the next key");
	should::is_equal_true(state->key_down(platform::key::control, {.control = true}), "Ctrl held is no second key");
	should::is_equal_true(state->key_down(platform::key::k, {.control = true, .repeat = true}), "nor is K repeating");
	should::is_equal_true(asked.empty(), "so nothing has been asked yet");
	should::is_equal_true(state->key_down(platform::key::o, {.control = true}), "Ctrl+O finishes the chord");
	should::is_equal(size_t{1}, asked.size(), "Open Folder asks the picker for a folder");
	should::is_equal(folder.str(), state->root_item()->path.str(), "and makes the one chosen the workspace");
	should::is_equal(folder.str(), state->recent_root_folders().front().str(), "first among the recent folders");
	should::is_equal_true(find_item_recursively(state->root_item(),
	                                            core::folder_path{folder.str()}.combine_file("notes.md")) != nullptr,
	                      "indexed");

	(void)state->key_down(platform::key::k, {.control = true});
	should::is_equal_true(state->key_down(platform::key::x, {}), "any other second key");
	should::is_equal_true(state->message_bar_text().contains("is not a command"), "is no command");
	(void)state->key_down(platform::key::k, {.control = true});
	(void)state->key_down(platform::key::escape, {});
	should::is_equal_true(!state->message_bar_text().contains("Waiting"), "Escape ends a chord");
	(void)state->key_down(platform::key::k, {.control = true});
	state->activate(false);
	should::is_equal_true(!state->message_bar_text().contains("Waiting"),
	                      "as does another application taking the keyboard");
	should::is_equal(false, state->key_down(platform::key::x, {}), "after which a key is a key again");
	should::is_equal(size_t{1}, asked.size(), "and neither ran a command");

	// A picker answered as cancelled, as in an agent session, changes nothing
	choice.reset();
	run_enabled_command(*state, command_id::file_open_folder, "Open Folder");
	should::is_equal(size_t{2}, asked.size(), "the picker was asked");
	should::is_equal(folder.str(), state->root_item()->path.str(), "and the folder stays");
	remove_test_root(folder);
}

static void should_list_the_menu_commands_in_the_palette()
{
	const auto state = create_test_app();
	const auto find = [&](const std::string_view text) -> const ui::completion_items&
	{
		if (!state->_address->active()) state->open_address(nullptr, {});
		state->_address->typed(text);
		return state->_address->list()->items();
	};

	const auto& folder = find(">open folder");
	should::is_equal_true(!folder.empty() && folder.front().text == "Open Folder...", "Open Folder is a command");
	should::is_equal("ctrl+K ctrl+O", folder.front().detail, "with its chord");

	const auto& zoom = find(">reset zoom");
	should::is_equal_true(!zoom.empty() && zoom.front().text == "Reset Zoom", "a row's button is named by the table");

	// What the menu offers now: a command dimmed here, as Set Checkpoint is without git, is left out
	const auto& online = find(">dependencies online");
	should::is_equal(1,
	                 static_cast<int>(std::ranges::count_if(online, [](const ui::completion_item& i)
	{ return i.text == "Review: Check New Dependencies Online"; })),
	                 "a command is listed once, titled by its menu");
	const auto& checkpoint = find(">set checkpoint");
	should::is_equal(false,
	                 std::ranges::any_of(checkpoint, [](const ui::completion_item& i)
	{ return i.text == "Review: Set Checkpoint"; }),
	                 "and one it cannot run now is not");
	state->_address->cancel();
}

static void should_read_git_status_without_writing()
{
	const auto status = git::parse_status("# branch.oid 0123abcd\n"
	                                      "# branch.head main\n"
	                                      "# branch.upstream origin/main\n"
	                                      "# branch.ab +2 -1\n"
	                                      "1 .M N... 100644 100644 100644 aaa bbb src/a.cpp\n"
	                                      "2 R. N... 100644 100644 100644 aaa bbb R100 b.cpp\ta.cpp\n"
	                                      "u UU N... 100644 100644 100644 100644 aaa bbb ccc c.cpp\n"
	                                      "? new.txt\n"
	                                      "? scratch/\n");
	should::is_equal("main", status.branch, "the branch");
	should::is_equal("origin/main", status.upstream, "its upstream");
	should::is_equal(2, status.ahead, "commits ahead");
	should::is_equal(1, status.behind, "and behind");
	should::is_equal(3, status.changed, "changed, renamed and unmerged files");
	should::is_equal(2, status.untracked, "untracked ones");
	should::is_equal(5, status.changes(), "all of them together");
	should::is_equal("(detached)", git::parse_status("# branch.head (detached)\n").branch, "a detached HEAD");

	// Each path, with how it changed
	const auto code = [&](const std::string_view path)
	{
		const auto* f = status.find(path);
		return f ? std::string(1, f->code) : std::string("none");
	};
	should::is_equal("M", code("src/a.cpp"), "a file changed in the working tree");
	should::is_equal("R", code("b.cpp"), "a rename, by its new path");
	should::is_equal("!", code("c.cpp"), "an unmerged file");
	should::is_equal("U", code("new.txt"), "an untracked file");
	should::is_equal("U", code("scratch/inside/notes.txt"), "and anything in an untracked folder");
	should::is_equal("none", code("src/b.cpp"), "and nothing else");
	should::is_equal(5, status.folder({})->files, "the repository holds every change");
	should::is_equal(1, status.folder("src")->files, "and each folder those below it");
	should::is_equal("caf\xC3\xA9 \"x\".txt", git::unquote_path("\"caf\\303\\251 \\\"x\\\".txt\""),
	                 "a path git quotes is read back");

	git::numstat_parser counts;
	counts.line("12\t3\tsrc/a.cpp");
	counts.line("-\t-\tlogo.png");
	should::is_equal(size_t{2}, counts.result().size(), "numstat's lines");
	should::is_equal_true(counts.result()[0].added == 12 && counts.result()[0].removed == 3, "count a file's lines");
	should::is_equal_true(counts.result()[1].added == -1, "and none for a binary file");

	const auto arguments = [](const core::file_path& repo)
	{
		return join(git::status_arguments(repo), [](const std::string& s) { return s; }, " ");
	};
	should::is_equal(std::string("--no-optional-locks -c core.fsmonitor=false -c core.quotePath=false status "
	                             "--porcelain=v2 --branch"),
	                 arguments(rooted_test_folder("repo")), "git writes no index refresh and starts no monitor");
	should::is_equal(std::string("--no-optional-locks -c core.fsmonitor=false -c core.quotePath=false diff HEAD "
	                             "--numstat --no-renames --no-ext-diff --no-textconv --no-color"),
	                 join(git::numstat_arguments(rooted_test_folder("repo")), [](const std::string& s) { return s; },
	                      " "),
	                 "the line counts run no diff tool or conversion a repository configures");
	should::is_equal_true(git::on_windows_drive("/mnt/c/code/apps/dd") && git::on_windows_drive("/mnt/d"),
	                      "a Windows drive as WSL mounts it");
	should::is_equal_true(!git::on_windows_drive("/mnt/data/dd") && !git::on_windows_drive("/mnt/") &&
	                          !git::on_windows_drive("/home/me/dd") && !git::on_windows_drive(R"(C:\code\apps\dd)"),
	                      "is a drive's own mount, and nothing else");
	if constexpr (!core::windows_path_semantics)
		should::is_equal(std::string("--no-optional-locks -c core.fsmonitor=false -c core.quotePath=false -c "
		                             "core.autocrlf=true status --porcelain=v2 --branch"),
		                 arguments(core::file_path{"/mnt/c/code/apps/dd"}),
		                 "where git compares the files with the line endings Git for Windows gave them");

	fake_spawner spawner;
	git::status_runner runner;
	runner.spawn = spawner.function();
	runner.git = core::file_path{R"(C:\tools\git.exe)"};
	std::vector<std::optional<git::status>> answers;
	runner.on_status = [&](const core::file_path&, const std::optional<git::status>& s)
	{
		answers.push_back(s);
	};

	const auto repo = rooted_test_folder("repo");
	runner.queue(repo);
	runner.queue(repo);
	should::is_equal(size_t{1}, spawner.launched.size(), "asked twice while it runs, git runs once");
	spawner.live.back()->say("# branch.head work");
	spawner.live.back()->say("1 .M N... 100644 100644 100644 aaa bbb src/a.cpp");
	spawner.live.back()->say("? x.txt");
	spawner.live.back()->exit_with(0);
	should::is_equal(size_t{2}, spawner.launched.size(), "status answered, the lines are counted");
	should::is_equal_true(spawner.launched.back().contains("--numstat"), "by diff --numstat");
	should::is_equal_true(answers.empty(), "before anything is answered");
	spawner.live.back()->say("3\t1\tsrc/a.cpp");
	spawner.live.back()->exit_with(0);
	should::is_equal(size_t{1}, answers.size(), "its answer");
	should::is_equal("work", answers.front()->branch, "is parsed");
	const auto* counted = answers.front()->find("src/a.cpp");
	should::is_equal_true(counted && counted->added == 3 && counted->removed == 1, "with each file's lines");
	should::is_equal(3, answers.front()->folder("src")->added, "summed into its folders");
	should::is_equal(size_t{3}, spawner.launched.size(), "and then once more, for the second ask");
	spawner.live.back()->exit_with(128);
	should::is_equal_true(answers.size() == 2 && !answers.back().has_value(), "a failure says nothing");

	for (const auto* name : {"a", "b", "c", "d"}) runner.queue(rooted_test_folder(name));
	should::is_equal(git::status_runner::parallel, runner.running(), "a few at a time");
	runner.cancel_all();
	should::is_equal(false, runner.busy(), "and none once the workspace goes");
}

// apps\ holding two repositories - alpha in git, beta with a dd.ps1 of its own - a scratch folder and a file of its own
struct workspace_fixture
{
	core::file_path root;
	core::file_path alpha;
	core::file_path beta;
	std::unique_ptr<app_state> state;

	core::file_path folder(const core::file_path& parent, const std::string_view name) const
	{
		const auto path = core::folder_path{parent.str()}.combine_file(name);
		platform::create_folder(core::folder_path{path.str()});
		return path;
	}

	void file(const core::file_path& folder_path, const std::string_view name, const std::string_view text) const
	{
		write_test_text_file(core::folder_path{folder_path.str()}.combine_file(name), text);
	}

	workspace_fixture()
	{
		root = create_temp_test_root();
		file(root, "AGENTS.md", "# The workspace\n");
		alpha = folder(root, "alpha");
		(void)folder(alpha, ".git");
		file(alpha, ".gitignore", "build/\n");
		file(alpha, "README.md", "# Alpha\n\n## Building\n\n```\n# not a heading\n```\n\n## Testing\n");
		file(alpha, "AGENTS.md", "# Rules\n");
		const auto src = folder(alpha, "src");
		file(src, "app_state.cpp", "int one;\nint two;\nint three;\n");
		file(src, "app_state.h", "#pragma once\n");
		file(folder(alpha, "build"), "generated.cpp", "int g;\n");
		beta = folder(root, "beta");
		file(beta, "CMakeLists.txt", "cmake_minimum_required(VERSION 3.21)\nproject(beta)\n");
		file(beta, "README.md", "# Beta\n");
		file(folder(root, "scratch"), "huge.txt", "scratch\n");

		state = create_test_app();
		state->spawn_git = refuse_spawn;
		state->refresh_index(root);
	}

	~workspace_fixture() { remove_test_root(root); }

	workspace_fixture(const workspace_fixture&) = delete;
	workspace_fixture& operator=(const workspace_fixture&) = delete;

	// What quick open shows for text, as typed
	const ui::completion_items& find(const std::string_view text) const
	{
		if (!state->_address->active()) state->open_address(nullptr, {});
		state->_address->typed(text);
		return state->_address->list()->items();
	}

	void choose(const std::string_view text) const
	{
		(void)find(text);
		state->_address->key(platform::key::enter, {});
	}
};

static void should_open_a_workspace_of_repositories()
{
	workspace_fixture w;
	const auto& state = w.state;

	should::is_equal(std::string("alpha beta"), join(state->_repos, [](const repository& r) { return r.name; }, " "),
	                 "the folders holding .git or CMake files are its projects/repositories");
	const auto scratch = find_item_recursively(state->root_item(),
	                                           core::folder_path{w.root.str()}.combine_file("scratch"));
	should::is_equal_true(scratch && scratch->lazy && scratch->children.empty(),
	                      "a folder that is no repository is listed only when opened");
	state->list_folder(scratch);
	should::is_equal(size_t{1}, scratch->children.size(), "which lists it then");
	should::is_equal_true(!find_item_recursively(state->root_item(),
	                                             core::folder_path{w.alpha.str()}.combine("build").combine_file(
													 "generated.cpp")),
	                      "each repository's .gitignore applies within it");

	// The repository the status bar names is the document's; a file outside every repository is in none
	w.choose("app_state.cpp");
	should::is_equal("alpha", target_name(*state), "the document's repository");
	w.choose("AGENTS.md");
	should::is_equal_true(state->active_item()->path == core::folder_path{w.root.str()}.combine_file("AGENTS.md"),
	                      "the workspace's own file, its shorter path first");
	should::is_equal("(none)", target_name(*state), "is in no repository");

	// Each project the folder holds is found from its manifests, and its console opens in its folder
	const auto beta_project = std::ranges::find_if(state->_projects, [](const projects::project& p)
	{ return p.name == "beta" && p.type == projects::kind::cmake; });
	should::is_equal_true(beta_project != state->_projects.end(), "beta's CMakeLists.txt makes it a CMake project");
	should::is_equal_true(beta_project != state->_projects.end() && !beta_project->build.empty(), "which builds");
	state->open_location(core::folder_path{w.beta.str()}.combine_file("README.md"));
	should::is_equal_true(state->document_project() >= 0 &&
	                          state->_projects[static_cast<size_t>(state->document_project())].name == "beta",
	                      "a document in beta is in its project");
	should::is_equal_true(is_command_enabled(*state, command_id::project_build), "so Build Project is enabled");
	std::vector<std::pair<std::string, std::string>> opened;
	state->open_terminal = [&](const core::folder_path& folder, const std::string_view command, std::string_view)
	{
		opened.emplace_back(std::string(folder.text().sv()), std::string(command));
		return true;
	};
	run_enabled_command(*state, command_id::project_console, "Open Console");
	should::is_equal_true(opened.size() == 1 && opened.front().first == w.beta.str() && opened.front().second.empty(),
	                      "a console opens in beta's folder, running nothing");
	run_enabled_command(*state, command_id::project_build, "Build Project");
	should::is_equal_true(opened.size() == 2 && opened.back().second.contains("cmake"),
	                      "and Build runs its CMake build there");

	// git's answer puts the branch and the changes in columns at the rows' end: the repository's, a folder's totals
	// and each file's lines and how it changed
	git::status status;
	status.branch = "main";
	status.changed = 2;
	status.untracked = 1;
	status.files = {{"src/app_state.cpp", 'M', 10, 2}, {"README.md", 'M', 1, 1}, {"notes.txt", 'U'}};
	status.finish();
	state->on_git_status(w.alpha, status);
	const auto cells = [&](const core::file_path& path)
	{
		return join(state->row_cells(find_item_recursively(state->root_item(), path)),
		            [](const ui::list_cell& c) { return c.text; }, " ");
	};
	should::is_equal("main +11 \xE2\x88\x92"
	                 "3 3",
	                 cells(w.alpha),
	                 "the repository's row: its branch, its lines added and removed, and how many files changed");
	const auto src = core::folder_path{w.alpha.str()}.combine_file("src");
	should::is_equal("+10 \xE2\x88\x92"
	                 "2 ",
	                 cells(src), "a folder's totals, a column left for a mark");
	should::is_equal("+10 \xE2\x88\x92"
	                 "2 ",
	                 cells(core::folder_path{src.str()}.combine_file("app_state.cpp")),
	                 "a file's lines, which say it was modified without an M");
	should::is_equal("", cells(core::folder_path{src.str()}.combine_file("app_state.h")), "an unchanged file none");
	const auto row = find_item_recursively(state->root_item(), w.alpha);
	should::is_equal("alpha", row->name, "and the name is the name alone");
}

// A file's changes against HEAD show in the document pane's place: git's text of HEAD, read with one command, beside
// the document as it is; they follow the document chosen, and Escape goes back to the editor
static void should_show_a_files_changes_beside_head()
{
	workspace_fixture w;
	const auto& state = w.state;
	fake_spawner spawner;
	state->spawn_git = spawner.function();
	state->_git_searched = true;
	state->_git_path = core::file_path{R"(C:\tools\git.exe)"};
	const auto head_read = [&](const std::string_view file) -> fake_process*
	{
		for (auto i = spawner.launched.size(); i-- > 0;)
			if (spawner.launched[i].ends_with(std::format("cat-file -p HEAD:{}", file))) return spawner.live[i];
		return nullptr;
	};

	w.choose("app_state.cpp");
	const auto d = state->doc();
	{
		undo_group ug(d);
		d->replace_text(ug, text_selection{4, 1, 7, 1}, "deux");
	}
	state->set_focus(view_focus::text);
	run_enabled_command(*state, command_id::git_show_changes, "Show Changes");
	should::is_equal_true(state->changes_shown(), "the changes show in the editor's place");
	const auto read = head_read("src/app_state.cpp");
	should::is_equal_true(read != nullptr, "git is asked for HEAD's text of the file, by its path in the repository");
	should::is_equal_true(state->agent_busy().size() == 1, "which an agent waits for");
	for (const auto* line : {"int one;", "int two;", "int three;"}) read->say(line);
	read->exit_with(0);

	const auto& model = state->_diff_view->model();
	should::is_equal_true(model && model->added == 1 && model->removed == 1, "one line replaced by another");
	should::is_equal_true(model->unsaved, "by an edit not yet saved");
	const auto keys = ui::accelerator_text(*state->get_commands().find(command_id::git_next_change)->command);
	should::is_equal(std::format("app_state.cpp: +1 \xE2\x88\x92"
	                             "1 against HEAD; {} for the next change. Escape goes back to the editor.",
	                             keys),
	                 std::string(state->message_bar_text()), "the message says how much changed, and the keys");
	should::is_equal(false, is_command_enabled(*state, command_id::edit_undo), "nothing edits while they show");
	should::is_equal_true(state->agent_busy().empty(), "and the agent's wait is over");

	w.choose("alpha readme");
	const auto readme = head_read("README.md");
	should::is_equal_true(state->changes_shown() && readme, "the changes follow the document chosen");
	readme->exit_with(128);
	should::is_equal_true(state->_diff_view->model()->head_missing, "a file HEAD lacks is all new");

	(void)state->_diff_view->send_event(ui::key_event{platform::key::escape, {}});
	should::is_equal(false, state->changes_shown(), "Escape goes back to the editor");
	should::is_equal(static_cast<int>(view_focus::text), static_cast<int>(state->_focus), "with the keyboard");
}

// The map of changes down the diff view's right edge is its scrollbar, along the window's edge, so it is as wide as a
// bar there must be: the window's resize border takes the outer 9 pixels, and a press beside them reaches the map
static void should_keep_the_changes_map_pressable_beside_the_resize_border()
{
	const auto state = create_test_app();
	const auto view = std::make_unique<diff_view>(*state);
	auto model = std::make_shared<diff_model>();
	for (auto i = 0; i < 400; ++i)
	{
		model->left.push_back(std::format("line {}", i));
		model->right.push_back(i % 50 == 0 ? std::format("changed {}", i) : std::format("line {}", i));
	}
	model->build();
	view->set_model(model);
	stub_measure_context measure;
	static_cast<ui::element&>(*view).layout(measure, {0, 0, 800, 400});
	const auto press = [&](const int x)
	{
		view->send_event(ui::pointer_down_event{{.loc = {x, 395}}});
		view->send_event(ui::pointer_up_event{{.loc = {x, 395}}});
		return view->scroll_offset().y;
	};

	should::is_equal(0, press(800 - 40), "a press on the text does not scroll");
	should::is_equal_true(press(800 - 20) > 0, "a press 20 pixels in from the edge, beside the resize border, does");
}

// A finding shown in a file's changes has why it needs a look over its line, across both sides: a row of its own that
// stands for no line, which the rows below make room for
static void should_say_why_a_finding_needs_a_look_in_the_changes()
{
	const auto state = create_test_app();
	const auto view = std::make_unique<diff_view>(*state);
	auto model = std::make_shared<diff_model>();
	for (auto i = 0; i < 60; ++i)
	{
		model->left.push_back(std::format("line {}", i));
		model->right.push_back(i == 30 ? std::string("changed 30") : std::format("line {}", i));
	}
	model->build();
	view->set_model(model);
	stub_measure_context measure;
	static_cast<ui::element&>(*view).layout(measure, {0, 0, 800, 400});
	view->set_findings({{":31 changed", 30, 2, "Needs eyes: changed \xE2\x80\x94 why it matters"}});
	should::is_equal(-1, view->message_finding(), "no message until a finding is shown");
	should::is_equal_true(view->step_finding(true), "the finding is shown");
	should::is_equal(0, view->message_finding(), "with its message");

	int finding_row = -1;
	for (size_t r = 0; r < model->rows.size(); ++r)
		if (model->rows[r].right == 30) finding_row = static_cast<int>(r);
	std::vector<int> shown;
	for (int y = 0, last = -2; y < 400; ++y)
		if (const auto r = view->row_at({100, y}); r != last) shown.push_back(last = r);
	const auto at = std::ranges::find(shown, finding_row);
	should::is_equal_true(at != shown.end() && at - shown.begin() >= 2 && *(at - 1) == -1 &&
	                          *(at - 2) == finding_row - 1,
	                      "the message's row stands between the line before the finding's and the finding's own");

	view->set_findings({});
	should::is_equal(-1, view->message_finding(), "new findings take the message away");
}

// Writes a file again until its time on disk has moved on from the one read, as a change made elsewhere moves it
static void rewrite_test_file(const core::file_path& path, const std::string_view text, const uint64_t read_time)
{
	write_test_text_file(path, text);
	for (auto attempt = 0; attempt < 50 && platform::file_attributes(path).modified == read_time; ++attempt)
	{
		std::this_thread::sleep_for(std::chrono::milliseconds(20));
		write_test_text_file(path, text);
	}
}

// The watcher reports a folder, and the burst it was part of settles
static void report_disk_change(app_state& state, const core::file_path& folder)
{
	state.folder_changed(core::folder_path{folder.str()});
	state._disk_change_ms -= app_state::disk_settle_ms;
	state.frame_tick();
}

// A file changed on disk while its document is open and unedited is read again, the caret where it was
static void should_read_a_file_changed_on_disk_again_where_it_was()
{
	workspace_fixture w;
	const auto& state = w.state;
	const auto src = core::folder_path{w.alpha.str()}.combine_file("src");
	const auto file = core::folder_path{src.str()}.combine_file("app_state.cpp");
	w.choose("app_state.cpp");
	const auto d = state->doc();
	{
		undo_group ug(d);
		d->replace_text(ug, text_selection{4, 2, 9, 2}, "THREE");
	}
	run_enabled_command(*state, command_id::file_save, "Save");
	d->select(text_selection{4, 1, 7, 1});

	rewrite_test_file(file, "int one;\nint two;\nint three;\nint four;\n", d->disk_modified_time());
	report_disk_change(*state, src);
	should::is_equal("int one;\nint two;\nint three;\nint four;\n", d->str(), "the document is the file as it is now");
	should::is_equal_true(d->selection() == text_selection{4, 1, 7, 1}, "the selection where it was");
	should::is_equal_true(!d->is_modified() && !d->can_undo() && !d->can_redo(),
	                      "nothing to save, and no step taken in the text it replaced to undo or redo");
	should::is_equal("app_state.cpp changed on disk and was read again (+2 / -1 lines).",
	                 std::string(state->message_bar_text()),
	                 "the message bar says why the text changed and counts the changed lines");
	should::is_equal_true(state->is_reloaded_changed_line(file, 3), "the new line is marked in the gutter");
}

// Edits are never thrown away for what is on disk: the document keeps them and says its file changed - whether the
// watcher saw it, or the document is chosen again - and a right-click compares the two, or takes the disk's
static void should_keep_edits_when_their_file_changes_on_disk()
{
	workspace_fixture w;
	const auto& state = w.state;
	const auto src = core::folder_path{w.alpha.str()}.combine_file("src");
	const auto file = core::folder_path{src.str()}.combine_file("app_state.cpp");
	w.choose("app_state.cpp");
	const auto item = state->active_item();
	const auto d = state->doc();
	{
		undo_group ug(d);
		d->replace_text(ug, text_selection{4, 1, 7, 1}, "deux");
	}
	auto questions = 0;
	state->ask_user = [&](std::string_view, uint32_t)
	{
		++questions;
		return static_cast<int>(platform::message_box_result::yes);
	};

	rewrite_test_file(file, "int one;\nint two;\nint three;\nint four;\n", d->disk_modified_time());
	report_disk_change(*state, src);
	const auto said = std::string("app_state.cpp changed on disk; your edits are kept. Right-click to compare, or to "
	                              "reload it.");
	should::is_equal("int one;\nint deux;\nint three;\n", d->str(), "the edits are kept");
	should::is_equal_true(item->disk_conflict != 0, "the change on disk is noted");
	should::is_equal(said, std::string(state->message_bar_text()), "and said");

	state->load_doc(
		find_item_recursively(state->root_item(), core::folder_path{src.str()}.combine_file("app_state.h")));
	state->load_doc(item);
	should::is_equal(said, std::string(state->message_bar_text()), "said again as the document is chosen again");
	should::is_equal(0, questions, "without a question in the way");
	const auto menu = state->popup_menu_items(*state->_doc_view, {0, 0});
	const auto first = std::vector<ui::command_ptr>(menu.begin(),
	                                                menu.begin() + std::min<ptrdiff_t>(5, std::ssize(menu)));
	should::is_equal("[Cut, Copy, Paste], |, Compare with Disk, Reload from Disk, |", describe_menu(*state, first),
	                 "a right-click offers the two after Cut, Copy and Paste");

	run_enabled_command(*state, command_id::file_compare_disk, "Compare with Disk");
	should::is_equal_true(state->changes_shown() && state->_diff_view->against_disk,
	                      "the document shows beside its file as it is on disk");
	const auto& model = state->_diff_view->model();
	should::is_equal_true(model && model->added == 1 && model->removed == 2 && model->unsaved,
	                      "a line replaced, and one only on disk");
	const auto compared = std::string(state->message_bar_text());
	should::is_equal_true(compared.starts_with("app_state.cpp: +1 \xE2\x88\x92"
	                                           "2 against the file on disk"),
	                      "the message says what it is against");

	run_enabled_command(*state, command_id::file_reload, "Reload from Disk");
	should::is_equal(1, questions, "Reload from Disk asks before throwing edits away");
	should::is_equal("int one;\nint two;\nint three;\nint four;\n", d->str(), "then takes the disk's");
	should::is_equal_true(!d->is_modified() && item->disk_conflict == 0 && !state->changes_shown(),
	                      "and the comparison is over");
}

// A file gone from the disk: an unedited document out of sight goes with it, while the one in the editor stays, marked,
// until Save writes it back
static void should_keep_the_document_whose_file_was_deleted()
{
	workspace_fixture w;
	const auto& state = w.state;
	auto& frame = attach_recording_frame(*state);
	const auto src = core::folder_path{w.alpha.str()}.combine_file("src");
	const auto header = core::folder_path{src.str()}.combine_file("app_state.h");
	const auto source = core::folder_path{src.str()}.combine_file("app_state.cpp");
	state->load_doc(find_item_recursively(state->root_item(), header));
	state->load_doc(find_item_recursively(state->root_item(), source));

	std::error_code ec;
	std::filesystem::remove(platform::to_stream_path(header), ec);
	std::filesystem::remove(platform::to_stream_path(source), ec);
	report_disk_change(*state, src);
	state->on_idle();

	should::is_equal_true(!find_item_recursively(state->root_item(), header),
	                      "the header, unedited and out of sight, goes with its file");
	const auto item = find_item_recursively(state->root_item(), source);
	should::is_equal_true(item && item == state->active_item() && item->missing_on_disk,
	                      "the document in the editor stays");
	should::is_equal_true(frame.shown_title.starts_with("app_state.cpp (deleted) - "), "the title says it is gone");
	should::is_equal("D", join(state->row_cells(item), [](const ui::list_cell& c) { return c.text; }, " "),
	                 "marked deleted in the folder browser");
	should::is_equal("app_state.cpp was deleted on disk; your copy is kept, and Save writes it back.",
	                 std::string(state->message_bar_text()), "the message bar says so");
	should::is_equal(false, is_command_enabled(*state, command_id::file_reload), "with nothing on disk to read");

	run_enabled_command(*state, command_id::file_save, "Save");
	should::is_equal("int one;\nint two;\nint three;\n", read_test_text_file(source), "Save writes it back");
	should::is_equal_true(!item->missing_on_disk && state->row_cells(item).empty(), "and it is the file again");
}

// Reading the whole folder again - F5, or a change on disk past patching - keeps a workspace's folder that was opened
// listed, and a document open in it the item it was, unsaved edits and all
static void should_keep_opened_folders_listed_as_the_folder_is_read_again()
{
	workspace_fixture w;
	const auto& state = w.state;
	const auto scratch = core::folder_path{w.root.str()}.combine_file("scratch");
	const auto huge = core::folder_path{scratch.str()}.combine_file("huge.txt");
	state->list_folder(find_item_recursively(state->root_item(), scratch));
	const auto item = find_item_recursively(state->root_item(), huge);
	state->load_doc(item);
	{
		undo_group ug(state->doc());
		state->doc()->replace_text(ug, state->doc()->all(), "edited\n");
	}
	state->load_doc(
		find_item_recursively(state->root_item(), core::folder_path{w.alpha.str()}.combine_file("README.md")));

	state->refresh_index(w.root);
	const auto folder = find_item_recursively(state->root_item(), scratch);
	should::is_equal_true(folder && !folder->lazy && folder->children.size() == 1, "the folder opened is listed again");
	should::is_equal_true(find_item_recursively(state->root_item(), huge) == item && item->doc->is_modified(),
	                      "the document open in it is the item it was, its edits kept");
}

// What comes and goes on disk comes and goes in the folder browser, under the .gitignore rules the index applies, once
// a burst of changes has settled; a change in .git asks git again; and a C/C++ source changed outside Rethinkify is indexed
static void should_follow_the_folders_on_disk()
{
	workspace_fixture w;
	const auto& state = w.state;
	const auto in = [](const core::file_path& folder, const std::string_view name)
	{
		return core::folder_path{folder.str()}.combine_file(name);
	};
	const auto shown = [&](const core::file_path& path)
	{
		return find_item_recursively(state->root_item(), path) != nullptr;
	};
	const auto src = in(w.alpha, "src");

	w.file(in(w.alpha, "build"), "more.cpp", "int m;\n");
	state->folder_changed(core::folder_path{in(w.alpha, "build").str()});
	should::is_equal(false, state->disk_changes_pending(), "a folder .gitignore leaves out is not followed");

	w.file(src, "fresh.cpp", "void fresh() {}\n");
	const auto sub = w.folder(src, "sub");
	w.file(sub, "notes.txt", "notes\n");
	state->folder_changed(core::folder_path{src.str()});
	state->frame_tick();
	should::is_equal_true(state->disk_changes_pending() && !shown(in(src, "fresh.cpp")),
	                      "a change waits for the burst it is part of to settle");
	state->_disk_change_ms -= app_state::disk_settle_ms;
	state->frame_tick();
	should::is_equal_true(shown(in(src, "fresh.cpp")) && shown(in(sub, "notes.txt")),
	                      "then a new file shows, and a new folder with what it holds");
	should::is_equal_true(!state->_cpp_index->find("fresh").empty(), "and a new source is indexed");

	std::error_code ec;
	std::filesystem::remove(platform::to_stream_path(in(w.alpha, "AGENTS.md")), ec);
	report_disk_change(*state, w.alpha);
	should::is_equal(false, shown(in(w.alpha, "AGENTS.md")), "a file gone goes");

	const auto header = in(src, "app_state.h");
	rewrite_test_file(header, "#pragma once\nvoid added_elsewhere();\n", platform::file_attributes(header).modified);
	report_disk_change(*state, src);
	should::is_equal_true(!state->_cpp_index->find("added_elsewhere").empty(),
	                      "a source changed outside Rethinkify is indexed again");

	const auto scratch = in(w.root, "scratch");
	state->list_folder(find_item_recursively(state->root_item(), scratch));
	w.file(scratch, "more.txt", "more\n");
	report_disk_change(*state, scratch);
	should::is_equal_true(shown(in(scratch, "more.txt")), "a workspace's folder listed as it was opened follows too");

	const auto gitignore = in(w.alpha, ".gitignore");
	write_test_text_file(gitignore, "build/\nsub/\n");
	for (auto attempt = 0; attempt < 50 && platform::file_attributes(gitignore).modified <= state->_indexed_at;
	     ++attempt)
	{
		std::this_thread::sleep_for(std::chrono::milliseconds(20));
		write_test_text_file(gitignore, "build/\nsub/\n");
	}
	report_disk_change(*state, w.alpha);
	should::is_equal(false, shown(sub), "a .gitignore changed has the tree read again under its rules");

	fake_spawner spawner;
	state->_git.reset();
	state->spawn_git = spawner.function();
	state->_git_searched = true;
	state->_git_path = core::file_path{R"(C:\tools\git.exe)"};
	report_disk_change(*state, in(w.alpha, ".git"));
	const auto asks_status = [](const std::string& line)
	{
		return line.contains("status --porcelain");
	};
	should::is_equal_true(std::ranges::any_of(spawner.launched, asks_status),
	                      "a change in .git asks git for the repository's status again");
}

// Ctrl+F finds text in the document - each line it is on, in the address box - and F3 and Shift+F3 step through it
static void should_find_text_in_the_document()
{
	workspace_fixture w;
	const auto& state = w.state;
	w.choose("app_state.cpp");
	run_enabled_command(*state, command_id::edit_find, "Find");
	should::is_equal("/", state->_address->text(), "Find opens the address box at '/'");

	const auto& found = w.find("/int");
	should::is_equal("int one; int two; int three;",
	                 join(found, [](const ui::completion_item& i) { return i.text; }, " "),
	                 "a row for each match, showing its line");
	state->_address->key(platform::key::enter, {});
	const auto selection = [&]
	{
		const auto s = state->doc()->selection().normalize();
		return std::format("{}:{}-{}", s.start.y, s.start.x, s.end.x);
	};
	should::is_equal("0:0-3", selection(), "Enter selects the first after the caret");

	run_enabled_command(*state, command_id::view_next_result, "Find Next");
	should::is_equal("1:0-3", selection(), "F3 the next");
	run_enabled_command(*state, command_id::view_prev_result, "Find Previous");
	run_enabled_command(*state, command_id::view_prev_result, "Find Previous");
	should::is_equal("2:0-3", selection(), "and Shift+F3 back, round past the first");
	should::is_equal("Match 3 of 3 for 'int', from the bottom", std::string(state->message_bar_text()),
	                 "saying which it is");
}

static void should_find_files_symbols_and_commands_from_the_address_box()
{
	workspace_fixture w;
	const auto& state = w.state;

	const auto& readme = w.find("alpha readme");
	should::is_equal_true(!readme.empty(), "a file found by its repository and name");
	should::is_equal("README.md", readme.front().text, "the README");
	should::is_equal("alpha", readme.front().description, "of alpha");
	should::is_equal(size_t{1}, readme.front().text_spans.size(), "its name highlighted");

	const auto& named = w.find("alpha");
	should::is_equal_true(named.size() >= 2 && named[0].description == "alpha" && named[1].description == "alpha",
	                      "a repository's name puts its README and AGENTS first");
	should::is_equal_true(std::ranges::any_of(named, [](const ui::completion_item& i)
	{ return i.section == "repositories" && i.text == "alpha"; }),
	                      "and offers the repository itself");

	w.choose("alpha readme");
	w.choose("app_state.cpp:2");
	should::is_equal("app_state.cpp", std::string(state->active_item()->path.name().sv()), "file:line opens the file");
	should::is_equal(1, state->doc()->cursor_pos().y, "on that line");

	const auto& recent = w.find("");
	should::is_equal_true(!recent.empty() && recent.front().section == "recently opened" &&
	                          recent.front().text == "README.md",
	                      "nothing typed lists what was opened, the document on screen left out");

	w.choose(":3");
	should::is_equal(2, state->doc()->cursor_pos().y, "':' goes to a line");

	w.choose("alpha readme");
	const auto& headings = w.find("@");
	should::is_equal(std::string("Alpha Building Testing"),
	                 join(headings, [](const ui::completion_item& i) { return i.text; }, " "),
	                 "'@' lists a Markdown document's headings, none from its code");

	const auto& help = w.find("?");
	should::is_equal(std::string("... > : @ # / % ?"),
	                 join(help, [](const ui::completion_item& i) { return i.text; }, " "), "'?' lists the prefixes");

	const auto& commands = w.find(">go line");
	should::is_equal_true(!commands.empty() && commands.front().text == "Go to Line...",
	                      "'>' finds a command by its name");
	should::is_equal(rethinkify::format_accelerator(
						 rethinkify::accelerator(platform::key::g, rethinkify::key_mod::ctrl)),
	                 commands.front().detail, "with its key");

	w.choose("%needle");
	should::is_equal_true(is_search(state->get_mode()), "'%' opens the search panel");
	should::is_equal("needle", state->_search_view->search_text(), "searching for the text");

	// A breadcrumb lists its folder, and a folder chosen there is gone into
	w.choose("app_state.h");
	should::is_equal(std::string("alpha src app_state.h"),
	                 join(std::vector(state->_breadcrumbs->crumbs().begin() + 1, state->_breadcrumbs->crumbs().end()),
	                      [](const ui::breadcrumbs::crumb& c) { return c.text; }, " "),
	                 "the breadcrumbs name where the document is");
	state->breadcrumb_pressed(1);
	const auto& entries = state->_address->list()->items();
	should::is_equal_true(!entries.empty() && entries.front().text == "src", "alpha's folders first");
	state->_address->key(platform::key::enter, {});
	should::is_equal_true(state->_address->active(), "Enter on a folder goes into it");
	should::is_equal_true(std::ranges::any_of(state->_address->list()->items(),
	                                          [](const ui::completion_item& i) { return i.text == "app_state.cpp"; }),
	                      "and lists what it holds");
	state->_address->cancel();
}

static void should_open_a_folder_by_path()
{
	workspace_fixture w;
	const auto state = create_test_app();
	state->spawn_git = refuse_spawn;

	should::is_equal_true(state->open_folder(w.root), "a folder's path opens it");
	should::is_equal(w.root.str(), state->root_item()->path.str(), "as the workspace");
	should::is_equal(std::string("alpha beta"), join(state->_repos, [](const repository& r) { return r.name; }, " "),
	                 "its repositories found");
	should::is_equal(w.root.str(), state->recent_root_folders().front().str(), "and remembered");

	const auto file = core::folder_path{w.root.str()}.combine_file("AGENTS.md");
	should::is_equal(false, state->open_folder(file), "a file is no folder");
	should::is_equal_true(state->message_bar_text().contains("is not a folder"), "it says");
	should::is_equal(w.root.str(), state->root_item()->path.str(), "and the workspace stays");

	// The address box opens a folder typed whole
	const auto other = create_temp_test_root();
	const auto& found = w.find(other.str());
	should::is_equal_true(!found.empty() && found.front().detail == "open folder", "a folder's path offers it");
	w.choose(other.str());
	should::is_equal(other.str(), w.state->root_item()->path.str(), "and opens it");

	// As does the command line: rethinkify-64 <folder>
	const auto started = create_test_app();
	(void)started->parse_command_line(std::format("\"{}\"", w.root.str()));
	should::is_equal(w.root.str(), started->startup_root().str(), "a folder named is the folder opened");
	(void)started->parse_command_line(std::format("\"{}\"", file.str()));
	should::is_equal_true(started->startup_root() != w.root, "a file named is opened in the folder Rethinkify opens");
	remove_test_root(other);
}

// An agent's session names the command table's commands by their ids, each with what it needs of the session: saving
// and the clipboard need write, starting what dd built needs launch, and Exit, which would end the session, is the
// user's; and it waits out what keeps the window busy
static void should_name_its_commands_for_an_agent()
{
	const auto state = create_test_app();
	const auto commands = state->agent_commands();
	const auto need = [&commands](const std::string_view name)
	{
		const auto found = std::ranges::find_if(commands,
		                                        [name](const ui::agent_command& c) { return c.name == name; });
		return found == commands.end() ? std::optional<ui::agent_tier>{} : found->need;
	};
	should::is_equal_true(need("file_open_folder") == ui::agent_tier::read, "Open Folder by its id, for any session");
	should::is_equal_true(need("file_save_all") == ui::agent_tier::write, "saving needs write");
	should::is_equal_true(need("edit_copy") == ui::agent_tier::write, "as the clipboard does");
	should::is_equal_true(need("project_run") == ui::agent_tier::launch, "a project's console needs launch");
	should::is_equal_true(need("project_console") == ui::agent_tier::launch, "running anything or not");
	should::is_equal_true(need("review_copy_prompt") == ui::agent_tier::write, "the prompt goes on the clipboard");
	should::is_equal_true(need("review_check_dependencies_online") == ui::agent_tier::network,
	                      "and asking registries needs the network");
	should::is_equal_true(need("help_send_crash_reports") == ui::agent_tier::network,
	                      "as does deciding whether crash reports go out");
	should::is_equal_true(need("review_checkpoint") == ui::agent_tier::read, "a checkpoint is the window's own");
	const auto exit = std::ranges::find_if(commands, [](const ui::agent_command& c) { return c.name == "app_exit"; });
	should::is_equal_true(exit != commands.end() && exit->need == ui::agent_tier::refused && exit->user_may_run,
	                      "and Exit is the user's alone");
	std::set<std::string> names;
	for (const auto& c : commands) names.insert(c.name);
	should::is_equal_true(commands.size() == names.size() && !names.contains(""), "each named once");
	should::is_equal(state->get_commands().defs().size(), commands.size(), "every one of them");
	const auto copy = std::ranges::find_if(commands, [](const ui::agent_command& c) { return c.name == "edit_copy"; });
	const auto* table_copy = state->get_commands().find(command_id::edit_copy);
	should::is_equal_true(copy != commands.end() && table_copy && copy->command == table_copy->command,
	                      "each the table's own command, which its keys run");

	should::is_equal_true(state->agent_busy().empty(), "with nothing under way the window has settled");
	++state->_indexing;
	should::is_equal_true(!state->agent_busy().empty(), "while a folder is indexed it has not");
	--state->_indexing;
}

// An agent's screenshot waits for a search's results, which a worker finds, as it waits for the keystrokes to settle
static void should_wait_out_a_search_for_an_agent()
{
	const auto root = create_temp_test_root();
	write_test_text_file(core::folder_path{root.str()}.combine_file_ext("found", "txt"), "a needle\r\n");

	deferred_executor deferred;
	const auto state = std::make_unique<app_state>(deferred.executor());
	state->refresh_index(root);
	deferred.pump();
	should::is_equal_true(state->agent_busy().empty(), "the folder indexed, nothing is under way");

	state->execute_search("needle");
	should::is_equal_true(!state->agent_busy().empty(), "while the search runs the window is busy");
	deferred.pump();
	should::is_equal_true(state->agent_busy().empty(), "and once its results are shown it has settled");

	remove_test_root(root);
}

// An agent's ui_state says what the window shows: the folder, the document and how it shows, the panel beside it and
// where the keyboard is, which change as commands run
static void should_say_what_the_window_shows_to_an_agent()
{
	workspace_fixture w;
	const auto& state = w.state;
	const auto view = [&state]
	{
		core::json::writer json;
		json.object();
		const auto text = state->agent_view(json, 20);
		json.end_object();
		return std::pair{json.str(), text};
	};
	const auto has = [](const std::string& json, const std::string_view part)
	{
		return json.contains(part);
	};

	const auto [empty, nothing] = view();
	should::is_equal_true(has(empty, R"("document":null)") && nothing.starts_with("No document from a file"),
	                      "nothing open says so");

	w.choose("app_state.cpp");
	const auto file = core::folder_path{w.alpha.str()}.combine("src").combine_file("app_state.cpp");
	const auto [shown, said] = view();
	should::is_equal_true(said.starts_with(file.str() + " as text"), "the document and how it shows");
	should::is_equal_true(has(shown, R"("view":"text")") && has(shown, R"("panel":"files")") &&
	                          has(shown, R"("modified":false)") && has(shown, R"("repository":"alpha")"),
	                      "in the folder browser's company, in alpha");
	should::is_equal_true(has(shown, R"("mode":"edit")"), "and the mode it is in");
	state->set_navigating(true);
	should::is_equal_true(has(view().first, R"("mode":"navigate")"), "which a switch changes");
	state->set_navigating(false);

	state->toggle_search_mode();
	const auto searching = view().first;
	should::is_equal_true(has(searching, R"("panel":"search")") && has(searching, R"("keyboard":"search panel")"),
	                      "Find in Files shows the search panel, which has the keyboard");
}

static void should_say_how_to_open_something_when_nothing_is()
{
	const auto state = create_test_app();
	state->update_info_message();
	should::is_equal(std::string("Open a file with ctrl+P or ctrl+O, a folder with ctrl+K ctrl+O."),
	                 std::string(state->message_bar_text()),
	                 "the editor with nothing in it says how to open something");

	workspace_fixture w;
	const auto& empty = w.find("");
	should::is_equal_true(!empty.empty() && empty.back().text == "Open Folder..." &&
	                          empty.back().detail == "ctrl+K ctrl+O",
	                      "the address box offers Open Folder after the folders opened before");
	w.state->_address->cancel();
	w.state->open_address(quick_open::recent_folders(*w.state), {});
	const auto& recent = w.state->_address->list()->items();
	should::is_equal_true(!recent.empty() && recent.back().text == "Open Folder...", "as Open Recent's More does");
	w.state->_address->cancel();
}

static void should_restore_a_session_document_without_moving_the_root()
{
	const auto root = create_temp_test_root();
	write_test_text_file(core::folder_path{root.str()}.combine_file(".gitignore"), "build/\n");
	platform::create_folder(core::folder_path{root.str()}.combine("build"));
	const auto generated = core::folder_path{root.str()}.combine("build").combine_file("gen.cpp");
	write_test_text_file(generated, "int g;\n");

	// A diagnostic opened this ignored file last time, so the session remembers it
	const auto state = std::make_unique<app_state>(platform::executor::immediate());
	state->refresh_index(root);
	state->load_doc(generated);

	should::is_equal_true(state->root_item()->path == root, "the root is still the folder that was open");
	should::is_equal_true(state->active_item() && state->active_item()->path == generated,
	                      "and the document reopens in its browser");

	remove_test_root(root);
}

static void should_toggle_explore_and_sidebar_overview()
{
	workspace_fixture w;
	const auto& state = w.state;
	(void)attach_recording_frame(*state);

	state->refresh_sidebar_overview();
	should::is_equal_true(state->sidebar_overview_visible(), "sidebar overview starts visible");
	should::is_equal_true(state->_files_view->prelude_height() > 0,
	                      "sidebar overview reserves scrollable prelude height");

	// Filter sidebar by C/C++ source category
	code::sidebar_filter flt;
	flt.file_category = code::category::cpp_source;
	state->_files_view->set_filter(flt);
	should::is_equal_true(state->_files_view->filter().active(), "category filter activates");
	state->_files_view->clear_filter();
	should::is_equal(false, state->_files_view->filter().active(), "clear_filter restores full tree");

	// Toggle sidebar overview off and back on via command: the projects' rows stay, the charts go
	const auto shown_height = state->_files_view->prelude_height();
	run_enabled_command(*state, command_id::view_sidebar_overview, "Sidebar Overview");
	should::is_equal(false, state->sidebar_overview_visible(), "command hides sidebar overview");
	should::is_equal_true(state->_files_view->prelude_height() < shown_height,
	                      "hidden overview leaves only the projects' rows");
	run_enabled_command(*state, command_id::view_sidebar_overview, "Sidebar Overview");
	should::is_equal_true(state->sidebar_overview_visible(), "command restores sidebar overview");

	// Toggle Explore mode (F4), switch lenses & color modes, then close via Escape
	run_enabled_command(*state, command_id::view_explore, "Explore");
	should::is_equal_true(state->explore_shown() && state->_explore_view != nullptr, "Explore opens");
	should::is_equal_true(state->_explore_view->model() != nullptr && !state->_explore_view->model()->files.empty(),
	                      "Explore builds model from workspace files");
	state->_explore_view->set_lens(explore::lens::dependencies);
	should::is_equal(static_cast<int>(explore::lens::dependencies), static_cast<int>(state->_explore_view->active_lens()),
	                 "switches to dependencies lens");
	state->_explore_view->set_lens(explore::lens::hotspots);
	should::is_equal(static_cast<int>(explore::lens::hotspots), static_cast<int>(state->_explore_view->active_lens()),
	                 "switches to hotspots lens");
	(void)state->_explore_view->send_event(ui::key_event{platform::key::escape, {}});
	should::is_equal(false, state->explore_shown(), "Escape closes Explore");
}

// Back and Forward go through Explore as through documents: to the folder it was zoomed into when a file opened from
// it, to where it was before drilling down, and to the document it was opened over
static void should_go_back_and_forward_through_explore()
{
	workspace_fixture w;
	const auto& state = w.state;
	(void)attach_recording_frame(*state);
	w.choose("app_state.cpp");
	const auto document = state->active_item();

	run_enabled_command(*state, command_id::view_explore, "Explore");
	const auto& view = state->_explore_view;
	uint32_t src = 0;
	for (uint32_t i = 1; i < view->model()->tree.size(); ++i)
		if (view->model()->tree[i].file_id < 0 && view->model()->tree[i].rel_path == "alpha/src") src = i;
	should::is_equal_true(src != 0, "the map has a folder to drill into");

	// As a click on the folder's tile does, and then on a file's tile in it
	view->on_navigate();
	view->zoom_to_node(src);
	view->set_lens(explore::lens::hotspots);
	const auto header = core::folder_path{w.alpha.str()}.combine("src").combine_file("app_state.h");
	view->on_open_file(header, 0);
	should::is_equal(false, state->explore_shown(), "a file opened from Explore leaves it");
	should::is_equal_true(state->active_item()->path == header, "for the file");

	state->go_back();
	should::is_equal_true(state->explore_shown(), "Back returns to Explore");
	should::is_equal("alpha/src", view->zoom_folder(), "in the folder it was left from");
	should::is_equal(static_cast<int>(explore::lens::hotspots), static_cast<int>(view->active_lens()),
	                 "showing the lens it was left showing");

	state->go_back();
	should::is_equal_true(state->explore_shown(), "Back again stays in Explore");
	should::is_equal("", view->zoom_folder(), "as it was before drilling down");

	state->go_back();
	should::is_equal(false, state->explore_shown(), "and once more, Explore closes");
	should::is_equal_true(state->active_item() == document, "for the document it was opened over");

	state->go_forward();
	state->go_forward();
	should::is_equal_true(state->explore_shown() && view->zoom_folder() == "alpha/src",
	                      "Forward retraces the drill-down");

	// Backspace climbs out of the folder, which Back undoes
	view->set_lens(explore::lens::map);
	(void)view->send_event(ui::key_event{platform::key::backspace, {}});
	should::is_equal("alpha", view->zoom_folder(), "Backspace climbs to the parent folder");
	should::is_equal(false, state->can_go_forward(), "a move of its own, which drops what was ahead");
	state->go_back();
	should::is_equal("alpha/src", view->zoom_folder(), "and Back returns into the folder");

	// Closing Explore is a move too: Back opens it again where it was
	(void)view->send_event(ui::key_event{platform::key::escape, {}});
	should::is_equal(false, state->explore_shown(), "Escape closes Explore");
	state->go_back();
	should::is_equal_true(state->explore_shown() && view->zoom_folder() == "alpha/src", "Back opens it again");
}

static void should_find_references_and_mark_the_minimap()
{
	workspace_fixture w;
	const auto& state = w.state;
	(void)attach_recording_frame(*state);
	w.choose("app_state.cpp");

	state->find_references_for("two");
	should::is_equal_true(is_search(state->get_mode()), "find references opens search panel");
	should::is_equal_true(state->_search_view->result_count() >= 1, "finds reference in app_state.cpp");

	// Lines a reload from disk changed are marked on the minimap
	state->_reloaded_lines[state->active_item()->path.str()] = {1};
	state->refresh_minimap_markers();
	should::is_equal_true(!state->_doc_view->minimap_markers().empty(), "populates minimap markers for active file");
}

tests::run_result run_all_tests_result()
{
	tests tests;

	// Document tests
	tests.register_test("should insert chars", should_insert_single_chars);
	tests.register_test("should split line", should_split_line);
	tests.register_test("should combine line", should_combine_line);
	tests.register_test("should delete chars", should_delete_chars);
	tests.register_test("should delete selection", should_delete_selection);
	tests.register_test("should delete 1 line selection", should_delete1_line_selection);
	tests.register_test("should delete 2 line selection", should_delete2_line_selection);
	tests.register_test("should insert selection", should_insert_selection);
	tests.register_test("should insert crlf text", should_insert_crlf_text);
	tests.register_test("should return selection", should_return_selection);
	tests.register_test("should cut and paste", should_cut_and_paste);
	tests.register_test("should reformat json preserves strings", should_reformat_json_preserves_strings);
	tests.register_test("should ignore carriage return char", should_ignore_carriage_return_char);
	tests.register_test("should delete back over multi-byte char", should_delete_back_multibyte_char);
	tests.register_test("should grow max_line_length while typing", should_max_line_length_grows_on_typing);

	// Calculator tests
	tests.register_test("should calc expressions", should_calc_expressions);
	tests.register_test("should calc reject bad input", should_calc_rejects_bad_input);

	// JSON tests
	tests.register_test("should json read every kind", should_json_read_every_kind);
	tests.register_test("should json read members", should_json_read_members);
	tests.register_test("should json accessors fall back", should_json_accessors_fall_back);
	tests.register_test("should json parse escapes", should_json_parse_escapes);
	tests.register_test("should json replace lone surrogates", should_json_replace_lone_surrogates);
	tests.register_test("should json keep integers exact", should_json_keep_integers_exact);
	tests.register_test("should json reject bad numbers", should_json_reject_bad_numbers);
	tests.register_test("should json reject malformed input", should_json_reject_malformed_input);
	tests.register_test("should json limit nesting depth", should_json_limit_nesting_depth);
	tests.register_test("should json replace duplicate keys", should_json_replace_duplicate_keys);
	tests.register_test("should json pass through utf8", should_json_pass_through_utf8);

	// Window and pane tests
	tests.register_test("should keep every pane valid at any window size",
	                    should_keep_every_pane_valid_at_any_window_size);
	tests.register_test("should keep the scrollbar thumb inside the track",
	                    should_keep_the_scrollbar_thumb_inside_the_track);
	tests.register_test("should restore the focused pane when the window is activated",
	                    should_restore_the_focused_pane_when_the_window_is_activated);
	tests.register_test("should keep the open document and the search across a refresh",
	                    should_keep_the_open_document_and_the_search_across_a_refresh);
	tests.register_test("should scale both splitters with the display", should_scale_both_splitters_with_the_display);
	tests.register_test("should leave room for the search result count", should_leave_room_for_the_search_result_count);
	tests.register_test("should list unsaved files with a utf8 bullet", should_list_unsaved_files_with_a_utf8_bullet);
	tests.register_test("should copy every selected row as a path", should_copy_every_selected_row_as_a_path);
	tests.register_test("should keep a shift range when right clicked inside it",
	                    should_keep_a_shift_range_when_right_clicked_inside_it);
	tests.register_test("should say where a deleted file goes", should_say_where_a_deleted_file_goes);

	// Pure CMake, Review & DAP integration tests
	tests.register_test("should parse CMake presets and conditions", should_parse_cmake_presets_and_conditions);
	tests.register_test("should read CMake File API targets and includes",
	                    should_read_cmake_file_api_targets_and_includes);
	tests.register_test("should review changes since the checkpoint", should_review_changes_since_the_checkpoint);
	tests.register_test("should show why a finding needs a look over its line",
	                    should_show_why_a_finding_needs_a_look_over_its_line);
	tests.register_test("should go back to what the sidebar chose", should_go_back_to_what_the_sidebar_chose);
	tests.register_test("should flag a dependency its registry does not know",
	                    should_flag_a_dependency_its_registry_does_not_know);
	tests.register_test("should review each commit against its parent", should_review_each_commit_against_its_parent);
	tests.register_test("should resolve includes via compile_commands.json on F12",
	                    should_resolve_includes_via_compile_commands_on_f12);
	tests.register_test("should keep every binding unique", should_keep_every_binding_unique);
	tests.register_test("should offer only newer stable releases", should_offer_only_newer_stable_releases);
	tests.register_test("should show update lightbulb only when newer", should_show_update_lightbulb_only_when_newer);
	tests.register_test("should list every key in About", should_list_every_key_in_about);
	tests.register_test("should put the menus behind the title bar", should_put_the_menus_behind_the_title_bar);
	tests.register_test("should carry the sidebar scrollbar in the divider",
	                    should_carry_the_sidebar_scrollbar_in_the_divider);
	tests.register_test("should dispatch keys from the command table", should_dispatch_keys_from_the_command_table);
	tests.register_test("should lay the main menu out as Chrome does", should_lay_the_main_menu_out_as_chrome_does);
	tests.register_test("should follow links and refuse edits while navigating",
	                    should_follow_links_and_refuse_edits_while_navigating);
	tests.register_test("should name the folder in the status bar", should_name_the_folder_in_the_status_bar);
	tests.register_test("should show in the status bar only what applies",
	                    should_show_in_the_status_bar_only_what_applies);
	tests.register_test("should keep the place between a preview and its text",
	                    should_keep_the_place_between_a_preview_and_its_text);
	tests.register_test("should open the main menu with Alt+F", should_open_the_main_menu_with_alt_f);
	tests.register_test("should open a folder with a chord", should_open_a_folder_with_a_chord);
	tests.register_test("should open a folder by path", should_open_a_folder_by_path);
	tests.register_test("should list the menu's commands in the palette", should_list_the_menu_commands_in_the_palette);
	tests.register_test("should say how to open something when nothing is",
	                    should_say_how_to_open_something_when_nothing_is);
	tests.register_test("should name its commands for an agent", should_name_its_commands_for_an_agent);
	tests.register_test("should wait out a search for an agent", should_wait_out_a_search_for_an_agent);
	tests.register_test("should say what the window shows to an agent", should_say_what_the_window_shows_to_an_agent);
	tests.register_test("should read git status without writing", should_read_git_status_without_writing);
	tests.register_test("should open a workspace of repositories", should_open_a_workspace_of_repositories);
	tests.register_test("should find files, symbols and commands from the address box",
	                    should_find_files_symbols_and_commands_from_the_address_box);
	tests.register_test("should toggle explore and sidebar overview", should_toggle_explore_and_sidebar_overview);
	tests.register_test("should go back and forward through explore", should_go_back_and_forward_through_explore);
	tests.register_test("should find references and mark the minimap", should_find_references_and_mark_the_minimap);

	// Output pane tests
	tests.register_test("should restore a session document without moving the root",
	                    should_restore_a_session_document_without_moving_the_root);

	// String utility tests
	tests.register_test("should to_lower", should_to_lower);
	tests.register_test("should unquote", should_unquote);
	tests.register_test("should icmp", should_icmp);
	tests.register_test("should find_in_text", should_find_in_text);
	tests.register_test("should find text in lines and step through it", should_find_text_in_lines_and_step_through_it);
	tests.register_test("should line up two versions side by side", should_line_up_two_versions_side_by_side);
	tests.register_test("should show a file's changes beside HEAD", should_show_a_files_changes_beside_head);
	tests.register_test("should keep the changes map pressable beside the resize border",
	                    should_keep_the_changes_map_pressable_beside_the_resize_border);
	tests.register_test("should say why a finding needs a look in the changes",
	                    should_say_why_a_finding_needs_a_look_in_the_changes);
	tests.register_test("should read a file changed on disk again where it was",
	                    should_read_a_file_changed_on_disk_again_where_it_was);
	tests.register_test("should keep edits when their file changes on disk",
	                    should_keep_edits_when_their_file_changes_on_disk);
	tests.register_test("should keep the document whose file was deleted",
	                    should_keep_the_document_whose_file_was_deleted);
	tests.register_test("should follow the folders on disk", should_follow_the_folders_on_disk);
	tests.register_test("should keep opened folders listed as the folder is read again",
	                    should_keep_opened_folders_listed_as_the_folder_is_read_again);
	tests.register_test("should find text in the document", should_find_text_in_the_document);
	tests.register_test("should move files and folders into a folder", should_move_files_and_folders_into_a_folder);
	tests.register_test("should drag a file onto a folder", should_drag_a_file_onto_a_folder);
	tests.register_test("should combine lines", should_combine_lines);
	tests.register_test("should replace string", should_replace_string);
	tests.register_test("should is_empty", should_is_empty);

	// Geometry tests
	tests.register_test("should core::pointi ops", should_ipoint_ops);
	tests.register_test("should core::sizei ops", should_isize_ops);
	tests.register_test("should core::recti ops", should_irect_ops);

	// Encoding tests
	tests.register_test("should save preserve BOM presence", should_save_preserves_bom_presence);
	tests.register_test("should save preserve UTF-16 encoding", should_save_preserves_utf16_encoding);
	tests.register_test("should write a new document with the system's line ending",
	                    should_write_a_new_document_with_the_systems_line_ending);

	// Misc utility tests
	tests.register_test("should clamp value", should_clamp_value);
	tests.register_test("should fnv1a hash", should_fnv1a_hash);
	tests.register_test("should core::file_path ops", should_file_path_ops);

	// Encoding detection tests (BOM)
	tests.register_test("should detect UTF-8 BOM", should_detect_utf8_bom);
	tests.register_test("should detect UTF-16 LE BOM", should_detect_utf16le_bom);
	tests.register_test("should detect UTF-16 BE BOM", should_detect_utf16be_bom);
	tests.register_test("should detect UTF-32 LE BOM", should_detect_utf32le_bom);
	tests.register_test("should detect UTF-32 BE BOM", should_detect_utf32be_bom);
	tests.register_test("should detect UTF-16 LE no BOM", should_detect_utf16le_no_bom);
	tests.register_test("should detect UTF-16 BE no BOM", should_detect_utf16be_no_bom);
	tests.register_test("should detect UTF-8 default", should_detect_utf8_default);
	tests.register_test("should detect UTF-8 without BOM", should_detect_utf8_without_bom);
	tests.register_test("should detect small files", should_detect_small_files);
	tests.register_test("should prioritize UTF-32 over UTF-16", should_prioritize_utf32_over_utf16_bom);

	// Encoding conversion tests
	tests.register_test("should UTF-8 to UTF-16 ASCII", should_utf8_to_utf16_ascii);
	tests.register_test("should UTF-8 to UTF-16 multibyte", should_utf8_to_utf16_multibyte);
	tests.register_test("should UTF-16 to UTF-8 roundtrip", should_utf16_to_utf8_roundtrip);
	tests.register_test("should UTF-8 to UTF-16 mixed", should_utf8_to_utf16_mixed);
	tests.register_test("should UTF-8 to UTF-16 various symbols", should_utf8_to_utf16_various_symbols);

	// Line ending detection tests
	tests.register_test("should detect CRLF line endings", should_detect_crlf_line_endings);
	tests.register_test("should detect LF line endings", should_detect_lf_line_endings);
	tests.register_test("should detect LFCR line endings", should_detect_lfcr_line_endings);

	// Markdown tests
	tests.register_test("should md highlight heading", should_md_highlight_heading);
	tests.register_test("should md highlight bold", should_md_highlight_bold);
	tests.register_test("should md highlight italic", should_md_highlight_italic);
	tests.register_test("should md highlight link", should_md_highlight_link);
	tests.register_test("should md highlight list", should_md_highlight_list);
	tests.register_test("should highlight cpp", should_highlight_cpp);
	tests.register_test("should highlight rust", should_highlight_rust);
	tests.register_test("should highlight python", should_highlight_python);
	tests.register_test("should highlight powershell", should_highlight_powershell);
	tests.register_test("should highlight plain text", should_highlight_plain_text);
	tests.register_test("should treat utf8 bytes as word bytes", should_treat_utf8_bytes_as_word_bytes);
	tests.register_test("should find text ignoring case for non ascii", should_find_text_ignoring_case_for_non_ascii);
	tests.register_test("should apply gitignore rules", should_apply_gitignore_rules);
	tests.register_test("should apply nested gitignore relative to its folder",
	                    should_apply_nested_gitignore_relative_to_its_folder);
	tests.register_test("should match gitignore double star", should_match_gitignore_double_star);
	tests.register_test("should narrow search to previous matches", should_narrow_search_to_previous_matches);
	tests.register_test("should refuse to save a truncated document", should_refuse_to_save_truncated_document);
	tests.register_test("should evict unused documents", should_evict_unused_documents);
	tests.register_test("should adjust drop target for removed selection",
	                    should_adjust_drop_target_for_removed_selection);

	// App state tests
	tests.register_test("should app_state new_doc is markdown", should_app_state_new_doc_is_markdown);
	tests.register_test("should app_state is_markdown_path", should_app_state_is_markdown_path);
	tests.register_test("should cap search results", should_cap_search_results);
	tests.register_test("should count search results when group collapsed",
	                    should_count_search_results_when_group_collapsed);
	tests.register_test("should create_new_file with content", should_create_new_file_with_content);
	tests.register_test("should create_new_file added to tree", should_create_new_file_added_to_tree);
	tests.register_test("should create_new_file with unique name", should_create_new_file_with_unique_name);
	tests.register_test("should show previews while navigating and text while editing",
	                    should_show_previews_while_navigating_and_text_while_editing);
	tests.register_test("should follow links in a markdown preview", should_follow_links_in_a_markdown_preview);
	tests.register_test("should create multiple new files", should_create_multiple_new_files);
	tests.register_test("should create_new_file sorted in tree", should_create_new_file_sorted_in_tree);
	tests.register_test("should create_new_folder with unique name", should_create_new_folder_with_unique_name);
	tests.register_test("should refresh_index preserve unsaved doc folder",
	                    should_refresh_index_preserve_unsaved_doc_folder);
	tests.register_test("should remember recent root folders most recent first",
	                    should_remember_recent_root_folders_most_recent_first);
	tests.register_test("should cap recent root folders at eight", should_cap_recent_root_folders_at_eight);
	tests.register_test("should read the settings it wrote", should_read_the_settings_it_wrote);
	tests.register_test("should say what a crash report tells of the run",
	                    should_say_what_a_crash_report_tells_of_the_run);
	tests.register_test("should restore recent root folders in saved order",
	                    should_restore_recent_root_folders_in_saved_order);
	tests.register_test("should keep max line length after editing a short line",
	                    should_keep_max_line_length_after_editing_a_short_line);
	tests.register_test("should select word containing non ascii", should_select_word_containing_non_ascii);
	tests.register_test("should insert non ascii codepoint as utf8", should_insert_non_ascii_codepoint_as_utf8);
	tests.register_test("should block edits to read only document", should_block_edits_to_read_only_document);
	tests.register_test("should restore last open file when switching recent root folder",
	                    should_restore_last_open_file_when_switching_recent_root_folder);
	tests.register_test("should say a recent root folder is out of reach",
	                    should_say_a_recent_root_folder_is_out_of_reach);
	tests.register_test("should select search match after deferred load",
	                    should_select_search_match_after_deferred_load);
	tests.register_test("should scroll to search match after deferred load",
	                    should_scroll_to_search_match_after_deferred_load);
	tests.register_test("should doc is_json", should_doc_is_json);
	tests.register_test("should doc sort_remove_duplicates", should_doc_sort_remove_duplicates);
	tests.register_test("should doc sort_remove_duplicates keeps case", should_doc_sort_remove_duplicates_keeps_case);
	tests.register_test("should doc sort_remove_duplicates keeps the final newline",
	                    should_doc_sort_remove_duplicates_keeps_the_final_newline);
	tests.register_test("should doc reformat_json", should_doc_reformat_json);
	tests.register_test("should undo back to clean", should_undo_back_to_clean);
	tests.register_test("should undo delete back to clean", should_undo_delete_back_to_clean);
	tests.register_test("should undo multiple to clean", should_undo_multiple_to_clean);

	// Search tests
	tests.register_test("should search doc basic", should_search_doc_basic);
	tests.register_test("should search doc match positions", should_search_doc_match_positions);
	tests.register_test("should search doc case insensitive", should_search_doc_case_insensitive);
	tests.register_test("should search doc empty clears", should_search_doc_empty_clears);
	tests.register_test("should search multiple files", should_search_multiple_files);
	tests.register_test("should search no match", should_search_no_match);
	tests.register_test("should offer copy first on a search result", should_offer_copy_first_on_a_search_result);
	tests.register_test("should clip context of a very long result line",
	                    should_clip_context_of_a_very_long_result_line);

	// Word wrap tests
	tests.register_test("should wrap long lines onto several rows", should_wrap_long_lines_onto_several_rows);
	tests.register_test("should splice wrap when a line is split", should_splice_wrap_when_a_line_is_split);
	tests.register_test("should splice wrap when lines are joined", should_splice_wrap_when_lines_are_joined);
	tests.register_test("should splice wrap when a block is deleted", should_splice_wrap_when_a_block_is_deleted);
	tests.register_test("should splice wrap when a block is inserted", should_splice_wrap_when_a_block_is_inserted);
	tests.register_test("should splice wrap when an edit is undone", should_splice_wrap_when_an_edit_is_undone);
	tests.register_test("should rewrap a dirty line that a later split moved",
	                    should_rewrap_a_dirty_line_that_a_later_split_moved);

	// Diagnostics
	tests.register_test("should open a file named on the command line", should_open_a_file_named_on_the_command_line);

	// Navigation
	tests.register_test("should recognise indexable sources", should_recognise_indexable_sources);
	tests.register_test("should name the header and source counterparts",
	                    should_name_the_header_and_source_counterparts);
	tests.register_test("should rank a definition above a declaration", should_rank_a_definition_above_a_declaration);
	tests.register_test("should track back and forward", should_track_back_and_forward);
	tests.register_test("should gate navigation to the C++ editor", should_gate_navigation_to_the_cpp_editor);
	tests.register_test("should display navigation shortcuts as named keys",
	                    should_display_navigation_shortcuts_as_named_keys);
	tests.register_test("should navigate the right-clicked name without losing copy selection",
	                    should_navigate_the_right_clicked_name_without_losing_copy_selection);
	tests.register_test("should cycle definitions without reranking the destination first",
	                    should_cycle_definitions_without_reranking_the_destination_first);
	tests.register_test("should follow a qualified name to its scope", should_follow_a_qualified_name_to_its_scope);
	tests.register_test("should refresh unsaved and undone inactive sources",
	                    should_refresh_unsaved_and_undone_inactive_sources);
	tests.register_test("should discard C++ index work for a previous root",
	                    should_discard_cpp_index_work_for_a_previous_root);
	tests.register_test("should skip stale navigation history and clamp UTF-8 positions",
	                    should_skip_stale_navigation_history_and_clamp_utf8_positions);
	tests.register_test("should prefer live sibling counterparts", should_prefer_live_sibling_counterparts);
	tests.register_test("should navigate UTF-16 sources after deferred and repeated loads",
	                    should_navigate_utf16_sources_after_deferred_and_repeated_loads);

	register_cpp_tests(tests);
	register_review_signals_tests(tests);
	register_trends_tests(tests);
	register_projects_tests(tests);

	auto result = tests.run_all_result();
	for (const auto& error : test_temps.delete_temps())
	{
		result.output += std::format("\nTemporary fixture cleanup FAILED\n\n{}\n", error);
		result.fail_count += 1;
	}
	result.output = "# Test results\n\n" + result.output;
	return result;
}

std::string run_all_tests()
{
	return run_all_tests_result().output;
}
