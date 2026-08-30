// tests.cpp — Unit tests for document editing, undo/redo, search, and utilities

#include "pch.h"
#include "app.h"
#include "document.h"
#include "app_state.h"
#include "view_doc.h"
#include "view_doc_edit.h"
#include "view_list_files.h"
#include "view_list_search.h"
#include "view_output.h"
#include "calc.h"
#include "json.h"
#include "test.h"
#include "test_process.h"
#include "libdesktop/ui/test_support.h"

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
public:
	ui::element_ptr root;
	std::function<void(bool, const ui::control_ptr&)> focus_callback;

	void on_window_layout(render::measure_context&, core::sizei, bool) override {}
	void on_window_paint(render::draw_context&) override {}
	void visit_elements(const std::function<void(const ui::element_ptr&, core::pointi)>& visit) override
	{
		if (root) visit(root, {});
	}
	void focus_changed(const bool focused, const ui::control_ptr& child) override
	{
		if (focus_callback) focus_callback(focused, child);
	}
};

class headless_control_host final : public ui::control_host
{
public:
	ui::test::fake_measure_context metrics;
	std::shared_ptr<headless_frame_host> frame_host;
	std::vector<ui::command_ptr> last_menu;
	bool focused = false;
	bool captured = false;
	platform::cursor cursor = platform::cursor::normal;
	core::pointi screen_origin;

	render::measure_context* measure() override { return &metrics; }
	void invalidate(core::recti) override {}
	bool has_keyboard_focus() const override { return focused; }
	void take_keyboard_focus() override { focused = true; }
	void capture_pointer(bool value) override { captured = value; }
	void set_cursor(platform::cursor value) override { cursor = value; }
	core::pointi client_to_screen(core::pointi point) const override
	{
		return {point.x + screen_origin.x, point.y + screen_origin.y};
	}
	void track_menu(core::recti, const std::vector<ui::command_ptr>& commands) override { last_menu = commands; }
	ui::frame_ptr create_popup(const ui::frame_host_weak_ptr&, const render::color_style&) override { return nullptr; }
	std::shared_ptr<ui::frame_host> listener() const override { return frame_host; }
	void text_input(bool, core::recti) override {}
	void caret_timer(bool, std::chrono::milliseconds) override {}
	bool is_dialog() const override { return false; }
	void close(bool) override {}
};

struct headless_control_fixture
{
	std::shared_ptr<headless_frame_host> frame = std::make_shared<headless_frame_host>();
	std::shared_ptr<headless_control_host> host = std::make_shared<headless_control_host>();
	std::shared_ptr<ui::input_manager> input;

	template <typename T>
	void attach(const std::shared_ptr<T>& control, std::function<void(bool, const ui::control_ptr&)> on_focus = {})
	{
		frame->root = std::static_pointer_cast<ui::element>(control);
		frame->focus_callback = std::move(on_focus);
		host->frame_host = frame;
		input = std::make_shared<ui::input_manager>(host.get());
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

	should::is_equal_true(result.find("http://example.com") != std::string::npos,
	                      "colon/slashes inside string preserved");
	should::is_equal_true(result.find("a, b {x}") != std::string::npos, "comma and braces inside string preserved");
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
	should::is_equal("0~0 1~1 +2", kinds(diff::side_by_side(std::vector<std::string>{"x", "y"},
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
	std::vector<std::function<void()>> background;
	std::vector<std::function<void()>> foreground;

	platform::executor executor()
	{
		const auto holds = [](std::vector<std::function<void()>>& held)
		{
			return [&held](std::function<void()> task)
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

// Refuses every launch, so a test that opens a dd project never starts PowerShell
static platform::child_process_ptr refuse_spawn(const core::file_path&, std::span<const std::string>,
                                                const core::file_path&, const platform::child_process_callbacks&)
{
	return nullptr;
}

static std::shared_ptr<app_state> create_test_app()
{
	auto state = std::make_shared<app_state>(platform::executor::immediate());
	state->spawn = refuse_spawn;
	return state;
}

// Recycling these left two Recycle Bin entries per test on every run, so they are deleted outright,
// and only a folder this made can be: a wrong path then removes nothing
static std::vector<std::string> s_test_roots;

static core::file_path create_temp_test_root()
{
	const auto temp_path = core::file_path{platform::temp_file(".ddt")};
	(void)platform::delete_file(temp_path);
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

// dd.ps1 and the .dd beside it, as dd vendors itself; nothing a test writes is ever run
static void write_dd_driver(const core::file_path& root)
{
	write_test_text_file(core::folder_path{root.str()}.combine_file("dd.ps1"), "# never run by a test\n");
	platform::create_folder(core::folder_path{root.str()}.combine(".dd"));
	write_test_text_file(core::folder_path{root.str()}.combine(".dd").combine_file("core.ps1"),
	                     "# never run by a test\n");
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

static void should_restore_per_document_view_mode()
{
	const auto state = create_test_app();
	const auto root = std::make_shared<index_item>(core::file_path{"c:\\folder"}, "folder", true);

	const auto markdown_path = core::file_path{"c:\\folder\\notes.md"};
	const auto text_path = core::file_path{"c:\\folder\\other.txt"};

	const auto markdown_doc = std::make_shared<document>(null_ev, "# Notes");
	markdown_doc->path(markdown_path);
	const auto text_doc = std::make_shared<document>(null_ev, "plain text");
	text_doc->path(text_path);

	const auto markdown_item = std::make_shared<index_item>(markdown_path, "notes.md", false, markdown_doc);
	const auto text_item = std::make_shared<index_item>(text_path, "other.txt", false, text_doc);
	root->children.push_back(markdown_item);
	root->children.push_back(text_item);
	state->set_root(root);

	state->set_active_item(markdown_item);
	should::is_equal(static_cast<int>(view_mode::markdown_files), static_cast<int>(state->get_mode()),
	                 "markdown file opens in preview");

	state->on_escape();
	should::is_equal(static_cast<int>(view_mode::edit_text_files), static_cast<int>(state->get_mode()),
	                 "escape switches markdown file to edit");

	state->set_active_item(text_item);
	should::is_equal(static_cast<int>(view_mode::edit_text_files), static_cast<int>(state->get_mode()),
	                 "text file stays in edit");

	state->set_active_item(markdown_item);
	should::is_equal(static_cast<int>(view_mode::edit_text_files), static_cast<int>(state->get_mode()),
	                 "markdown file restores its last view mode");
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

// dde.ini is read as the types dde holds: what an earlier dde wrote, every value as text, and what it writes now
static void should_read_the_settings_it_wrote()
{
	const auto root = create_temp_test_root();
	const auto store = platform::create_ini_file_settings(core::folder_path{root.str()});
	// As dde wrote them before its settings were typed: a ratio with six decimals, a flag as 1 or 0
	store->write("Font", "TextSize", "30");
	store->write("Font", "ListSize", "100");
	store->write("Splitter", "PanelRatio", "0.300000");
	store->write("Output", "Visible", "1");
	store->write("View", "WordWrap", "0");
	store->write("View", "SpellCheck", "1");
	store->write("dd", "Configuration", "both");

	const auto state = create_test_app();
	should::is_equal_true(state->load_settings(store), "the store it is given is read");
	should::is_equal(30, state->_styles.text_font_height, "a size");
	should::is_equal(72, state->_styles.list_font_height, "kept within its range");
	should::is_equal_true(state->_panel_splitter._ratio == 0.3, "a ratio");
	should::is_equal_true(state->_output_visible, "a flag set");
	should::is_equal(false, state->word_wrap(), "and one cleared");
	should::is_equal_true(state->_spell_check_mode == spell_check_mode::enabled, "the spell check mode");
	should::is_equal("both", state->_dd_config, "the configuration");

	state->_panel_splitter._ratio = 0.25;
	state->_output_visible = false;
	state->save_config();
	const auto next = create_test_app();
	(void)next->load_settings(store);
	should::is_equal(30, next->_styles.text_font_height, "what it writes reads back: a size");
	should::is_equal_true(next->_panel_splitter._ratio == 0.25, "a ratio");
	should::is_equal(false, next->_output_visible, "a flag");
	should::is_equal(false, next->word_wrap(), "another");
	should::is_equal("both", next->_dd_config, "and text");

	remove_test_root(root);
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

static void should_select_search_match_after_deferred_load()
{
	const auto root = create_temp_test_root();
	const auto file = core::folder_path{root.str()}.combine_file_ext("match", "txt");
	write_test_text_file(file, "alpha\r\nbeta needle gamma\r\n");

	deferred_executor deferred;
	const auto state = std::make_shared<app_state>(deferred.executor());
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
	const auto state = std::make_shared<app_state>(deferred.executor());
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

static std::shared_ptr<app_state> create_wrapped_test_app()
{
	const auto state = create_test_app();
	auto host = std::make_shared<stub_control_host>();
	auto input = std::make_shared<ui::input_manager>(host.get());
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

static std::string wrap_shape(const std::shared_ptr<app_state>& state)
{
	std::string shape;
	for (int i = 0; i < static_cast<int>(state->doc()->size()); i++)
		shape += std::format("{},", state->_doc_view->line_visual_rows(i));
	return shape;
}

static void should_match_a_full_rebuild(const std::shared_ptr<app_state>& state, const std::string_view message)
{
	state->_doc_view->layout();
	const auto spliced = wrap_shape(state);

	state->_doc_view->mark_wrap_dirty_all();
	state->_doc_view->layout();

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

	should_match_a_full_rebuild(state, "wrap after splitting a line");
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

	should_match_a_full_rebuild(state, "wrap after joining two lines");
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

	should_match_a_full_rebuild(state, "wrap after deleting a multi-line selection");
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

	should_match_a_full_rebuild(state, "wrap after inserting a block");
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
	should_match_a_full_rebuild(state, "wrap after undo");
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
	should_match_a_full_rebuild(state, "wrap after an edit below a later split");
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
	headless_control_fixture controls;
	controls.attach(state->_search_view);

	list_view_item_ptr last;
	auto header = false;
	auto result = false;
	for (auto y = 0; y < 400; y += 2)
	{
		const auto row = search.selection_from_point({20, y});
		if (!row || row == last) continue;
		last = row;
		controls.input->context_menu({20, y});
		const auto& menu = controls.host->last_menu;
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
	const auto parsed = json::parse(R"({"schema":1,"id":42,"project":{"name":"dde"}})");
	should::is_equal_true(parsed.ok, "parsed");

	const auto& root = parsed.root;
	should::is_equal(1, static_cast<int>(root["schema"].integer()), "first member");
	should::is_equal(42, static_cast<int>(root["id"].integer()), "integer member");
	should::is_equal("dde", root["project"]["name"].text(), "nested member");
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
		                                                          {&panes.document, "document"},
		                                                          {&panes.output, "output"}};

		for (const auto& [rect, name] : all)
		{
			// The Output rectangle is left empty when the pane is hidden.
			if (!state->_output_visible && name[0] == 'o' && rect->left == 0 && rect->right == 0 && rect->bottom == 0)
				continue;

			should::is_equal_true(rect->right >= rect->left,
			                      std::format("{} pane never inverts horizontally {}", name, where));
			should::is_equal_true(rect->bottom >= rect->top,
			                      std::format("{} pane never inverts vertically {}", name, where));
			should::is_equal_true(rect->left >= bounds.left && rect->right <= bounds.right,
			                      std::format("{} pane stays inside the window {}", name, where));
		}
	};

	for (const auto visible : {false, true})
	{
		state->_output_visible = visible;
		for (const auto ratio : {ui::split_element::min_ratio, 0.2, 0.5, 0.72, ui::split_element::max_ratio})
		{
			state->_panel_splitter._ratio = ratio;
			state->_output_splitter._ratio = ratio;

			// Narrow windows are the interesting ones: a splitter bar is a fixed
			// number of pixels while the split itself is a fraction of the width,
			// so below some width the bar is wider than the pane beside it.
			for (int width = 0; width <= 320; ++width) check_panes(core::recti{0, 0, width, 600}, "in a narrow window");

			for (const auto height : {0, 1, 8, 600}) check_panes(core::recti{0, 0, 1000, height}, "in a short window");
		}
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
	headless_control_fixture controls;
	controls.attach(state->_files_view);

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
		return controls.host->last_menu;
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
	headless_control_fixture controls;
	controls.attach(state->_files_view);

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
	const auto expected =
		platform::can_recycle({file}, {})
			? std::format("Move 'gone.txt' to the {}?", wastebasket)
			: std::format("'gone.txt' cannot be moved to the {}. Delete it permanently?", wastebasket);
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
	const auto item = [&](const core::file_path& path) { return find_test_item(state->root_item(), path); };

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

	state->show_output_panel(true);
	state->set_focus(view_focus::output);
	state->focus_changed(false, {});
	state->focus_changed(true, {});
	should::is_equal(static_cast<int>(view_focus::output), static_cast<int>(state->_focus),
	                 "the Output pane gets focus back after activation");

	// A pane that is no longer shown cannot take it
	state->show_output_panel(false);
	state->focus_changed(false, {});
	state->focus_changed(true, {});
	should::is_equal(static_cast<int>(view_focus::text), static_cast<int>(state->_focus),
	                 "a hidden Output pane falls back to the editor");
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
	headless_control_fixture controls;
	controls.attach(state->_search_view);
	controls.input->pointer_down({.loc = {10, 10}});
	controls.input->text_input("x");
	view.populate();
	const auto& styles = state->styles();
	const auto count_top = styles.edit_box_margin + styles.edit_font.size + styles.edit_box_inner_pad * 2 + 2;
	const auto count_bottom = count_top + measure.metrics.char_height;

	for (auto y = count_top; y < count_bottom; ++y)
		should::is_equal_true(view.selection_from_point({10, y}) == nullptr,
		                      std::format("no row under the result count at y={}", y));

	bool row_after_count = false;
	for (auto y = count_bottom; y < 600; ++y) row_after_count |= view.selection_from_point({10, y}) != nullptr;
	should::is_equal_true(row_after_count, "the rows follow it");
}

static void should_step_through_diagnostics()
{
	using state = app_state;

	should::is_equal(-1, state::step_diagnostic_index(0, -1, 1), "nothing to visit");
	should::is_equal(0, state::step_diagnostic_index(3, -1, 1), "forward starts at the first");
	should::is_equal(2, state::step_diagnostic_index(3, -1, -1), "backward starts at the last");
	should::is_equal(1, state::step_diagnostic_index(3, 0, 1));
	should::is_equal(0, state::step_diagnostic_index(3, 2, 1), "and wraps round");
	should::is_equal(2, state::step_diagnostic_index(3, 0, -1), "in both directions");
}

static void should_resolve_a_diagnostic_path()
{
	const core::file_path root{R"(C:\root)"};

	should::is_equal(spelled(R"(C:\root\src\a.cpp)"), app_state::resolve_diagnostic_path(root, "src/a.cpp").str(),
	                 "a relative path is rooted at the working directory");
	should::is_equal(spelled(R"(D:\other\b.cpp)"), app_state::resolve_diagnostic_path(root, R"(D:\other\b.cpp)").str(),
	                 "an absolute path is left alone");
	should::is_equal(spelled(R"(\\server\share\c.cpp)"),
	                 app_state::resolve_diagnostic_path(root, R"(\\server\share\c.cpp)").str(), "and so is a UNC path");
	if constexpr (!core::windows_path_semantics)
		should::is_equal("/other/d.cpp", app_state::resolve_diagnostic_path(root, "/other/d.cpp").str(),
		                 "and one from the root, as GCC names most files");
	should::is_equal_true(app_state::resolve_diagnostic_path(root, "").is_empty(), "no file, no path");
	should::is_equal_true(app_state::resolve_diagnostic_path({}, "a.cpp").is_empty(), "nor without a root");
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
	const auto state = std::make_shared<app_state>(platform::executor::immediate());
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
	const auto state = std::make_shared<app_state>(platform::executor::immediate());

	should::is_equal(false, state->can_go_back(), "nowhere to go back to at first");
	should::is_equal(false, state->can_go_forward());

	state->go_back(); // reports, and does not reach for an empty stack

	state->_active_item = std::make_shared<index_item>(core::file_path{R"(C:\root\a.cpp)"}, "a.cpp", false, nullptr);
	state->record_location();

	should::is_equal_true(state->can_go_back(), "a jump remembers where it left");
	should::is_equal(false, state->can_go_forward(), "and discards anything that was ahead");
}

static std::shared_ptr<app_state> create_navigation_app(platform::executor executor = platform::executor::immediate())
{
	const auto state = std::make_shared<app_state>(std::move(executor));
	state->set_root(std::make_shared<index_item>(core::file_path{R"(C:\navigation-unit-tests)"}, "root", true));
	state->set_focus(view_focus::text);
	return state;
}

static index_item_ptr add_navigation_document(const std::shared_ptr<app_state>& state, const std::string_view name,
                                              const std::string_view text)
{
	const auto path = core::folder_path{state->root_item()->path.str()}.combine_file(name);
	const auto item = std::make_shared<index_item>(path, std::string(path.name().sv()), false,
	                                               std::make_shared<document>(null_ev, text));
	state->root_item()->children.push_back(item);
	return item;
}

static void should_gate_navigation_to_the_cpp_editor()
{
	const auto state = create_navigation_app();
	const auto item = add_navigation_document(state, "test.cpp", "void f();");
	state->set_active_item(item);
	auto definition = state->command_menu_item(command_id::nav_go_to_definition);
	auto counterpart = state->command_menu_item(command_id::nav_switch_header_source);
	should::is_equal_true(definition->enable && counterpart->enable, "C++ editor is enabled");
	item->doc->read_only(true);
	should::is_equal_true(definition->enable, "read-only source still supports navigation");

	state->focus_changed(true, std::static_pointer_cast<ui::control>(state->_files_view));
	definition = state->command_menu_item(command_id::nav_go_to_definition);
	should::is_equal(false, definition->enable, "file and search lists do not navigate an invisible caret");
	state->_output_visible = true;
	state->focus_changed(true, std::static_pointer_cast<ui::control>(state->_output_view));
	definition = state->command_menu_item(command_id::nav_go_to_definition);
	counterpart = state->command_menu_item(command_id::nav_switch_header_source);
	should::is_equal(false, definition->enable, "the Output pane cannot navigate the editor");
	should::is_equal(false, counterpart->enable, "nor switch its file");
	state->focus_changed(true, std::static_pointer_cast<ui::control>(state->_doc_view));
	state->set_mode(view_mode::markdown_files);
	definition = state->command_menu_item(command_id::nav_go_to_definition);
	should::is_equal(false, definition->enable, "previews have no source caret");
	state->set_active_item(add_navigation_document(state, "test.txt", "f"));
	counterpart = state->command_menu_item(command_id::nav_switch_header_source);
	should::is_equal(false, counterpart->enable, "plain text is not a source file");
	should::is_equal_true(app_state::counterpart_names("test.txt").empty(), "unsupported extension has no counterpart");
}

static void should_display_navigation_shortcuts_as_named_keys()
{
	for (unsigned int i = 0; i < 12; ++i)
		should::is_equal(std::format("F{}", i + 1),
		                 platform::format_keyboard_accelerator({{platform::keys::F1 + i, 0}}), "function key name");
	should::is_equal("ctrl+F12", platform::format_keyboard_accelerator(
									 {{platform::keys::F12, platform::keyboard_accelerator_t::control}}));
	should::is_equal("shift+F8", platform::format_keyboard_accelerator(
									 {{platform::keys::F8, platform::keyboard_accelerator_t::shift}}));
	should::is_equal("alt+left", platform::format_keyboard_accelerator(
									 {{platform::keys::LEFT, platform::keyboard_accelerator_t::alt}}));
	should::is_equal("alt+right", platform::format_keyboard_accelerator(
									  {{platform::keys::RIGHT, platform::keyboard_accelerator_t::alt}}));
}

class navigation_test_view final : public edit_doc_view
{
public:
	explicit navigation_test_view(app_events& events) : edit_doc_view(events, events.styles(), &events) {}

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
	const auto caller = add_navigation_document(state, "caller.cpp", "caf\xC3\xA9 target other");
	const auto target = add_navigation_document(state, "target.cpp", "void target() {}");
	state->set_active_item(caller);
	state->_cpp_index = std::make_shared<cpp::index>();
	state->reindex_open_documents();
	const auto view = std::make_shared<navigation_test_view>(*state);
	view->set_buffer(caller->doc, highlight_for(caller->doc));
	state->_doc_view = view;
	stub_measure_context measure;
	static_cast<ui::element&>(*view).layout(measure, {0, 0, 480, 320});
	headless_control_fixture controls;
	controls.attach(view,
	                [&](const bool focused, const ui::control_ptr& child) { state->focus_changed(focused, child); });
	caller->doc->select(caller->doc->all());
	const auto selected = caller->doc->selection();
	const auto point = view->text_to_client({7, 0});
	state->set_focus(view_focus::output);
	controls.input->context_menu(point);
	const auto menu = controls.host->last_menu;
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
	should::is_equal(static_cast<int>(platform::keys::F12),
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
	const auto keyboard_menu = controls.host->last_menu;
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
	state->set_focus(view_focus::output);
	const auto output_menu = state->_output_view->on_popup_menu({});
	should::is_equal(false,
	                 std::ranges::any_of(output_menu, [](const ui::command_ptr& command)
	{ return is_command(command, command_id::nav_go_to_definition); }),
	                 "the Output pane's popup only copies and selects");
}

static void should_cycle_definitions_without_reranking_the_destination_first()
{
	const auto state = create_navigation_app();
	const auto a = add_navigation_document(state, "a.cpp", "void f() {}");
	const auto b = add_navigation_document(state, "b.cpp", "void f() {}");
	const auto c = add_navigation_document(state, "c.cpp", "void f() {}");
	state->set_active_item(c);
	c->doc->select(text_location{5, 0});
	state->_cpp_index = std::make_shared<cpp::index>();
	state->go_to_definition();
	should::is_equal_true(state->active_item() == c, "current file wins first");
	state->go_to_definition();
	should::is_equal_true(state->active_item() == a, "next candidate");
	state->go_to_definition();
	should::is_equal_true(state->active_item() == b, "third candidate does not repeat the current file");
	state->go_to_definition();
	should::is_equal_true(state->active_item() == c, "cycle wraps");
	c->doc->select(text_location{5, 0});
	state->go_to_definition();
	should::is_equal_true(state->active_item() == c, "moving the caret starts a fresh lookup");
	should::is_equal_true(state->message_bar_text().find("1 of 3") != std::string_view::npos &&
	                          state->message_bar_text().find("press F12 for the next") != std::string_view::npos,
	                      "the message names the key for the next, however Go to Definition was reached");
}

// A qualified name means what its qualifier's scope declares, so std::string never lands on some other string in the
// folder, and after . or -> a class's member is meant rather than a free function of the same name
static void should_follow_a_qualified_name_to_its_scope()
{
	const auto state = create_navigation_app();
	const auto header = add_navigation_document(
		state, "json.h",
		"namespace json\n{\n\tstruct value\n\t{\n\t\tstd::string string() const;\n\t\tint size() const;\n\t};\n}\n"
		"int size(int n);\n");
	const auto caller = add_navigation_document(
		state, "caller.cpp", "std::string s = text();\nauto n = v.size();\nauto t = &json::value::string;\n");
	state->set_active_item(caller);
	state->_cpp_index = std::make_shared<cpp::index>();

	caller->doc->select(text_location{7, 0});
	state->go_to_definition();
	should::is_equal_true(state->active_item() == caller, "std::string does not go to json's string");
	should::is_equal("std::string is in the C++ standard library, outside this folder.",
	                 std::string(state->message_bar_text()), "and says where std::string is");

	caller->doc->select(text_location{24, 2});
	state->go_to_definition();
	should::is_equal_true(state->active_item() == header, "json::value::string goes to json's string");
	should::is_equal(4, header->doc->cursor_pos().y, "on the line declaring it");

	state->set_active_item(caller);
	caller->doc->select(text_location{12, 1});
	state->go_to_definition();
	should::is_equal_true(state->active_item() == header, "v.size() goes to the member");
	should::is_equal(5, header->doc->cursor_pos().y, "rather than the free function of the same name");
}

static void should_refresh_unsaved_and_undone_inactive_sources()
{
	const auto state = create_navigation_app();
	const auto header = add_navigation_document(state, "test.h", "void before();");
	const auto caller = add_navigation_document(state, "test.cpp", "after");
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
	const auto old = add_navigation_document(state, "old.cpp", "void old_name();");
	state->set_active_item(old);
	state->record_location();
	state->rebuild_cpp_index();
	state->set_root(std::make_shared<index_item>(core::file_path{R"(C:\another-navigation-root)"}, "next", true));
	state->rebuild_cpp_index();
	deferred.pump();
	should::is_equal_true(!state->_cpp_index, "empty new root cannot receive the previous worker result");
	should::is_equal(false, state->can_go_back(), "old root history is cleared");

	const auto fresh = add_navigation_document(state, "fresh.cpp", "void initial();");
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
	const auto a = add_navigation_document(state, "a.cpp", "caf\xC3\xA9");
	const auto b = add_navigation_document(state, "b.cpp", "void b();");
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
	const auto header = add_navigation_document(state, "test.h", "void f();");
	const auto deleted = add_navigation_document(state, "test.cpp", "");
	deleted->is_deleted = true;
	const auto sibling = add_navigation_document(state, "test.cc", "void f() {}");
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
	const auto caller = add_navigation_document(state, "caller.cpp", "loaded");
	state->set_active_item(caller);
	state->rebuild_cpp_index();
	deferred.pump();
	should::is_equal(size_t{1}, state->_cpp_index->find("loaded").size(), "disk index decodes UTF-16");

	state->go_to_definition();
	deferred.pump();
	should::is_equal_true(state->active_item() == target, "deferred definition opens the target");
	should::is_equal("loaded", target->doc->copy(), "symbol is selected after disk load");
	should::is_equal_true(state->message_bar_text().find("loaded") != std::string_view::npos,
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

// ── dd integration tests ───────────────────────────────────────────────────────────────

// What Import-PowerShellDataFile | ConvertTo-Json printed for real manifests in this workspace
// clang-format off
constexpr std::string_view dde_manifest =
	R"json({"targets":[{"debug-path":"exe/dde-64d.exe","kind":"gui","test-label":"dde","id":"dde","cmake-target":"dde","platforms":["x64-windows"],"release-path":"exe/dde-64.exe"}],"schema":1,"dependencies":{"owner":"application"},"build":{"x64-windows":{"release":"release","debug":"debug"}},"project":{"name":"dde","type":"gui","default-target":"dde"}})json";

constexpr std::string_view imagewalker_manifest =
	R"json({"targets":[{"test-label":"iw10","cmake-target":"imagewalker10","release-path":"exe/imagewalker10.exe","id":"iw10","debug-path":"exe/imagewalker10d.exe","kind":"gui"},{"test-label":"iw20","cmake-target":"imagewalker20","release-path":"exe/imagewalker20.exe","id":"iw20","debug-path":"exe/imagewalker20d.exe","kind":"gui"},{"test-label":"iw22","cmake-target":"imagewalker22","release-path":"exe/imagewalker22.exe","id":"iw22","debug-path":"exe/imagewalker22d.exe","kind":"gui"},{"test-label":"iw23","cmake-target":"imagewalker23","release-path":"exe/imagewalker23.exe","id":"iw23","debug-path":"exe/imagewalker23d.exe","kind":"gui"},{"test-label":"iw30","cmake-target":"imagewalker30","release-path":"exe/imagewalker30.exe","id":"iw30","debug-path":"exe/imagewalker30d.exe","kind":"gui"}],"commands":{"check-help":{"timeout-secs":600,"description":"Validate help links and strictly rebuild the CHM","script":"tools/dd-project.ps1","effects":"write","supports-dry-run":true,"platforms":["x64-windows"]},"test-app":{"timeout-secs":1800,"parameters":{"app":{"default":"iw30","choices":["iw10","iw20","iw22","iw23","iw30"],"type":"string"}},"description":"Build both configurations and run one application CTest suite","script":"tools/dd-project.ps1","effects":"write","supports-dry-run":true,"platforms":["x64-windows"]}},"build":{"x64-windows":{"release":"x64-release","debug":"x64-debug","ide":"vs"}},"project":{"name":"imagewalker","type":"gui","default-target":"iw30"},"requirements":{"tools":{"cmake":{"minimum":"3.28.0"},"python":{"minimum":"3.9.0"}},"msvc":{"components":["Microsoft.VisualStudio.Component.VC.ATL"],"minimum":"18.0"}},"dependencies":{"owner":"application"},"schema":1})json";

constexpr std::string_view libfiles_manifest =
	R"json({"build":{"x64-linux":{"release":"linux-release","debug":"linux-debug"},"x64-windows":{"release":"windows-release","debug":"windows-debug"}},"dependencies":{"owner":"dd"},"project":{"default-target":"libfiles","type":"library","name":"libfiles"},"schema":1,"targets":[{"cmake-target":"libfiles","id":"libfiles","release-path":"build/{platform}/release/{libprefix}files{lib}","test-label":"libfiles","kind":"library","debug-path":"build/{platform}/debug/{libprefix}files{lib}"}]})json";

constexpr std::string_view lib64_manifest =
	R"json({"schema":1,"dependencies":{"owner":"dd"},"build":{"x64-windows":{"debug":"debug","release":"release"}},"targets":[{"id":"lib","platforms":["x64-windows"],"test-label":"lib64","release-path":"build/release/{libprefix}lib64{lib}","cmake-target":"lib64","debug-path":"build/debug/{libprefix}lib64{lib}","kind":"library"},{"id":"app","platforms":["x64-windows"],"test-label":"lib64","release-path":"bin/app8bit64r{exe}","cmake-target":"app8bit","debug-path":"bin/app8bit64d{exe}","kind":"gui"}],"project":{"type":"gui","default-target":"app","name":"lib64"}})json";

constexpr std::string_view potato_manifest =
	R"json({"commands":{"layout":{"timeout-secs":600,"description":"Run the layout engine over an HTML file in the project and report the box tree. Offline.","script":"cmake/project-command.ps1","supports-dry-run":true,"parameters":{"width":{"type":"integer","description":"Viewport width in pixels."},"trace":{"type":"boolean","description":"Verbose layout trace (-v)."},"dump":{"type":"integer","description":"Dump depth."},"config":{"type":"string","choices":["debug","release"],"default":"release"},"file":{"type":"string","description":"HTML file inside the project."}},"effects":"read"},"analyze-wiki-css":{"timeout-secs":300,"description":"Fetch Wikipedia's vector-2022 stylesheet and extract its :root custom properties. Network.","script":"cmake/project-command.ps1","supports-dry-run":true,"parameters":{},"effects":"read"}},"dependencies":{"owner":"dd"},"schema":1,"build":{"x64-windows":{"release":"release","debug":"debug"}},"project":{"default-target":"app","name":"potato","type":"gui"},"targets":[{"kind":"library","test-label":"potato","debug-path":"build/debug/{libprefix}webvis{lib}","id":"lib","release-path":"build/release/{libprefix}webvis{lib}","cmake-target":"webvis","platforms":["x64-windows"]},{"kind":"gui","test-label":"potato","debug-path":"Exe/potato-64d{exe}","id":"app","release-path":"Exe/potato-64{exe}","cmake-target":"potato","platforms":["x64-windows"]}]})json";

constexpr std::string_view libdos_commands =
	R"json({"commands":{"bench":{"timeout-secs":1800,"supports-dry-run":true,"script":"cmake/project-command.ps1","description":"Compile a C source with libdos's own compiler and run it. Defaults to cc/bench/bench.c run natively; --exe emits an executable first.","effects":"write","parameters":{"source":{"description":"C source inside the project.","type":"string","default":"cc/bench/bench.c"},"config":{"choices":["debug","release"],"type":"string","default":"release"},"exe":{"description":"Emit an executable into exe/ instead of running natively.","type":"boolean"}}}}})json";
// clang-format on

static void should_read_a_dd_manifest()
{
	const auto project = dd::parse_manifest(dde_manifest, "x64-windows");

	should::is_equal_true(project.manifest, "the manifest was read");
	should::is_equal("dde", project.name);
	should::is_equal("dde", project.default_target);
	should::is_equal(size_t{1}, project.targets.size(), "one target");
	should::is_equal("gui", project.targets[0].kind);
	should::is_equal_true(project.targets[0].runnable(), "a Windows GUI target runs on Windows");
	should::is_equal(size_t{1}, project.test_labels().size());
	should::is_equal("dde", project.test_labels()[0]);
	should::is_equal("dde", project.run_target(), "Run starts the default target");
	should::is_equal_true(project.commands.empty(), "no project commands");

	const auto on_linux = dd::parse_manifest(dde_manifest, "x64-linux");
	should::is_equal(false, on_linux.targets[0].runnable(), "but not on Linux, which dd builds no GUI for");
	should::is_equal(false, on_linux.can_run(), "so there is nothing to run there");
	should::is_equal("dde", on_linux.test_labels()[0], "though its tests keep their label");
}

// ConvertTo-Json writes a one-element list as the element, and a hand-written manifest may too
static void should_read_lists_collapsed_into_single_values()
{
	const auto project = dd::parse_manifest(R"json({
		"project":{"name":"one","default-target":"app"},
		"targets":{"id":"app","kind":"cli","test-label":"app","platforms":"x64-windows"},
		"commands":{"bump":{"description":"Bump the version","effects":"write","platforms":"x64-windows",
			"parameters":{"part":{"type":"string","choices":"patch","default":"patch"}}}}})json",
	                                        "x64-windows");

	should::is_equal(size_t{1}, project.targets.size(), "a target written as an object is one target");
	should::is_equal_true(project.targets[0].runnable(), "and a platform written as a string still names this host");
	should::is_equal(size_t{1}, project.commands.size());
	should::is_equal_true(project.commands[0].runnable(), "the command's only parameter has a default");
	should::is_equal_true(project.commands[0].writes, "and it writes");

	const auto linux_only = R"json({"targets":{"id":"tool","kind":"cli","platforms":"x64-linux"}})json";
	should::is_equal(false, dd::parse_manifest(linux_only, "x64-windows").targets[0].runnable(),
	                 "a Linux-only target does not run on Windows");
	should::is_equal(false, dd::parse_manifest(linux_only, "x64-windows").can_run(), "so there is nothing to run");
	should::is_equal_true(dd::parse_manifest(linux_only, "x64-linux").can_run(), "and on Linux it runs");
}

// A target that names no platforms runs where dd builds its kind: a GUI on Windows alone
static void should_follow_dd_where_a_target_names_no_platforms()
{
	const auto manifest = R"json({"targets":[{"id":"app","kind":"gui"},{"id":"tool","kind":"cli"}],
		"commands":{"check":{"effects":"read"}}})json";

	const auto windows = dd::parse_manifest(manifest, "x64-windows");
	should::is_equal(size_t{2}, windows.runnable_targets().size(), "on Windows both run");

	const auto on_linux = dd::parse_manifest(manifest, "x64-linux");
	should::is_equal(size_t{1}, on_linux.runnable_targets().size(), "on Linux the GUI does not");
	should::is_equal("tool", on_linux.run_target(), "so Run starts the other");
	should::is_equal_true(on_linux.commands[0].runnable(), "and a command that names no platforms runs everywhere");
}

static void should_read_several_targets_and_commands()
{
	const auto project = dd::parse_manifest(imagewalker_manifest, "x64-windows");

	should::is_equal("imagewalker", project.name);
	should::is_equal(size_t{5}, project.runnable_targets().size(), "five applications");

	const auto labels = project.test_labels();
	should::is_equal(size_t{5}, labels.size(), "one label each");
	should::is_equal("iw10", labels.front(), "in the order they are declared");
	should::is_equal("iw30", labels.back());
	should::is_equal("iw30", project.run_target(), "the configured default");

	should::is_equal(size_t{2}, project.commands.size());
	should::is_equal("check-help", project.commands[0].name, "commands are sorted by name");
	should::is_equal("test-app", project.commands[1].name);
	should::is_equal_true(project.commands[0].writes && project.commands[0].supports_dry_run, "a previewable write");
	should::is_equal("Validate help links and strictly rebuild the CHM", project.commands[0].description);
	should::is_equal_true(project.commands[1].runnable(), "a parameter with a default needs nothing from the menu");
}

static void should_not_run_a_library()
{
	const auto library = dd::parse_manifest(libfiles_manifest);
	should::is_equal_true(library.manifest, "read");
	should::is_equal(false, library.can_run(), "a library-only project has nothing to run");
	should::is_equal("", library.run_target(), "not even its default target");
	should::is_equal("libfiles", library.test_labels()[0], "but its tests still have a label");

	const auto mixed = dd::parse_manifest(lib64_manifest, "x64-windows");
	should::is_equal_true(mixed.can_run(), "a library with an application beside it");
	should::is_equal(size_t{1}, mixed.runnable_targets().size(), "only the application runs");
	should::is_equal("app", mixed.run_target());
	should::is_equal(size_t{1}, mixed.test_labels().size(), "a label shared by two targets is offered once");

	// A default naming a library is no use to run, so the one runnable target is used
	// clang-format off
	const auto library_default = dd::parse_manifest(
		R"json({"project":{"default-target":"lib"},"targets":[{"id":"lib","kind":"library"},{"id":"demo","kind":"cli"}]})json");
	// clang-format on
	should::is_equal("demo", library_default.run_target());
}

static void should_degrade_an_unreadable_manifest_to_core_verbs()
{
	for (const auto text : {"", "not json", "[1,2]", "null", "\"text\"", "{\"targets\":["})
	{
		const auto project = dd::parse_manifest(text);
		should::is_equal(false, project.manifest, std::format("'{}' is not a manifest", text));
		should::is_equal_true(project.can_run(), "so dd decides what Run means");
		should::is_equal_true(project.commands.empty() && project.test_labels().empty(), "and nothing else is offered");
	}

	const auto empty = dd::parse_manifest(R"json({"schema":1})json");
	should::is_equal_true(empty.manifest, "missing sections are still a manifest");
	should::is_equal_true(empty.targets.empty() && empty.commands.empty(), "with nothing in them");

	const auto odd = dd::parse_manifest(
		R"json({"project":5,"targets":[5,{"id":"-x","kind":"cli"},{"id":"ok","kind":"cli"}],
		"commands":{"--yes":{"effects":"read"},"Bad":{"effects":"read"},"fine":{"effects":"read"},"also":7}})json");
	should::is_equal(size_t{1}, odd.targets.size(), "only a dd name is a target");
	should::is_equal("ok", odd.targets[0].id);
	should::is_equal(size_t{1}, odd.commands.size(), "and only a dd name is a command");
	should::is_equal("fine", odd.commands[0].name);
	should::is_equal(false, odd.commands[0].writes, "a command that says it reads runs without asking");
}

static void should_name_the_values_a_command_needs()
{
	const auto potato = dd::parse_manifest(potato_manifest);
	const auto& analyze = potato.commands[0];
	const auto& layout = potato.commands[1];

	should::is_equal("analyze-wiki-css", analyze.name);
	should::is_equal_true(analyze.runnable(), "no parameters, nothing needed");
	should::is_equal("layout", layout.name);
	should::is_equal(false, layout.runnable(), "the menu cannot supply a file or a width");

	const auto needs = layout.needs();
	should::is_equal(size_t{3}, needs.size(), "a flag can stay off and a default fills config");

	for (const auto name : {"--file", "--width", "--dump"})
		should::is_equal_true(std::ranges::find(needs, name) != needs.end(), std::format("{} is needed", name));

	const auto libdos = dd::parse_manifest(libdos_commands);
	should::is_equal_true(libdos.commands[0].runnable(), "bench runs on its defaults, with --exe off");

	const auto other = dd::parse_manifest(R"json({"commands":{
		"strict":{"effects":"read","parameters":{"verbose":{"type":"boolean","required":true}}},
		"elsewhere":{"effects":"read","platforms":["x64-linux"]}}})json",
	                                      "x64-windows");
	should::is_equal("elsewhere", other.commands[0].name);
	should::is_equal(false, other.commands[0].runnable(), "a command for another host");
	should::is_equal(false, other.commands[1].runnable(), "a required flag without a default");
}

static void should_build_the_dd_command_line()
{
	const core::file_path pwsh{R"(C:\tools\pwsh.exe)"};
	const core::file_path root{R"(C:\work\app)"};
	const auto cmd = dd::command_line(pwsh, root, {"test", "--label", "unit"});

	should::is_equal("dd test --label unit", cmd.name);
	should::is_equal(pwsh.str(), cmd.exe.str());
	should::is_equal(root.str(), cmd.working_dir.str(), "dd runs from the root");

	const std::vector<std::string> expected{"-NoProfile", "-NonInteractive", "-File", spelled(R"(C:\work\app\dd.ps1)"),
	                                        "test",       "--label",         "unit",  "--non-interactive"};
	should::is_equal(expected.size(), cmd.args.size(), "an argument array, one argument each");

	for (size_t i = 0; i < expected.size(); ++i)
		should::is_equal(expected[i], cmd.args[i], std::format("argument {}", i));
}

static void should_read_the_manifest_without_running_dd()
{
	const core::file_path root{R"(C:\it's a folder)"};
	const auto cmd = dd::manifest_probe(core::file_path{R"(C:\tools\pwsh.exe)"}, root);

	should::is_equal(root.str(), cmd.working_dir.str(), "the manifest is found from the working directory");
	should::is_equal(size_t{4}, cmd.args.size());
	should::is_equal("-Command", cmd.args[2]);
	should::is_equal_true(cmd.args[3].find("Import-PowerShellDataFile -LiteralPath ./dd.psd1") != std::string::npos,
	                      "it reads the data file");
	should::is_equal_true(cmd.args[3].find(root.str()) == std::string::npos, "and splices no path into the script");

	for (const auto& arg : cmd.args)
	{
		should::is_equal(false, arg == "-File", "no script is run");
		should::is_equal(false, arg.find("ExecutionPolicy") != std::string::npos, "and no policy is overridden");
	}
}

// A dd project on disk, opened by an app whose processes are fakes and whose questions the test answers
struct dd_fixture
{
	fake_spawner spawner;
	core::file_path root;
	std::shared_ptr<app_state> state;
	int answer = static_cast<int>(platform::message_box_result::no);
	std::vector<std::string> asked;

	// The manifest is read for Windows unless a test names another host, so the menu checks hold everywhere
	explicit dd_fixture(const std::string_view manifest = dde_manifest, const std::string_view host = "x64-windows")
	{
		root = create_temp_test_root();
		write_dd_driver(root);
		write_test_text_file(core::folder_path{root.str()}.combine_file("dd.psd1"), "@{ schema = 1 }\n");

		state = std::make_shared<app_state>(platform::executor::immediate());
		state->spawn = spawner.function();
		state->_pwsh = core::file_path{R"(C:\tools\pwsh.exe)"};
		state->_dd_host = host;
		state->ask_user = [this](const std::string_view text, uint32_t)
		{
			asked.emplace_back(text);
			return answer;
		};
		state->_startup_folder = root;
		state->set_root(app_state::load_index(root, {}));
		state->discover_dd(true);

		// Whatever the user's own configuration says, every test starts from the defaults
		state->_dd_config = "debug";
		state->show_output_panel(false);

		// Opening the folder read its manifest
		if (!manifest.empty())
		{
			auto& probe = running();
			probe.say(manifest);
			probe.exit_with(0);
		}
	}

	~dd_fixture()
	{
		if (state->_tools) state->_tools->stop_all();

		remove_test_root(root);
	}

	dd_fixture(const dd_fixture&) = delete;
	dd_fixture& operator=(const dd_fixture&) = delete;

	[[nodiscard]] std::string dd_line(const std::string_view args) const
	{
		return std::format("{} -NoProfile -NonInteractive -File {} {} --non-interactive", state->_pwsh.str(),
		                   core::folder_path{root.str()}.combine_file("dd.ps1").str(), args);
	}

	// Runs a command from the table, and says what it started, if anything
	std::string run(const command_id id)
	{
		const auto before = spawner.launched.size();
		run_enabled_command(*state, id, std::format("command {}", command_name(id)));
		return spawner.launched.size() > before ? spawner.launched.back() : std::string{};
	}

	// The newest process; one that has exited is gone, so a test asks only while it runs
	fake_process& running() { return *spawner.live.back(); }

	[[nodiscard]] std::string output(const int line) const
	{
		std::string text;
		(*state->_output_doc)[line].render(text);
		return text;
	}

	[[nodiscard]] int last_line() const { return static_cast<int>(state->_output_doc->size()) - 1; }
};

static void should_offer_dd_only_in_a_dd_project()
{
	const auto state = create_test_app();
	const auto root = create_temp_test_root();
	state->set_root(std::make_shared<index_item>(root, std::string(root.name().sv()), true));
	state->discover_dd(true);

	const auto menu = state->build_dd_menu();
	should::is_equal("(No dd.ps1 in this folder)", menu.front()->text, "the menu says why");
	should::is_equal(false, menu.front()->enable, "and the note is not a command");

	for (const auto id : {command_id::dd_build, command_id::dd_test, command_id::dd_run,
	                      command_id::dd_format, command_id::dd_clean, command_id::dd_doctor})
		should::is_equal(false, is_command_enabled(*state, id), "every dd command is disabled");

	// dd.ps1 is there, but nothing to run it with
	state->_dd_root = root;
	state->_pwsh = {};
	should::is_equal("(pwsh was not found on PATH)", state->build_dd_menu().front()->text, "a missing pwsh is named");
	should::is_equal(false, is_command_enabled(*state, command_id::dd_build), "and still nothing runs");

	remove_test_root(root);
}

static void should_discover_dd_from_the_manifest()
{
	dd_fixture dd{std::string_view{}};

	should::is_equal(size_t{1}, dd.spawner.launched.size(), "opening the folder read dd.psd1");
	const auto probe = dd.spawner.launched[0];
	should::is_equal_true(probe.find("Import-PowerShellDataFile") != std::string::npos, "as data");
	should::is_equal_true(probe.find("-File") == std::string::npos, "never by running dd.ps1");
	should::is_equal("(Reading dd.psd1...)", dd.state->build_dd_menu().front()->text, "the menu says it is reading");
	should::is_equal_true(is_command_enabled(*dd.state, command_id::dd_build), "dd's own verbs work meanwhile");

	dd.running().say(imagewalker_manifest);
	dd.running().exit_with(0);

	should::is_equal("imagewalker", dd.state->_dd.name, "the reply is the project");
	const auto menu = dd.state->build_dd_menu();
	should::is_equal("&Build", menu.front()->text, "nothing needs explaining once it is read");

	const auto submenu = [&](const std::string_view text) -> ui::command_ptr
	{
		const auto found = std::ranges::find_if(menu, [&](const ui::command_ptr& command)
		{ return command && command->text == text; });
		should::is_equal_true(found != menu.end(), std::format("the menu has {}", text));
		return found == menu.end() ? ui::command_ptr{} : *found;
	};

	should::is_equal(size_t{5}, ui_command_children(submenu("Run &Target")).size(), "a Run item per application");
	should::is_equal_true(std::ranges::none_of(menu, [](const ui::command_ptr& command)
	{ return command && (command->text == "&Launch" || command->text == "&Launch Target"); }),
	                      "Run is the only way to start a target");
	should::is_equal(size_t{6}, ui_command_children(submenu("Test &Label")).size(), "All and each label");
	should::is_equal(size_t{2}, ui_command_children(submenu("&Project Commands")).size(), "and the project's commands");

	dd.state->discover_dd();
	should::is_equal(size_t{1}, dd.spawner.launched.size(), "an unchanged manifest is not read twice");

	run_enabled_command(*dd.state, command_id::dd_refresh, "Refresh dd");
	should::is_equal(size_t{2}, dd.spawner.launched.size(), "Refresh dd reads it again");

	// The folder changes before the reply arrives, so the reply is about a folder no longer open
	const auto other = create_temp_test_root();
	dd.state->set_root(std::make_shared<index_item>(other, std::string(other.name().sv()), true));
	dd.state->discover_dd();
	dd.running().say(dde_manifest);
	dd.running().exit_with(0);
	should::is_equal_true(dd.state->_dd_root.is_empty(), "the new folder has no dd.ps1");
	should::is_equal("", dd.state->_dd.name, "and the old folder's reply changed nothing");
	remove_test_root(other);
}

// On Linux dd runs no GUI target, so Run has nothing to start; Build and Test still go to dd, which decides
static void should_build_but_not_run_a_windows_gui_on_linux()
{
	dd_fixture dd{dde_manifest, "x64-linux"};

	should::is_equal(dd.dd_line("build debug"), dd.run(command_id::dd_build), "Build goes to dd as on Windows");
	dd.running().exit_with(0);
	should::is_equal(dd.dd_line("test"), dd.run(command_id::dd_test), "and so does Test");
	dd.running().exit_with(0);
	should::is_equal(false, is_command_enabled(*dd.state, command_id::dd_run), "Run has nothing to start");
}

static void should_run_dd_from_the_menu_and_keys()
{
	dd_fixture dd;

	should::is_equal(dd.dd_line("build debug"), dd.run(command_id::dd_build), "F7 builds the chosen configuration");
	dd.running().exit_with(0);

	run_enabled_command(*dd.state, command_id::dd_config_both, "Configuration > Both");
	should::is_equal_true(dd.state->command_menu_item(command_id::dd_config_both)->checked, "Both is checked");
	should::is_equal(false, dd.state->command_menu_item(command_id::dd_config_debug)->checked, "and only Both");
	should::is_equal(dd.dd_line("build both"), dd.run(command_id::dd_build));
	dd.running().exit_with(0);

	should::is_equal(dd.dd_line("test"), dd.run(command_id::dd_test), "every test by default");
	dd.running().exit_with(0);

	// Choosing a label from the generated submenu narrows the next test run
	const auto menu = dd.state->build_dd_menu();
	const auto labels_it = std::ranges::find_if(menu, [](const ui::command_ptr& command)
	{ return command && command->text == "Test &Label"; });
	should::is_equal_true(labels_it != menu.end(), "the label submenu exists");
	const auto labels = labels_it == menu.end() ? std::vector<ui::command_ptr>{} : ui_command_children(*labels_it);
	should::is_equal("dde", labels[1]->text);
	labels[1]->invoke();
	should::is_equal_true(labels[1]->checked, "the label is checked");
	should::is_equal(dd.dd_line("test --label dde"), dd.run(command_id::dd_test));
	dd.running().exit_with(0);

	should::is_equal(dd.dd_line("run dde"), dd.run(command_id::dd_run), "Ctrl+F5 runs the default target");
	dd.running().exit_with(0);
	should::is_equal(dd.dd_line("fmt"), dd.run(command_id::dd_format));
	dd.running().exit_with(0);
	should::is_equal(dd.dd_line("doctor"), dd.run(command_id::dd_doctor));
	dd.running().exit_with(0);
	should::is_equal(dd.dd_line("targets"), dd.run(command_id::dd_targets));
	dd.running().exit_with(0);
	should::is_equal(dd.dd_line("dep list"), dd.run(command_id::dd_dependencies));
	dd.running().exit_with(0);

	// Clean always asks, and passes --yes only once it has been answered
	should::is_equal("", dd.run(command_id::dd_clean), "a declined clean runs nothing");
	should::is_equal_true(dd.asked.back().find("dd clean both --yes") != std::string::npos,
	                      "the question names the command");
	dd.answer = static_cast<int>(platform::message_box_result::yes);
	should::is_equal(dd.dd_line("clean both --yes"), dd.run(command_id::dd_clean));
	dd.running().exit_with(0);
}

static void should_run_project_commands_as_declared()
{
	dd_fixture dd{R"json({"project":{"name":"p"},"targets":[{"id":"app","kind":"gui"}],"commands":{
		"evaluate":{"description":"Score the samples","effects":"read"},
		"check-help":{"description":"Rebuild the help","effects":"write","supports-dry-run":true},
		"bump":{"description":"Bump the version","effects":"write"},
		"layout":{"description":"Lay out a file","effects":"read","parameters":{"file":{"type":"string"}}}}})json"};

	const auto menu = dd.state->build_dd_menu();
	const auto project_menu_it = std::ranges::find_if(menu, [](const ui::command_ptr& command)
	{ return command && command->text == "&Project Commands"; });
	should::is_equal_true(project_menu_it != menu.end(), "project submenu exists");
	const auto commands = project_menu_it == menu.end() ? std::vector<ui::command_ptr>{}
	                                                    : ui_command_children(*project_menu_it);

	const auto item = [&](const std::string_view name) -> ui::command_ptr
	{
		const auto found = std::ranges::find_if(commands, [&](const ui::command_ptr& command)
		{ return command && command->text.starts_with(name); });
		should::is_equal_true(found != commands.end(), std::format("{} is offered", name));
		return found == commands.end() ? ui::command_ptr{} : *found;
	};

	const auto start = [&](const std::string_view name)
	{
		const auto before = dd.spawner.launched.size();
		item(name)->invoke();

		if (dd.spawner.launched.size() == before) return std::string{};

		dd.running().exit_with(0);
		return dd.spawner.launched.back();
	};

	should::is_equal(dd.dd_line("evaluate"), start("evaluate"), "a read command runs as it is");
	should::is_equal_true(dd.asked.empty(), "without a question");

	dd.answer = static_cast<int>(platform::message_box_result::yes);
	should::is_equal(dd.dd_line("check-help --yes"), start("check-help"),
	                 "a write command runs with --yes once allowed");
	dd.answer = static_cast<int>(platform::message_box_result::no);
	should::is_equal(dd.dd_line("check-help --dry-run"), start("check-help"), "No previews one that can be previewed");
	dd.answer = static_cast<int>(platform::message_box_result::cancel);
	should::is_equal("", start("check-help"), "and Cancel runs nothing");

	dd.answer = static_cast<int>(platform::message_box_result::no);
	should::is_equal("", start("bump"), "a write command with no preview runs only on Yes");
	should::is_equal_true(dd.asked.back().find("Bump the version") != std::string::npos, "the question describes it");
	dd.answer = static_cast<int>(platform::message_box_result::yes);
	should::is_equal(dd.dd_line("bump --yes"), start("bump"));

	should::is_equal("bump...", item("bump")->text, "one that writes asks first");
	should::is_equal("layout (needs --file)", item("layout")->text, "one that needs a value says which");
	should::is_equal(false, item("layout")->enable, "and cannot be chosen");
}

static void should_keep_every_binding_unique()
{
	const auto state = create_test_app();
	const auto& commands = state->get_commands();
	std::map<std::tuple<char32_t, uint32_t, char32_t, uint32_t>, std::string> seen;

	const auto same = [](const platform::keyboard_accelerator_t& a, const platform::keyboard_accelerator_t& b)
	{
		return a.key == b.key && a.key_state == b.key_state;
	};
	// The command a key runs alone, enabled or not: never a chord's
	const auto alone = [&](const platform::keyboard_accelerator_t& key) -> const command_def*
	{
		const auto found = std::ranges::find_if(commands.defs(), [&](const command_def& def)
		{
			return def.command->chord.key == 0 &&
			       std::ranges::any_of(def.command->accelerators, [&](const auto& a) { return same(a, key); });
		});
		return found == commands.defs().end() ? nullptr : &*found;
	};

	for (const auto& def : commands.defs())
	{
		const auto& c = *def.command;
		for (const auto& binding : c.accelerators)
		{
			// A chord's second key is its own beside the first, so Ctrl+K Ctrl+O and Ctrl+O are two bindings
			const auto [found, added] = seen.emplace(std::tuple{c.chord.key, c.chord.key_state, binding.key,
			                                                    binding.key_state},
			                                         c.text);
			should::is_equal_true(added, std::format("{} is bound to both '{}' and '{}'", ui::accelerator_text(c),
			                                         found->second, c.text));
		}

		// A chord whose first key is a command's own could never be finished
		if (c.chord.key != 0)
			should::is_equal_true(!alone(c.chord), std::format("{} starts '{}' and nothing else",
			                                                   dde::format_accelerator(c.chord), c.text));
	}

	// Generated items take no key, so no manifest can add a conflict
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
	bound({platform::keys::F7, dde::key_mod::none}, command_id::dd_build);
	bound({'B', dde::key_mod::ctrl | dde::key_mod::shift}, command_id::dd_build);
	bound({'T', dde::key_mod::ctrl | dde::key_mod::shift}, command_id::dd_test);
	bound({platform::keys::F5, dde::key_mod::ctrl}, command_id::dd_run);
	bound({platform::keys::F5, dde::key_mod::shift}, command_id::dd_stop);
	bound({platform::keys::F8, dde::key_mod::none}, command_id::dd_next_diagnostic);
	bound({platform::keys::F8, dde::key_mod::shift}, command_id::dd_prev_diagnostic);
	bound({platform::keys::F3, dde::key_mod::none}, command_id::view_next_result);
	bound({'U', dde::key_mod::ctrl | dde::key_mod::shift}, command_id::view_toggle_output);

	// VS Code's keys for the address box, and where the two they displaced went
	bound({'P', dde::key_mod::ctrl}, command_id::nav_quick_open);
	bound({'P', dde::key_mod::ctrl | dde::key_mod::shift}, command_id::nav_command_palette);
	bound({'G', dde::key_mod::ctrl}, command_id::nav_go_to_line);
	bound({'O', dde::key_mod::ctrl | dde::key_mod::shift}, command_id::nav_go_to_symbol);
	bound({'T', dde::key_mod::ctrl}, command_id::nav_go_to_workspace_symbol);
	bound({platform::keys::F7, dde::key_mod::shift}, command_id::edit_spell_check);
	const auto* tests = commands.find(command_id::help_run_tests);
	should::is_equal_true(tests && tests->command->accelerators.empty(),
	                      "Run Tests is on the menu and in the palette, with no key");

	// Edge's and Chrome's key for the main menu, their full screen, and VS Code's chord for Open Folder
	bound({'F', dde::key_mod::alt}, command_id::app_menu);
	bound({platform::keys::F11, dde::key_mod::none}, command_id::view_full_screen);
	const auto* folder = commands.find(command_id::file_open_folder);
	should::is_equal_true(folder && same(folder->command->chord, dde::accelerator('K', dde::key_mod::ctrl)) &&
	                          folder->command->accelerators.size() == 1 &&
	                          same(folder->command->accelerators.front(), dde::accelerator('O', dde::key_mod::ctrl)),
	                      "Ctrl+K Ctrl+O is Open Folder");
	should::is_equal("ctrl+K ctrl+O", folder ? ui::accelerator_text(*folder->command) : std::string{},
	                 "and says so as two keys");
	should::is_equal_true(alone(dde::accelerator('O', dde::key_mod::ctrl)) == commands.find(command_id::file_open),
	                      "while Ctrl+O alone is still Open File");
	should::is_equal_true(!alone(dde::accelerator('K', dde::key_mod::ctrl)), "and Ctrl+K only starts the chord");
}

// About lists the table's keys as the keyboard reference: a chord as its two keys, a second binding after "or"
static void should_list_every_key_in_about()
{
	const auto state = create_test_app();
	(void)state->on_about();
	const auto text = state->doc()->str();
	const auto lists = [&text](const std::string_view line)
	{
		return text.find(line) != std::string::npos;
	};
	should::is_equal_true(lists("- **ctrl+N** Create a new document\n"), "a key and what it does");
	should::is_equal_true(lists("- **ctrl+K ctrl+O** Open a folder as the workspace\n"), "a chord as its two keys");
	should::is_equal_true(lists("- **ctrl+Z or alt+backspace** Undo the last edit\n"),
	                      "a second binding after the first");
	should::is_equal(false, lists("Run all tests"), "and a command with no key not at all");
}

// ── The window's bars, the workspace, git and quick open ──────────────────────────────

// A window with none behind it, as ImageWalker's tests have one: it lays its host out at its size when asked, as a
// window does, and keeps the menus dropped down from it for the test to choose from
class recording_frame final : public ui::null_frame
{
public:
	std::weak_ptr<ui::frame_host> host;
	core::sizei extent{1280, 800};
	std::string shown_title;
	int layouts = 0;
	std::vector<std::vector<ui::command_ptr>> menus;

	std::string title() const override { return shown_title; }
	void title(const std::string_view value) override { shown_title = value; }
	core::sizei client_extent() const override { return extent; }
	void track_menu(core::recti, const std::vector<ui::command_ptr>& commands) override { menus.push_back(commands); }

	void layout() override
	{
		++layouts;
		ui::test::fake_measure_context measure;
		if (const auto h = host.lock()) h->on_window_layout(measure, extent, false);
	}
};

static std::shared_ptr<recording_frame> attach_recording_frame(const std::shared_ptr<app_state>& state)
{
	auto frame = std::make_shared<recording_frame>();
	frame->host = std::static_pointer_cast<ui::frame_host>(state);
	state->_frame = frame;
	state->build_window_content();
	frame->layout();
	return frame;
}

static std::string target_name(const app_state& state)
{
	const auto* repo = state.target_repository();
	return repo ? repo->name : std::string("(none)");
}

static void should_put_the_menus_behind_the_title_bar()
{
	const auto state = create_test_app();
	const auto frame = attach_recording_frame(state);

	std::vector<ui::element_ptr> parts;
	state->_root_element->visit_children([&](const ui::element_ptr& e) { parts.push_back(e); });
	should::is_equal(size_t{3}, parts.size(), "the title bar, the panes and the status bar, and no menu bar");
	should::is_equal_true(parts[0] == state->_title_bar && parts[2] == state->_status_bar, "in that order");
	should::is_equal_true(state->_root_element->bounds == core::recti(frame->extent),
	                      "the resize hit band does not inset the window's layout");

	const auto& wide = state->_title_bar->arrangement();
	should::is_equal_true(wide.leading == state->_history_bar, "Back and Forward lead");
	should::is_equal_true(wide.trailing == state->_actions_bar, "dd's buttons follow the address");
	should::is_equal_true(std::abs(wide.address.center().x - 640) <= 2, "the address box is centred in the window");
	should::is_equal_true(state->_title_bar->address() == state->_breadcrumbs, "showing breadcrumbs");

	const auto shown = state->_menu_bar->buttons();
	should::is_equal_true(shown.size() == 1 && shown.front().command == state->_menu_command,
	                      "the main menu's button has its own place in the bar");
	should::is_equal_true(state->_caption_bar->buttons().size() == state->_caption_commands.size(),
	                      "apart from the window's own buttons");
	should::is_equal_true(wide.menu.left > wide.trailing_bounds.right && wide.menu.right < wide.caption.left &&
	                          wide.menu.left - wide.trailing_bounds.right < wide.caption.left - wide.menu.right,
	                      "the menu stays with the address tools rather than the window buttons");
	should::is_equal_true(state->_menu_command->icon == icon_index::more, "drawn as \"...\"");
	should::is_equal("Settings and more (Alt+F)", state->_menu_command->tooltip_text, "and named as Edge names it");
	should::is_equal_true(state->_menu_command->menu && !state->_menu_command->invoke, "it drops the menu down");

	frame->extent = {560, 400};
	frame->layout();
	should::is_equal_true(state->_title_bar->arrangement().trailing == nullptr,
	                      "a narrow window gives dd's buttons up, the menu holding them");
	const auto& narrow = state->_title_bar->arrangement();
	should::is_equal_true(!narrow.menu.is_empty() && narrow.menu.left > narrow.address.right &&
	                          narrow.menu.right < narrow.caption.left,
	                      "and keeps \"...\" beside the address");
}

static void should_dispatch_keys_from_the_command_table()
{
	const auto state = create_test_app();
	(void)attach_recording_frame(state);

	should::is_equal_true(state->key_down('P', {.control = true}), "Ctrl+P is taken");
	should::is_equal_true(state->_address->active(), "and opens quick open");
	should::is_equal_true(state->_title_bar->address() == state->_address->edit(), "in the title bar");

	should::is_equal(false, state->key_down(platform::keys::F12, {}), "a disabled command leaves its key alone");

	state->_address->key(platform::keys::ESCAPE, {});
	should::is_equal(false, state->_address->active(), "Escape closes the box");
	should::is_equal_true(state->_title_bar->address() == state->_breadcrumbs, "and the breadcrumbs come back");

	should::is_equal_true(state->key_down('P', {.control = true, .shift = true}), "Ctrl+Shift+P");
	should::is_equal(std::string(">"), state->_address->text(), "opens the box on the commands");
	should::is_equal(false, state->_address->key('G', {.control = true}), "a shortcut typed in the box is not its own");
	should::is_equal_true(state->_address->edit()->traits.forwards_unhandled_keys,
	                      "the edit passes it on, as the window then does");
	should::is_equal_true(state->key_down('G', {.control = true}), "to the table");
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

// The status bar starts with the folder dde works on, whose menu opens another or one opened before
static void should_name_the_folder_in_the_status_bar()
{
	const auto state = create_test_app();
	(void)attach_recording_frame(state);
	should::is_equal("Open Folder", state->_folder_command->toolbar_text, "with no folder, how to open one");

	const std::vector<app_state::recent_root_entry> recent{{core::file_path{R"(C:\code\apps)"}, {}},
	                                                       {core::file_path{R"(C:\code\other)"}, {}}};
	state->restore_recent_root_folders(recent);
	state->set_root(std::make_shared<index_item>(core::file_path{R"(C:\code\apps)"}, "apps", true));
	should::is_equal("apps", state->_folder_command->toolbar_text, "with one, its name");
	should::is_equal(std::format("Open Folder..., |, 1 C:\\code\\other, |, {}, Copy Path, Refresh",
	                             plain_menu_text(reveal_menu_text)),
	                 describe_menu(*state, state->_folder_command->menu()),
	                 "Open Folder, the folders opened before but the one open, and the folder open itself");
}

static void should_lay_the_main_menu_out_as_chrome_does()
{
	const auto state = create_test_app();
	(void)attach_recording_frame(state);
	const auto menu = state->_menu_command->menu();

	should::is_equal(std::string(
						 "New File, Open File..., Open Folder..., Open Recent, |, Save, Save As..., Save All, |, "
						 "[Cut, Copy, Paste], |, [Zoom Out, Reset Zoom, Zoom In, Full Screen], |, Find in Files, "
						 "Command Palette..., File, Edit, View, Go, Git, dd, |, Help, Exit"),
	                 describe_menu(*state, menu), "VS Code's commands in groups, as Chrome's menu has them");
	should::is_equal_true(menu.size() <= 24, "few enough rows to fit a small screen");

	const auto submenu = [&](const std::string_view text)
	{
		const auto found = std::ranges::find_if(menu, [&](const ui::command_ptr& c)
		{ return c && plain_menu_text(c->text) == text; });
		return found == menu.end() ? std::vector<ui::command_ptr>{} : ui_command_children(*found);
	};
	should::is_equal(std::string("Undo, Redo, |, Find..., Find Next, Find Previous, |, Delete, Select All, |, "
	                             "Reformat JSON, Sort & Remove Duplicates, Calculate Selection, Spell Check"),
	                 describe_menu(*state, submenu("Edit")), "the editor's commands, in Edit");
	should::is_equal(std::string("Back, Forward, |, Go to File..., Go to Symbol in File..., "
	                             "Go to Symbol in Workspace..., Go to Line..., |, Go to Definition, "
	                             "Switch Header/Source, |, Next Diagnostic, Previous Diagnostic"),
	                 describe_menu(*state, submenu("Go")), "where to go, in Go");
	should::is_equal(std::format("Rename..., New Folder, |, {}, Copy Path, Copy Relative Path, |, Compare with Disk, "
	                             "Reload from Disk, |, Refresh",
	                             plain_menu_text(reveal_menu_text)),
	                 describe_menu(*state, submenu("File")), "what the browser does to a file, in File");
	should::is_equal(std::string("Output, Word Wrap, Markdown Preview"), describe_menu(*state, submenu("View")),
	                 "what the window shows, in View");
	should::is_equal(std::string("Show Changes, Next Change, Previous Change, |, Refresh Git Status"),
	                 describe_menu(*state, submenu("Git")), "and what git says, in Git");
	should::is_equal(std::string("About dde, Run Tests"), describe_menu(*state, submenu("Help")), "and Help");
	should::is_equal_true(submenu("dd").size() > 10, "dd's whole menu is a submenu of its own");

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
	for (const auto* name : {"Edit", "Go", "File", "View", "Git"}) check(check, submenu(name));
	should::is_equal("ctrl+K ctrl+O", ui::accelerator_text(*find_command(menu, command_id::file_open_folder)),
	                 "Open Folder's chord, as two keys");

	// No label shows an ampersand it meant as the marker of its letter
	const auto marks = [&](const auto& self, const std::vector<ui::command_ptr>& items) -> void
	{
		for (const auto& c : items)
		{
			if (!c) continue;
			if (c->text.find("&&") == std::string::npos)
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
	const auto dd_menu = submenu("dd");
	should::is_equal_true(!dd_menu.empty() && plain_menu_text(dd_menu.front()->text) == "(No dd.ps1 in this folder)",
	                      "dd's own menu says why on its first line");
	const auto dd_build = find_command(dd_menu, command_id::dd_build);
	// Brought up to date, as the drawn menu brings each row as it opens
	if (dd_build) ui::update_command(*dd_build);
	should::is_equal_true(dd_build && !dd_build->enable && dd_build->disabled_reason.empty(),
	                      "so its commands do not each say it again");
	const auto stop = find_command(dd_menu, command_id::dd_stop);
	if (stop) ui::update_command(*stop);
	should::is_equal_true(stop && !stop->enable && stop->disabled_reason == "Nothing is running",
	                      "but one dimmed for a reason of its own says it: Stop has nothing to stop");
	should::is_equal("&Stop", stop ? stop->text : std::string{}, "and keeps its name");
	const auto& build = state->get_commands().find(command_id::dd_build)->command;
	ui::update_command(*build);
	should::is_equal("No dd.ps1 in this folder", build->disabled_reason, "the title bar's Build says what dd lacks");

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
	should::is_equal_true(state->key_down(platform::keys::F11, {}) && !state->_full_screen, "as F11 is");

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
	const auto frame = attach_recording_frame(state);

	should::is_equal_true(state->key_down('F', {.alt = true}), "Alt+F is taken");
	should::is_equal(size_t{1}, frame->menus.size(), "and drops a menu down");
	should::is_equal(describe_menu(*state, state->_menu_command->menu()), describe_menu(*state, frame->menus.back()),
	                 "the one \"...\" drops down");

	(void)state->key_down('P', {.control = true});
	should::is_equal_true(state->key_down('F', {.alt = true}), "from the address box too");
	should::is_equal(size_t{2}, frame->menus.size(), "where the box passes it on");
	state->_address->cancel();
}

static void should_open_a_folder_with_a_chord()
{
	const auto folder = create_temp_test_root();
	write_test_text_file(core::folder_path{folder.str()}.combine_file("notes.md"), "notes");

	const auto state = create_test_app();
	(void)attach_recording_frame(state);
	std::vector<std::string> asked;
	auto choice = std::optional<core::file_path>(folder);
	state->pick_folder = [&](core::folder_path& path)
	{
		asked.emplace_back(path.text().sv());
		if (choice) path = core::folder_path{choice->str()};
		return choice.has_value();
	};

	should::is_equal_true(state->key_down('K', {.control = true}), "Ctrl+K is taken");
	should::is_equal_true(state->message_bar_text().find("Waiting for the second key") != std::string_view::npos,
	                      "and waits for the next key");
	should::is_equal_true(state->key_down(platform::keys::CONTROL, {.control = true}), "Ctrl held is no second key");
	should::is_equal_true(state->key_down('K', {.control = true, .repeat = true}), "nor is K repeating");
	should::is_equal_true(asked.empty(), "so nothing has been asked yet");
	should::is_equal_true(state->key_down('O', {.control = true}), "Ctrl+O finishes the chord");
	should::is_equal(size_t{1}, asked.size(), "Open Folder asks the picker for a folder");
	should::is_equal(folder.str(), state->root_item()->path.str(), "and makes the one chosen the workspace");
	should::is_equal(folder.str(), state->recent_root_folders().front().str(), "first among the recent folders");
	should::is_equal_true(find_item_recursively(state->root_item(),
	                                            core::folder_path{folder.str()}.combine_file("notes.md")) != nullptr,
	                      "indexed");

	(void)state->key_down('K', {.control = true});
	should::is_equal_true(state->key_down('X', {}), "any other second key");
	should::is_equal_true(state->message_bar_text().find("is not a command") != std::string_view::npos,
	                      "is no command");
	(void)state->key_down('K', {.control = true});
	(void)state->key_down(platform::keys::ESCAPE, {});
	should::is_equal_true(state->message_bar_text().find("Waiting") == std::string_view::npos, "Escape ends a chord");
	(void)state->key_down('K', {.control = true});
	state->activate(false);
	should::is_equal_true(state->message_bar_text().find("Waiting") == std::string_view::npos,
	                      "as does another application taking the keyboard");
	should::is_equal(false, state->key_down('X', {}), "after which a key is a key again");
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
	dd_fixture dd;
	const auto& state = dd.state;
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

	const auto& build = find(">build");
	should::is_equal(1,
	                 static_cast<int>(std::ranges::count_if(build, [](const ui::completion_item& i)
	{ return i.text == "Build" || i.text == "dd: Build"; })),
	                 "Build is listed once");
	should::is_equal_true(std::ranges::any_of(build, [](const ui::completion_item& i) { return i.text == "dd: Build"; }),
	                      "titled by the menu it is in");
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
	should::is_equal_true(spawner.launched.back().find("--numstat") != std::string::npos, "by diff --numstat");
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
	std::shared_ptr<app_state> state;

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
		file(beta, "dd.ps1", "# its own build script, never run by a test\n");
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
		state->_address->key(platform::keys::RETURN, {});
	}
};

static void should_open_a_workspace_of_repositories()
{
	workspace_fixture w;
	const auto& state = w.state;

	should::is_equal(std::string("alpha beta"), join(state->_repos, [](const repository& r) { return r.name; }, " "),
	                 "the folders holding .git or dd.ps1 are its repositories");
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

	// dd follows the document into its repository, and stays there for one outside every repository
	w.choose("app_state.cpp");
	should::is_equal("alpha", target_name(*state), "the document's repository");
	w.choose("AGENTS.md");
	should::is_equal_true(state->active_item()->path == core::folder_path{w.root.str()}.combine_file("AGENTS.md"),
	                      "the workspace's own file, its shorter path first");
	should::is_equal("alpha", target_name(*state), "leaves dd where it was");
	should::is_equal("(No dd.ps1 in alpha)", state->build_dd_menu().front()->text, "alpha has no dd");

	state->choose_repository(w.beta);
	should::is_equal("(dd.ps1 in beta is its own script, not dd)", state->build_dd_menu().front()->text,
	                 "a project's own dd.ps1 is never run as dd");
	should::is_equal(false, is_command_enabled(*state, command_id::dd_build), "so Build is off");
	state->choose_repository({});
	should::is_equal("alpha", target_name(*state), "following the document again");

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
	should::is_equal("main +11 \xE2\x88\x92" "3 3", cells(w.alpha),
	                 "the repository's row: its branch, its lines added and removed, and how many files changed");
	const auto src = core::folder_path{w.alpha.str()}.combine_file("src");
	should::is_equal("+10 \xE2\x88\x92" "2 ", cells(src), "a folder's totals, a column left for a mark");
	should::is_equal("+10 \xE2\x88\x92" "2 ", cells(core::folder_path{src.str()}.combine_file("app_state.cpp")),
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

	(void)state->_diff_view->on_key(platform::keys::ESCAPE, {});
	should::is_equal(false, state->changes_shown(), "Escape goes back to the editor");
	should::is_equal(static_cast<int>(view_focus::text), static_cast<int>(state->_focus), "with the keyboard");
}

// The map of changes down the diff view's right edge is its scrollbar, along the window's edge, so it is as wide as a
// bar there must be: the window's resize border takes the outer 9 pixels, and a press beside them reaches the map
static void should_keep_the_changes_map_pressable_beside_the_resize_border()
{
	const auto state = create_test_app();
	const auto view = std::make_shared<diff_view>(*state);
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
		view->on_pointer_down({.loc = {x, 395}});
		view->on_pointer_up({.loc = {x, 395}});
		return view->scroll_offset().y;
	};

	should::is_equal(0, press(800 - 40), "a press on the text does not scroll");
	should::is_equal_true(press(800 - 20) > 0, "a press 20 pixels in from the edge, beside the resize border, does");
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
	should::is_equal("app_state.cpp changed on disk and was read again.", std::string(state->message_bar_text()),
	                 "the message bar says why the text changed");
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
	const auto frame = attach_recording_frame(state);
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
	should::is_equal_true(frame->shown_title.starts_with("app_state.cpp (deleted) - "), "the title says it is gone");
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
// a burst of changes has settled; a change in .git asks git again; and a C/C++ source changed outside dde is indexed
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
	                      "a source changed outside dde is indexed again");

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
		return line.find("status --porcelain") != std::string::npos;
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
	state->_address->key(platform::keys::RETURN, {});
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
	should::is_equal(dde::format_accelerator(dde::accelerator('G', dde::key_mod::ctrl)), commands.front().detail,
	                 "with its key");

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
	state->_address->key(platform::keys::RETURN, {});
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
	should::is_equal_true(state->message_bar_text().find("is not a folder") != std::string_view::npos, "it says");
	should::is_equal(w.root.str(), state->root_item()->path.str(), "and the workspace stays");

	// The address box opens a folder typed whole
	const auto other = create_temp_test_root();
	const auto& found = w.find(other.str());
	should::is_equal_true(!found.empty() && found.front().detail == "open folder", "a folder's path offers it");
	w.choose(other.str());
	should::is_equal(other.str(), w.state->root_item()->path.str(), "and opens it");

	// As does the command line: dde-64 <folder>
	const auto started = create_test_app();
	(void)started->parse_command_line(std::format("\"{}\"", w.root.str()));
	should::is_equal(w.root.str(), started->startup_root().str(), "a folder named is the folder opened");
	(void)started->parse_command_line(std::format("\"{}\"", file.str()));
	should::is_equal_true(started->startup_root() != w.root, "a file named is opened in the folder dde opens");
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
		const auto found = std::ranges::find_if(commands, [name](const ui::agent_command& c) { return c.name == name; });
		return found == commands.end() ? std::optional<ui::agent_tier>{} : found->need;
	};
	should::is_equal_true(need("file_open_folder") == ui::agent_tier::read, "Open Folder by its id, for any session");
	should::is_equal_true(need("file_save_all") == ui::agent_tier::write, "saving needs write");
	should::is_equal_true(need("edit_copy") == ui::agent_tier::write, "as the clipboard does");
	should::is_equal_true(need("dd_run") == ui::agent_tier::launch, "starting what dd built needs launch");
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
	const auto state = std::make_shared<app_state>(deferred.executor());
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
		return json.find(part) != std::string::npos;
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

static void should_stream_a_run_into_the_output_pane()
{
	dd_fixture dd;
	should::is_equal(false, dd.state->_output_visible, "hidden until something runs");

	(void)dd.run(command_id::dd_build);
	should::is_equal_true(dd.state->_output_visible, "a run opens the Output pane");
	should::is_equal("> dd build debug", dd.output(0), "the first line is the command");

	dd.running().say("dd: debug build", true);
	dd.running().say("[1/2] Building CXX object a.obj", true);
	dd.running().say(R"(src\a.cpp(3,5): error C2065: 'x': undeclared identifier)", true);
	dd.running().say("debug built");

	should::is_equal(5, dd.last_line() + 1, "each line arrives as it is printed");
	should::is_equal(R"(src\a.cpp(3,5): error C2065: 'x': undeclared identifier)", dd.output(3));
	should::is_equal(size_t{1}, dd.state->_diagnostic_lines.size(), "the error is known before the end");
	should::is_equal(3, dd.state->_diagnostic_lines[0], "and so is the line it is on");
	should::is_equal_true(dd.state->message_bar_text().find("1/2") != std::string_view::npos,
	                      "the message bar shows the build's progress");

	dd.running().exit_with(1);

	const auto summary = dd.output(dd.last_line());
	should::is_equal_true(summary.starts_with("> exit code 1 after "), "the last line is a summary");
	should::is_equal_true(summary.ends_with(": 1 error, 0 warnings"), "with what the parser found");
	should::is_equal(size_t{1}, dd.state->_diagnostics.size(), "the diagnostics outlive the run");
	should::is_equal_true(dd.state->message_bar_text().find("exit code 1") != std::string_view::npos,
	                      "and the message bar reports it");

	(void)dd.run(command_id::dd_build);
	should::is_equal(0, dd.last_line(), "the next run starts a new page");
	should::is_equal_true(dd.state->_diagnostic_lines.empty(), "with no diagnostics yet");
	dd.running().exit_with(0);
}

static void should_open_a_diagnostic_from_the_output_pane()
{
	dd_fixture dd;
	const auto source = core::folder_path{dd.root.str()}.combine_file("a.cpp");
	write_test_text_file(source, "int main()\n{\n    return x;\n}\n");
	write_test_text_file(core::folder_path{dd.root.str()}.combine_file(".gitignore"), "build/\n");
	platform::create_folder(core::folder_path{dd.root.str()}.combine("build"));
	const auto generated = core::folder_path{dd.root.str()}.combine("build").combine_file("gen.cpp");
	write_test_text_file(generated, "int g;\n");
	dd.state->refresh_index(dd.root);

	(void)dd.run(command_id::dd_build);
	dd.running().say("a.cpp(3,12): error C2065: 'x': undeclared identifier", true);
	dd.running().say("  1 diagnostic");
	dd.running().say(R"(build\gen.cpp(1,5): warning C4100: 'g': unreferenced)", true);
	dd.running().exit_with(1);

	auto& view = *dd.state->_output_view;
	stub_measure_context measure;
	static_cast<ui::element&>(view).layout(measure, {0, 0, 600, 400});
	view.layout();

	core::pointi at{-1, -1};
	for (auto y = 0; y < 400 && at.y < 0; y += 2)
		if (view.text_at({40, y}).y == 1) at = {40, y};
	should::is_equal_true(at.y >= 0, "the error is on screen");

	view.on_double_click({.loc = at});

	should::is_equal_true(dd.state->active_item() && dd.state->active_item()->path == source,
	                      "a double-click opens the file");
	should::is_equal(2, dd.state->doc()->cursor_pos().y, "at the error's line");
	should::is_equal(11, dd.state->doc()->cursor_pos().x, "and column");
	should::is_equal_true(dd.state->_focus == view_focus::text, "with the keyboard in the editor");
	should::is_equal(0, dd.state->_diagnostic_index, "and F8 carries on from it");

	// Enter does the same for the selected line, and a line naming nowhere says so
	dd.state->_output_doc->select(text_location{0, 2});
	view.on_key(platform::keys::RETURN, {});
	should::is_equal_true(dd.state->message_bar_text().find("does not name a place") != std::string_view::npos,
	                      "Enter on a line without a location explains");

	// A file the folder index leaves out opens without moving the root off the dd project
	dd.state->_output_doc->select(text_location{0, 3});
	view.on_key(platform::keys::RETURN, {});
	should::is_equal_true(dd.state->active_item()->path == generated, "the ignored file opens");
	should::is_equal_true(dd.state->root_item()->path == dd.root, "and the root stays the project");
}

static void should_restore_a_session_document_without_moving_the_root()
{
	const auto root = create_temp_test_root();
	write_test_text_file(core::folder_path{root.str()}.combine_file(".gitignore"), "build/\n");
	platform::create_folder(core::folder_path{root.str()}.combine("build"));
	const auto generated = core::folder_path{root.str()}.combine("build").combine_file("gen.cpp");
	write_test_text_file(generated, "int g;\n");

	// A diagnostic opened this ignored file last time, so the session remembers it
	const auto state = std::make_shared<app_state>(platform::executor::immediate());
	state->refresh_index(root);
	state->load_doc(generated);

	should::is_equal_true(state->root_item()->path == root, "the root is still the folder that was open");
	should::is_equal_true(state->active_item() && state->active_item()->path == generated,
	                      "and the document reopens in its browser");

	remove_test_root(root);
}

static void should_clear_the_output_when_the_project_changes()
{
	dd_fixture dd;
	(void)dd.run(command_id::dd_build);
	dd.running().say(R"(src\a.cpp(3,5): error C2065: 'x': undeclared identifier)", true);
	dd.running().exit_with(1);
	should::is_equal(size_t{1}, dd.state->_diagnostics.size(), "the run left a diagnostic");

	// Another folder opens, and F8 must not lead back into the project it replaced
	const auto other = create_temp_test_root();
	dd.state->set_root(std::make_shared<index_item>(other, std::string(other.name().sv()), true));
	dd.state->discover_dd();
	should::is_equal_true(dd.state->_diagnostics.empty(), "the old run's diagnostics are gone");
	should::is_equal_true(dd.state->_diagnostic_lines.empty(), "and the lines they were on");
	should::is_equal(0, dd.last_line(), "the pane is empty");
	should::is_equal("", dd.output(0), "with nothing on its one line");

	dd.state->go_to_diagnostic(1);
	should::is_equal_true(dd.state->message_bar_text().find("No diagnostics") != std::string_view::npos,
	                      "so F8 has nowhere to go");
	remove_test_root(other);
}

static void should_step_through_diagnostics_in_the_output()
{
	dd_fixture dd;
	(void)dd.run(command_id::dd_build);
	dd.running().say("dd: debug build", true);
	dd.running().say(R"(C:\nowhere\a.cpp(1,1): error C2065: 'x': undeclared identifier)", true);
	dd.running().say(R"(C:\nowhere\b.cpp(2,1): warning C4100: 'y': unreferenced parameter)", true);

	// F8 works while the build is still running
	run_enabled_command(*dd.state, command_id::dd_next_diagnostic, "F8 during the build");
	should::is_equal(0, dd.state->_diagnostic_index, "the first diagnostic");
	should::is_equal(2, dd.state->_output_doc->selection().start.y, "its output line is selected");
	should::is_equal_true(dd.state->message_bar_text().starts_with("1/2: C2065"), "and the message bar names it");

	run_enabled_command(*dd.state, command_id::dd_next_diagnostic, "F8 again");
	should::is_equal(3, dd.state->_output_doc->selection().start.y, "the next one");

	dd.running().exit_with(1);
	run_enabled_command(*dd.state, command_id::dd_prev_diagnostic, "Shift+F8 after the build");
	should::is_equal(0, dd.state->_diagnostic_index, "Shift+F8 goes back, after the run as during it");
	should::is_equal(2, dd.state->_output_doc->selection().start.y);

	// While the search panel is active, F8 steps through its results instead
	const auto folder = std::make_shared<index_item>(core::file_path{"c:\\folder"}, "folder", true);
	const auto file = std::make_shared<index_item>(core::file_path{"c:\\folder\\a.txt"}, "a.txt", false);
	file->search_results = {{"one x", 0, 4, 4, 1}, {"five x", 4, 5, 5, 1}};
	folder->children = {file};
	dd.state->set_root(folder);
	dd.state->set_mode(with_search(dd.state->get_mode(), true));
	dd.state->_search_view->populate();

	run_enabled_command(*dd.state, command_id::dd_next_diagnostic, "F8 while searching");
	should::is_equal(0, dd.state->_diagnostic_index, "the diagnostics did not move");
	should::is_equal_true(dd.state->selected_search_list_item() != nullptr, "the search results did");
}

static void should_cap_the_output_pane_like_the_runner()
{
	dd_fixture dd;
	(void)dd.run(command_id::dd_build);

	constexpr auto head = static_cast<int>(tools::runner::head_lines);
	constexpr auto tail = static_cast<int>(tools::runner::tail_lines);
	constexpr auto batch = static_cast<int>(app_state::output_drop_batch);
	constexpr auto total = head + tail + batch + 20;

	for (auto i = 0; i < total; ++i)
	{
		// One diagnostic early enough to stay, one in the middle that goes, and one late
		if (i == 5 || i == head + 10 || i == total - 3)
			dd.running().say(std::format(R"(C:\x\a.cpp({},1): error C2065: e{})", i + 1, i), true);
		else dd.running().say(std::format("line {}", i), true);
	}

	should::is_equal_true(dd.last_line() < 1 + head + 1 + tail + batch, "the pane is bounded");
	should::is_equal("line 0", dd.output(1), "the first lines stay");
	should::is_equal_true(dd.output(1 + head).ends_with(" lines omitted ..."), "a marker says what went");
	should::is_equal(std::format("line {}", total - 1), dd.output(dd.last_line()), "and the newest line stays");

	const auto& lines = dd.state->_diagnostic_lines;
	should::is_equal(size_t{3}, lines.size(), "every diagnostic is counted");
	should::is_equal(6, lines[0], "an early one keeps its line");
	should::is_equal(-1, lines[1], "one in the dropped middle has none");
	should::is_equal_true(lines[2] > 1 + head && dd.output(lines[2]).ends_with(std::format("e{}", total - 3)),
	                      "and a late one moved up with its text");

	dd.running().exit_with(0);
	should::is_equal_true(dd.output(dd.last_line()).starts_with("> exit code 0"), "the summary still ends it");
}

static void should_follow_the_output_only_from_the_bottom()
{
	dd_fixture dd;
	(void)dd.run(command_id::dd_build);

	auto& view = *dd.state->_output_view;
	stub_measure_context measure;
	static_cast<ui::element&>(view).layout(measure, {0, 0, 400, 160});

	for (auto i = 0; i < 100; ++i) dd.running().say(std::format("line {}", i), true);

	dd.state->on_idle();
	should::is_equal_true(view.at_bottom(), "the pane follows the newest line");

	view.scroll_to_top();
	for (auto i = 0; i < 10; ++i) dd.running().say(std::format("more {}", i), true);

	dd.state->on_idle();
	should::is_equal(false, view.at_bottom(), "but not once the reader has scrolled up");

	view.scroll_to_end();
	for (auto i = 0; i < 10; ++i) dd.running().say(std::format("again {}", i), true);

	dd.state->on_idle();
	should::is_equal_true(view.at_bottom(), "and again once back at the bottom");
	dd.running().exit_with(0);
}

static void should_copy_but_never_edit_the_output()
{
	dd_fixture dd;
	(void)dd.run(command_id::dd_build);
	dd.running().say("first line of output", true);
	dd.running().exit_with(0);

	dd.state->set_focus(view_focus::output);
	should::is_equal_true(dd.state->focused_text_view() == std::static_pointer_cast<text_view>(dd.state->_output_view),
	                      "the Output pane is the focused text view");
	should::is_equal(false, dd.state->can_copy_current_focus(), "nothing selected to copy yet");
	run_enabled_command(*dd.state, command_id::edit_select_all, "Select All in the Output pane");
	should::is_equal_true(dd.state->can_copy_current_focus(), "selected output can be copied");
	should::is_equal(false, is_command_enabled(*dd.state, command_id::edit_cut), "but not cut");
	should::is_equal(false, is_command_enabled(*dd.state, command_id::edit_paste), "nor pasted into");
	should::is_equal(false, is_command_enabled(*dd.state, command_id::edit_delete), "nor deleted from");

	const auto menu = dd.state->_output_view->on_popup_menu({});
	const auto copy = std::ranges::find_if(menu, [](const ui::command_ptr& command)
	{ return is_command(command, command_id::edit_copy); });
	should::is_equal_true(copy != menu.end() && (*copy)->enable, "the right-click Copy is enabled too");

	const auto before = dd.state->_output_doc->str();
	if (is_command_enabled(*dd.state, command_id::edit_undo))
		run_enabled_command(*dd.state, command_id::edit_undo, "Undo");
	should::is_equal(before, dd.state->_output_doc->str(), "undo never reaches the output");
	should::is_equal_true(dd.state->_output_doc != dd.state->doc(), "which is a document of its own");
}

// Output is wanted a piece at a time - a path, an error code - so it drag-selects like the editor
static void should_drag_select_part_of_the_output()
{
	const auto state = create_test_app();
	auto host = std::make_shared<stub_control_host>();
	auto input = std::make_shared<ui::input_manager>(host.get());
	stub_measure_context measure;

	const auto doc = std::make_shared<document>(null_ev, "> dd build\n\nrun git status first\n");
	const auto view = std::make_shared<output_view>(*state, null_ev);
	view->set_buffer(doc, highlight_output_line);
	view->found(input, {}, true);
	static_cast<ui::element&>(*view).layout(measure, {0, 0, 400, 320});

	// Where "git" starts and ends on its line, found by asking the view where a click lands
	core::pointi from{-1, -1};
	core::pointi to{-1, -1};
	for (auto y = 0; y < 320 && to.x < 0; y += 2)
	{
		for (auto x = 0; x < 400 && to.x < 0; x += 2)
		{
			const auto at = view->text_at({x, y});
			if (at.y != 2) continue;
			if (at.x == 4 && from.x < 0) from = {x, y};
			if (at.x == 7 && from.y == y) to = {x, y};
		}
	}
	should::is_equal_true(from.x >= 0 && to.x >= 0, "the line is on screen");

	view->on_pointer_down({.loc = from});
	view->on_pointer_move({.loc = to, .captured = true});
	view->on_pointer_up({.loc = to});

	should::is_equal("git", doc->copy(), "dragging over a word selects just that word");
}

// A selection made in the output outlives the run; left reaching past the next run's
// shorter text, the next Copy would read lines that no longer exist
static void should_keep_the_output_selection_inside_its_text()
{
	dd_fixture dd;
	(void)dd.run(command_id::dd_build);
	for (auto i = 0; i < 20; ++i) dd.running().say(std::format("output line {}", i), true);
	dd.running().exit_with(0);

	dd.state->set_focus(view_focus::output);
	run_enabled_command(*dd.state, command_id::edit_select_all, "Select All");
	should::is_equal_true(dd.state->_output_doc->selection().end.y > 10, "the selection reaches the end");

	(void)dd.run(command_id::dd_build);
	const auto& doc = dd.state->_output_doc;
	const auto sel = doc->selection();
	should::is_equal_true(sel.end.y < static_cast<int>(doc->size()) &&
	                          sel.end.x <= static_cast<int>((*doc)[sel.end.y].size()),
	                      "it is inside the new text");
	should::is_equal_true(doc->copy().find("output line") == std::string::npos, "and copies only what is there");
	dd.running().exit_with(0);
}

static void should_save_before_running_dd()
{
	dd_fixture dd;
	const auto file = core::folder_path{dd.root.str()}.combine_file("notes.txt");
	write_test_text_file(file, "saved\n");
	dd.state->refresh_index(dd.root);
	dd.state->load_doc(find_test_item(dd.state->root_item(), file));
	{
		undo_group ug(dd.state->doc());
		dd.state->doc()->replace_text(ug, dd.state->doc()->all(), "edited\n");
	}

	dd.answer = static_cast<int>(platform::message_box_result::cancel);
	should::is_equal("", dd.run(command_id::dd_build), "Cancel at the save prompt runs nothing");

	// Linux has no message box to show under the offscreen driver, or under Wayland without zenity
	dd.answer = static_cast<int>(platform::message_box_result::none);
	should::is_equal("", dd.run(command_id::dd_build), "a question nothing could show runs nothing either");
	should::is_equal_true(dd.state->doc()->is_modified(), "and discards no change");

	dd.answer = static_cast<int>(platform::message_box_result::yes);
	should::is_equal(dd.dd_line("build debug"), dd.run(command_id::dd_build), "Yes saves, then runs");
	should::is_equal_true(read_test_text_file(file).starts_with("edited"), "so dd builds what is on screen");
	dd.running().exit_with(0);
}

static void should_stop_a_running_dd_command()
{
	dd_fixture dd;
#ifdef _WIN32
	should::is_equal(dd.dd_line("run dde"), dd.run(command_id::dd_run), "Run stays active without an app timeout");
#else
	(void)dd.run(command_id::dd_build);
#endif
	should::is_equal("", dd.run(command_id::dd_test), "a second command waits its turn");
	should::is_equal_true(dd.state->message_bar_text().find("will run when") != std::string_view::npos, "and says so");

	run_enabled_command(*dd.state, command_id::dd_stop, "Shift+F5");
	should::is_equal(false, dd.state->tools_busy(), "nothing is running");
	should::is_equal(size_t{2}, dd.spawner.launched.size(), "and the test that was waiting never started");
	should::is_equal("> stopping", dd.output(dd.last_line() - 1), "the pane says it was asked to stop");
	should::is_equal_true(dd.output(dd.last_line()).starts_with("> stopped after "), "and that it stopped");
	should::is_equal(false, is_command_enabled(*dd.state, command_id::dd_stop), "Stop is idle again");
}

static void should_offer_play_again_when_the_target_exits()
{
	dd_fixture dd{imagewalker_manifest};
	attach_recording_frame(dd.state);
	const auto enabled = [&](const command_id id)
	{
		const auto buttons = dd.state->_actions_bar->buttons();
		const auto button = std::ranges::find_if(buttons, [id](const auto& entry)
		{
			return entry.command->id == command_name(id);
		});
		return button != buttons.end() && button->enabled;
	};
	should::is_equal_true(enabled(command_id::dd_run), "Play is available before launch");
	should::is_equal(dd.dd_line("run iw30"), dd.run(command_id::dd_run), "Play runs the default ImageWalker target");
	should::is_equal_true(!enabled(command_id::dd_run) && enabled(command_id::dd_stop),
	                      "while the command is alive Play is disabled and Stop is available");
	dd.running().exit_with(0);
	should::is_equal_true(enabled(command_id::dd_run) && !enabled(command_id::dd_stop),
	                      "normal exit refreshes both toolbar snapshots without waiting for focus");
	should::is_equal(dd.dd_line("run iw30"), dd.run(command_id::dd_run), "Play can run the target again");
	dd.running().exit_with(5);
	should::is_equal_true(enabled(command_id::dd_run), "a nonzero exit also releases Play");
}

// Format and project commands rewrite files; the editor shows what is on disk afterwards
static void should_reload_a_file_dd_rewrote()
{
	dd_fixture dd;
	const auto file = core::folder_path{dd.root.str()}.combine_file("a.cpp");
	write_test_text_file(file, "int  x ;\n");
	dd.state->refresh_index(dd.root);
	dd.state->load_doc(find_test_item(dd.state->root_item(), file));
	should::is_equal("int  x ;\n", dd.state->doc()->str(), "the file is open");

	(void)dd.run(command_id::dd_format);

	// The change is noticed by its timestamp, so it has to move
	for (auto attempt = 0;
	     attempt < 50 && platform::file_attributes(file).modified == dd.state->doc()->disk_modified_time(); ++attempt)
	{
		std::this_thread::sleep_for(std::chrono::milliseconds(20));
		write_test_text_file(file, "int x;\n");
	}

	dd.running().exit_with(0);
	should::is_equal("int x;\n", dd.state->doc()->str(), "the editor shows the formatted file");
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

	// dd integration tests
	tests.register_test("should read a dd manifest", should_read_a_dd_manifest);
	tests.register_test("should read lists collapsed into single values",
	                    should_read_lists_collapsed_into_single_values);
	tests.register_test("should follow dd where a target names no platforms",
	                    should_follow_dd_where_a_target_names_no_platforms);
	tests.register_test("should read several targets and commands", should_read_several_targets_and_commands);
	tests.register_test("should not run a library", should_not_run_a_library);
	tests.register_test("should degrade an unreadable manifest to core verbs",
	                    should_degrade_an_unreadable_manifest_to_core_verbs);
	tests.register_test("should name the values a command needs", should_name_the_values_a_command_needs);
	tests.register_test("should build the dd command line", should_build_the_dd_command_line);
	tests.register_test("should read the manifest without running dd", should_read_the_manifest_without_running_dd);
	tests.register_test("should offer dd only in a dd project", should_offer_dd_only_in_a_dd_project);
	tests.register_test("should discover dd from the manifest", should_discover_dd_from_the_manifest);
	tests.register_test("should run dd from the menu and keys", should_run_dd_from_the_menu_and_keys);
	tests.register_test("should build but not run a Windows GUI on Linux",
	                    should_build_but_not_run_a_windows_gui_on_linux);
	tests.register_test("should run project commands as declared", should_run_project_commands_as_declared);
	tests.register_test("should keep every binding unique", should_keep_every_binding_unique);
	tests.register_test("should list every key in About", should_list_every_key_in_about);
	tests.register_test("should put the menus behind the title bar", should_put_the_menus_behind_the_title_bar);
	tests.register_test("should dispatch keys from the command table", should_dispatch_keys_from_the_command_table);
	tests.register_test("should lay the main menu out as Chrome does", should_lay_the_main_menu_out_as_chrome_does);
	tests.register_test("should name the folder in the status bar", should_name_the_folder_in_the_status_bar);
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
	tests.register_test("should save before running dd", should_save_before_running_dd);
	tests.register_test("should stop a running dd command", should_stop_a_running_dd_command);
	tests.register_test("should offer Play again when the target exits", should_offer_play_again_when_the_target_exits);
	tests.register_test("should reload a file dd rewrote", should_reload_a_file_dd_rewrote);

	// Output pane tests
	tests.register_test("should stream a run into the output pane", should_stream_a_run_into_the_output_pane);
	tests.register_test("should open a diagnostic from the output pane", should_open_a_diagnostic_from_the_output_pane);
	tests.register_test("should restore a session document without moving the root",
	                    should_restore_a_session_document_without_moving_the_root);
	tests.register_test("should clear the output when the project changes",
	                    should_clear_the_output_when_the_project_changes);
	tests.register_test("should step through diagnostics in the output", should_step_through_diagnostics_in_the_output);
	tests.register_test("should cap the output pane like the runner", should_cap_the_output_pane_like_the_runner);
	tests.register_test("should follow the output only from the bottom", should_follow_the_output_only_from_the_bottom);
	tests.register_test("should copy but never edit the output", should_copy_but_never_edit_the_output);
	tests.register_test("should drag select part of the output", should_drag_select_part_of_the_output);
	tests.register_test("should keep the output selection inside its text",
	                    should_keep_the_output_selection_inside_its_text);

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
	tests.register_test("should restore per-document view mode", should_restore_per_document_view_mode);
	tests.register_test("should create multiple new files", should_create_multiple_new_files);
	tests.register_test("should create_new_file sorted in tree", should_create_new_file_sorted_in_tree);
	tests.register_test("should create_new_folder with unique name", should_create_new_folder_with_unique_name);
	tests.register_test("should refresh_index preserve unsaved doc folder",
	                    should_refresh_index_preserve_unsaved_doc_folder);
	tests.register_test("should remember recent root folders most recent first",
	                    should_remember_recent_root_folders_most_recent_first);
	tests.register_test("should cap recent root folders at eight", should_cap_recent_root_folders_at_eight);
	tests.register_test("should read the settings it wrote", should_read_the_settings_it_wrote);
	tests.register_test("should restore recent root folders in saved order",
	                    should_restore_recent_root_folders_in_saved_order);
	tests.register_test("should keep max line length after editing a short line",
	                    should_keep_max_line_length_after_editing_a_short_line);
	tests.register_test("should select word containing non ascii", should_select_word_containing_non_ascii);
	tests.register_test("should insert non ascii codepoint as utf8", should_insert_non_ascii_codepoint_as_utf8);
	tests.register_test("should block edits to read only document", should_block_edits_to_read_only_document);
	tests.register_test("should restore last open file when switching recent root folder",
	                    should_restore_last_open_file_when_switching_recent_root_folder);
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
	tests.register_test("should step through diagnostics", should_step_through_diagnostics);
	tests.register_test("should resolve a diagnostic path", should_resolve_a_diagnostic_path);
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

	auto result = tests.run_all_result();
	result.output = "# Test results\n\n" + result.output;
	return result;
}

std::string run_all_tests()
{
	return run_all_tests_result().output;
}
