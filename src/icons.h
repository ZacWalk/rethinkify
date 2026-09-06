// icons.h — The symbols Rethinkify draws: code points of the Fluent UI System Icons font, of which src/res/icons.ttf holds
// only these (tools/subset_icons.py), so they are the glyphs Diffractor, ImageWalker and Potato draw, the same on every
// system. Each is the 20-pixel outline icon its comment names; a new one is added here, then the font made again.

#pragma once

// clang-format off
enum class icon_index
{
	none = 0,
	back = 0xE115,          // arrow_left
	forward = 0xE141,       // arrow_right
	build = 0xF5FD,         // wrench
	test = 0xE211,          // beaker
	run = 0xEE8D,           // play
	stop = 0xF189,          // stop
	output = 0xED3F,        // panel_right
	search = 0xEFD7,        // search
	folder = 0xE8EB,        // folder
	document = 0xE6E9,      // document
	code = 0xE54E,          // code
	text = 0xE7BB,          // document_text
	branch = 0xE2CA,        // branch
	repository = 0xE2CE,    // branch_fork
	command = 0xEAB1,       // keyboard
	symbol = 0xE2C0,        // braces
	workspace_symbol = 0xECEE, // number_symbol
	heading = 0xF3A3,       // text_header_1
	go_to_line = 0xE0E3,    // arrow_enter
	text_search = 0xE79D,   // document_search
	help = 0xEF05,          // question
	lightbulb = 0xEB3A,     // lightbulb
	history = 0xEA2E,       // history
	refresh = 0xE0BF,       // arrow_clockwise
	chevron_right = 0xE48E, // chevron_right
	more = 0xEC72,          // more_horizontal
	check = 0xE460,         // checkmark
	checkbox_off = 0xE45C,  // checkbox_unchecked
	checkbox_on = 0xE453,   // checkbox_checked
	radio_off = 0xE494,     // circle
	radio_on = 0xEF12,      // radio_button
	close = 0xE6D3,         // dismiss
	maximize = 0xEC2A,      // maximize
	minimize = 0xEB4E,      // line_horizontal_1
	restore = 0xF149,       // square_multiple
	error = 0xE877,         // error_circle
	warning = 0xF561,       // warning
	new_file = 0xE6EB,      // document_add
	open_file = 0xECF4,     // open
	open_folder = 0xE90B,   // folder_open
	save = 0xEF99,          // save
	save_as = 0xEF9F,       // save_edit
	save_all = 0xEFA3,      // save_multiple
	cut = 0xE617,           // cut
	copy = 0xE5D7,          // copy
	paste = 0xE4F2,         // clipboard_paste
	undo = 0xE1A5,          // arrow_undo
	redo = 0xE131,          // arrow_redo
	erase = 0xE66D,         // delete
	select_all = 0xEFED,    // select_all_on
	reformat = 0xE2C0,      // braces
	sort = 0xF425,          // text_sort_ascending
	calculate = 0xE328,     // calculator
	spelling = 0xF41F,      // text_proofing_tools
	switch_file = 0xE16F,   // arrow_swap
	next = 0xE0D5,          // arrow_down
	previous = 0xE1A7,      // arrow_up
	zoom_in = 0xF60F,       // zoom_in
	zoom_out = 0xF611,      // zoom_out
	full_screen = 0xE951,   // full_screen_maximize
	full_screen_exit = 0xE953, // full_screen_minimize
	word_wrap = 0xF43B,     // text_wrap
	markdown = 0xEC1C,      // markdown
	tools = 0xF5FF,         // wrench_screwdriver
	more_tools = 0xF48D,    // toolbox
	about = 0xEA88,         // info
	exit = 0xE7D1,          // door_arrow_right
	changes = 0xE2CC,       // branch_compare
	rename = 0xEF5D,        // rename
	new_folder = 0xE8ED,    // folder_add
	reveal = 0xE8F1,        // folder_arrow_right
	copy_path = 0xEB68,     // link
	navigate = 0xEB68,      // link
	edit = 0xEF5D,          // rename
	find = 0xE79D,          // document_search
	debug = 0xE2F0,         // bug
	pause = 0xED5B,         // pause
	step_over = 0xE16D,     // arrow_step_over
	step_into = 0xE163,     // arrow_step_in
	step_out = 0xE16B,      // arrow_step_out
	breakpoint = 0xEF3C,    // record (filled)
	settings = 0xF00F,      // settings
	target = 0xF2A2,        // target
	clean = 0xE2EA,         // broom
	format_code = 0xE550,   // code_block
	console = 0xF5CD,       // window_console
	flag = 0xE8B7,          // flag
	checkpoint = 0xE272,    // bookmark
	note = 0xE583,          // comment_add
	reviewed = 0xE462,      // checkmark_circle
	trends = 0xE63B,        // data_trending
	prompt = 0xE504,        // clipboard_text_ltr
	dependency = 0xF047,    // shield_error
};
// clang-format on
