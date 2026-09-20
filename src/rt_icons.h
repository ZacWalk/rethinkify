// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the symbols Rethinkify draws - code points of the Fluent UI System Icons font, of which src/res/icons.ttf holds
// only these (tools/subset_icons.py). The values are icons.h's, unchanged. Several names share a glyph, as they do in
// icons.h. A new one is added here, then the font is made again.

#ifndef RT_ICONS_H
#define RT_ICONS_H

typedef enum rt_icon
{
	RT_ICON_NONE = 0,
	RT_ICON_BACK = 0xE115,             // arrow_left
	RT_ICON_FORWARD = 0xE141,          // arrow_right
	RT_ICON_BUILD = 0xF5FD,            // wrench
	RT_ICON_TEST = 0xE211,             // beaker
	RT_ICON_RUN = 0xEE8D,              // play
	RT_ICON_STOP = 0xF189,             // stop
	RT_ICON_OUTPUT = 0xED3F,           // panel_right
	RT_ICON_SEARCH = 0xEFD7,           // search
	RT_ICON_FOLDER = 0xE8EB,           // folder
	RT_ICON_DOCUMENT = 0xE6E9,         // document
	RT_ICON_CODE = 0xE54E,             // code
	RT_ICON_TEXT = 0xE7BB,             // document_text
	RT_ICON_BRANCH = 0xE2CA,           // branch
	RT_ICON_REPOSITORY = 0xE2CE,       // branch_fork
	RT_ICON_COMMAND = 0xEAB1,          // keyboard
	RT_ICON_SYMBOL = 0xE2C0,           // braces
	RT_ICON_WORKSPACE_SYMBOL = 0xECEE, // number_symbol
	RT_ICON_HEADING = 0xF3A3,          // text_header_1
	RT_ICON_GO_TO_LINE = 0xE0E3,       // arrow_enter
	RT_ICON_TEXT_SEARCH = 0xE79D,      // document_search
	RT_ICON_HELP = 0xEF05,             // question
	RT_ICON_LIGHTBULB = 0xEB3A,        // lightbulb
	RT_ICON_HISTORY = 0xEA2E,          // history
	RT_ICON_REFRESH = 0xE0BF,          // arrow_clockwise
	RT_ICON_CHEVRON_RIGHT = 0xE48E,    // chevron_right
	RT_ICON_MORE = 0xEC72,             // more_horizontal
	RT_ICON_CHECK = 0xE460,            // checkmark
	RT_ICON_CHECKBOX_OFF = 0xE45C,     // checkbox_unchecked
	RT_ICON_CHECKBOX_ON = 0xE453,      // checkbox_checked
	RT_ICON_RADIO_OFF = 0xE494,        // circle
	RT_ICON_RADIO_ON = 0xEF12,         // radio_button
	RT_ICON_CLOSE = 0xE6D3,            // dismiss
	RT_ICON_MAXIMIZE = 0xEC2A,         // maximize
	RT_ICON_MINIMIZE = 0xEB4E,         // line_horizontal_1
	RT_ICON_RESTORE = 0xF149,          // square_multiple
	RT_ICON_ERROR = 0xE877,            // error_circle
	RT_ICON_WARNING = 0xF561,          // warning
	RT_ICON_NEW_FILE = 0xE6EB,         // document_add
	RT_ICON_OPEN_FILE = 0xECF4,        // open
	RT_ICON_OPEN_FOLDER = 0xE90B,      // folder_open
	RT_ICON_SAVE = 0xEF99,             // save
	RT_ICON_SAVE_AS = 0xEF9F,          // save_edit
	RT_ICON_SAVE_ALL = 0xEFA3,         // save_multiple
	RT_ICON_CUT = 0xE617,              // cut
	RT_ICON_COPY = 0xE5D7,             // copy
	RT_ICON_PASTE = 0xE4F2,            // clipboard_paste
	RT_ICON_UNDO = 0xE1A5,             // arrow_undo
	RT_ICON_REDO = 0xE131,             // arrow_redo
	RT_ICON_ERASE = 0xE66D,            // delete
	RT_ICON_SELECT_ALL = 0xEFED,       // select_all_on
	RT_ICON_REFORMAT = 0xE2C0,         // braces
	RT_ICON_SORT = 0xF425,             // text_sort_ascending
	RT_ICON_CALCULATE = 0xE328,        // calculator
	RT_ICON_SPELLING = 0xF41F,         // text_proofing_tools
	RT_ICON_SWITCH_FILE = 0xE16F,      // arrow_swap
	RT_ICON_NEXT = 0xE0D5,             // arrow_down
	RT_ICON_PREVIOUS = 0xE1A7,         // arrow_up
	RT_ICON_ZOOM_IN = 0xF60F,          // zoom_in
	RT_ICON_ZOOM_OUT = 0xF611,         // zoom_out
	RT_ICON_FULL_SCREEN = 0xE951,      // full_screen_maximize
	RT_ICON_FULL_SCREEN_EXIT = 0xE953, // full_screen_minimize
	RT_ICON_WORD_WRAP = 0xF43B,        // text_wrap
	RT_ICON_MARKDOWN = 0xEC1C,         // markdown
	RT_ICON_TOOLS = 0xF5FF,            // wrench_screwdriver
	RT_ICON_MORE_TOOLS = 0xF48D,       // toolbox
	RT_ICON_ABOUT = 0xEA88,            // info
	RT_ICON_EXIT = 0xE7D1,             // door_arrow_right
	RT_ICON_CHANGES = 0xE2CC,          // branch_compare
	RT_ICON_RENAME = 0xEF5D,           // rename
	RT_ICON_NEW_FOLDER = 0xE8ED,       // folder_add
	RT_ICON_REVEAL = 0xE8F1,           // folder_arrow_right
	RT_ICON_COPY_PATH = 0xEB68,        // link
	RT_ICON_NAVIGATE = 0xEB68,         // link
	RT_ICON_EDIT = 0xEF5D,             // rename
	RT_ICON_FIND = 0xE79D,             // document_search
	RT_ICON_DEBUG = 0xE2F0,            // bug
	RT_ICON_PAUSE = 0xED5B,            // pause
	RT_ICON_STEP_OVER = 0xE16D,        // arrow_step_over
	RT_ICON_STEP_INTO = 0xE163,        // arrow_step_in
	RT_ICON_STEP_OUT = 0xE16B,         // arrow_step_out
	RT_ICON_BREAKPOINT = 0xEF3C,       // record (filled)
	RT_ICON_SETTINGS = 0xF00F,         // settings
	RT_ICON_TARGET = 0xF2A2,           // target
	RT_ICON_CLEAN = 0xE2EA,            // broom
	RT_ICON_FORMAT_CODE = 0xE550,      // code_block
	RT_ICON_CONSOLE = 0xF5CD,          // window_console
	RT_ICON_FLAG = 0xE8B7,             // flag
	RT_ICON_CHECKPOINT = 0xE272,       // bookmark
	RT_ICON_NOTE = 0xE583,             // comment_add
	RT_ICON_REVIEWED = 0xE462,         // checkmark_circle
	RT_ICON_TRENDS = 0xE63B,           // data_trending
	RT_ICON_PROMPT = 0xE504,           // clipboard_text_ltr
	RT_ICON_DEPENDENCY = 0xF047,       // shield_error
} rt_icon;

#endif
