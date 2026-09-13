// app_state.h — Application state: document collection, file operations, testable app logic

#pragma once

#include "app.h"
#include "document.h"
#include "commands.h"
#include "gitignore.h"
#include "cmake_project.h"
#include "code_model.h"
#include "cpp_index.h"
#include "cpp_refs.h"
#include "cpp_resolve.h"
#include "explore_model.h"
#include "git_history.h"
#include "icons.h"
#include "projects.h"
#include "review_model.h"
#include "spawn.h"
#include "trends.h"
#include "workspace.h"
#include "quick_open.h"
#include "ui.h"
#include "view_doc.h"
#include "view_diff.h"
#include "view_explore.h"
#include "sidebar_nav.h"
#include "libdesktop/ui/agent.h"
#include "libdesktop/ui/app_bars.h"
#include "libdesktop/ui/breadcrumbs.h"
#include "libdesktop/ui/completion_box.h"
#include "libdesktop/ui/menu_bar.h"

struct search_result;
struct code_view_hooks;
struct changed_symbol_entry;
class app_state;

class list_view;
class file_list_view;
class search_list_view;
class changes_list_view;

using doc_view_ptr = std::unique_ptr<doc_view>;
using folder_view_ptr = std::unique_ptr<file_list_view>;
using search_view_ptr = std::unique_ptr<search_list_view>;
using changes_view_ptr = std::unique_ptr<changes_list_view>;

// frame_host, the base it is deleted through, comes first so that it starts the object (platform::deferred_deletion).
class app_state final : public ui::frame_host, public app_events, public ui::app, public ui::agent_app
{
public:
	static constexpr uint64_t max_search_file_size = 10 * 1024 * 1024;
	static constexpr size_t max_recent_root_folders = 8;
	static constexpr uint32_t search_debounce_ms = 150;
	// How often the frame ticks while a search waits for typing to pause.
	static constexpr std::chrono::milliseconds search_tick{25};
	// A font's size in pixels, which zoom keeps within these, a step at a time as the editor's Ctrl++ does
	static constexpr int min_font_height = 8;
	static constexpr int max_font_height = 72;
	static constexpr int zoom_step = 2;

	// Unmodified documents past this count are dropped and reloaded on demand
	static constexpr size_t max_resident_documents = 24;

	ui::window_frame_ptr _frame;
	platform::setting_file_ptr _settings;
	view_focus _focus = view_focus::text;
	view_focus _last_focus = view_focus::text;
	bool _setting_focus = false;
	std::string _command_line;
	bool _console_mode = false;
	// A run of /test, whose crashes are the developer's to see and are never reported
	bool _self_test = false;
	int _console_exit_code = 0;
	core::file_path _command_line_file;
	// An agent's session (-mcp) or one tool call (-tool:), libdesktop's agent mode: the window out of sight unless the
	// session asks to see it, on the folder named or the current directory, writing no configuration
	ui::agent_host_ptr _agent;
	bool _checking_updates = false;
	std::string _available_version;
	// Folders being indexed, which an agent waits out
	int _indexing = 0;

	//
	// The window's bars: the title bar - the history, the address box, the review and Explore buttons, and at its end
	// the main menu, "..." - over the panes, and the status bar under them. The bars are in the element tree below;
	// these are the toolbars and commands they show
	//

	ui::toolbar_ptr _history_bar;
	ui::toolbar_ptr _history_compact;
	ui::toolbar_ptr _actions_bar;
	ui::toolbar_ptr _actions_compact;
	// The main menu's button, "..."
	ui::toolbar_ptr _menu_bar;
	ui::toolbar_ptr _caption_bar;
	// The status bar's toolbars: the document's repository and branch, the file's health, the code view's mode, the
	// caret's place and the editor's options (wrap, diff, zoom)
	ui::toolbar_ptr _repository_bar;
	ui::toolbar_ptr _file_health_bar;
	ui::toolbar_ptr _mode_bar;
	ui::toolbar_ptr _cursor_bar;
	ui::toolbar_ptr _view_options_bar;
	std::vector<ui::command_ptr> _caption_commands;
	// The bars' buttons that stand for table commands, whose state is the table's
	std::vector<ui::command_ptr> _bar_commands;
	ui::command_ptr _menu_command;
	ui::command_ptr _folder_command;
	ui::command_ptr _update_command;
	ui::command_ptr _repository_command;
	ui::command_ptr _file_health_command;
	// Navigate and Edit, side by side, the one the code view is in checked
	ui::command_ptr _navigate_command;
	ui::command_ptr _edit_command;
	ui::command_ptr _cursor_command;
	ui::command_ptr _wrap_command;
	ui::command_ptr _diff_toggle_command;
	ui::command_ptr _zoom_command;
	// The title bar's Review button, whose text counts what is left to review
	ui::command_ptr _review_command;
	ui::command_tooltips _tooltips;

	// Whether the status bar is laid out for Explore, where the editor's own items give way to Explore's status
	bool _status_bar_explore_mode = false;
	int _last_caret_line = -1;
	int _last_caret_col = -1;
	std::string _last_crumb_symbol;

	// The address box: breadcrumbs of where the document (or Explore lens/zoom) is, and while it is typed in an edit
	// with quick open's results under it
	ui::breadcrumbs_ptr _breadcrumbs;
	// What each breadcrumb names: the folder, the document, or an Explore node/lens
	std::vector<core::file_path> _crumb_paths;
	std::vector<int32_t> _crumb_explore_nodes; // >= 0: treemap node_index; -1: not explore; -2: lens picker
	bool _crumb_has_symbol = false;
	ui::completion_box_ptr _address;
	std::shared_ptr<ui::completion_router> _quick_open;
	// The pane that had the keyboard before the box took it, which has it back when the box closes
	view_focus _address_return = view_focus::text;

	// Makes the bars, the address box and the element tree for _frame; split from init so a test can give a frame of
	// its own
	void build_window_content();
	void create_bars();
	// The icon font, the glyphs the chrome draws from it, and the palette every bar, panel and popup is drawn in
	static void install_icons();
	void update_bars();
	// The bars' buttons' states, from the table, as the window idles: true when they changed size
	bool refresh_bar_states(bool relayout = true);
	void sync_sidebar_nav();
	void sync_status_bar_layout(bool force = false);
	void update_status();
	void update_breadcrumbs();
	[[nodiscard]] std::string active_symbol_at_caret() const;
	[[nodiscard]] std::vector<ui::command_ptr> main_menu();
	[[nodiscard]] ui::command_ptr bar_command(command_id id, icon_index icon);
	// The main menu under its button, as a press on the button opens it: Alt+F
	void open_main_menu();
	// Why a command is dimmed, which its menu row and button say as the pointer rests on them
	[[nodiscard]] std::string disabled_reason(command_id id) const;

	// The window fills its screen
	bool _full_screen = false;
	void set_full_screen(bool full);

	// Opens the address box with a provider of its own, or quick open's router, showing text
	void open_address(const ui::completion_provider_ptr& provider, std::string_view text);
	void address_ended(ui::completion_box::end_reason reason);
	void breadcrumb_pressed(size_t index);
	[[nodiscard]] bool address_has_focus() const;

	// The one accelerator dispatcher: the command table's keys and chords, through its command set, a disabled
	// command's key left to the focused control
	bool dispatch_key(platform::key key, platform::key_state keys);

	// Declared before the views: each of them holds a reference to it, so it has to
	// be constructed first.
	view_styles _styles;

	doc_view_ptr _doc_view;
	folder_view_ptr _files_view;
	search_view_ptr _search_view;
	changes_view_ptr _changes_view;
	// A file's changes, side by side in the document pane's place: made when they first show
	diff_view_ptr _diff_view;
	// Full-window Code Explore mode (F4): made when it first shows
	explore_view_ptr _explore_view;
	explore::model_ptr _latest_explore_model;
	bool _explore_shown = false;
	bool _explore_building = false;
	bool _cpp_index_building = false;
	bool _sidebar_overview_visible = true;
	uint32_t _sidebar_overview_gen = 0;
	uint64_t _explore_generation = 0;
	// A file pivoted onto from Explore's Dependencies lens, in place of the document
	core::file_path _explore_focus_file;
	// Files marked reviewed, by normalized forward-slash path, with a hash of the text that was reviewed: the agent
	// changing a file again puts it back in the queue
	std::unordered_map<std::string, uint64_t, core::ihash, core::ieq> _reviewed_files;
	std::unordered_map<std::string, std::vector<changed_symbol_entry>, core::ihash, core::ieq> _changed_file_symbols;
	std::shared_ptr<std::atomic<uint64_t>> _refs_generation = std::make_shared<std::atomic<uint64_t>>(0);

	// The window's element tree: the title bar over the panes and the status bar under them, the splits that place the
	// panes and the root that holds them. Each refers to what is declared above it - the bars, the address box and the
	// views - so it goes before them
	ui::title_bar_ptr _title_bar;
	ui::status_bar_ptr _status_bar;
	std::unique_ptr<sidebar_nav_control> _sidebar_nav;
	std::unique_ptr<sidebar_root_element> _sidebar_root;
	std::unique_ptr<ui::split_element> _panel_element;
	ui::element_ptr _root_element;

	// Where background work runs and hands its result back: libdesktop's workers and the UI thread, or a test's
	platform::executor _executor;

	// Runs work through the executor's background and hands what it returns to done through its foreground, unless Rethinkify
	// has gone by then: work reads only what it was given, never this, which done may use
	template <class Work, class Done> void in_background(Work work, Done done)
	{
		_executor.background(
			[work = std::move(work), done = _scope.guard(std::move(done)), foreground = _executor.foreground]() mutable
		{
			if constexpr (std::is_void_v<std::invoke_result_t<Work&>>)
			{
				work();
				foreground(std::move(done));
			}
			else foreground([result = work(), done = std::move(done)]() mutable { done(std::move(result)); });
		});
	}

	// How a quick open result reaches Rethinkify once chosen: results are made off the UI thread and kept by the box, so each
	// goes through Rethinkify's scope, and does nothing once Rethinkify has gone
	[[nodiscard]] quick_open::app_link link()
	{
		return _scope.guard([this](const std::function<void(app_state&)>& use) { use(*this); });
	}

	// Config-based startup state
	core::file_path _startup_folder;
	core::file_path _startup_document;
	std::vector<core::file_path> _recent_root_folders;
	std::vector<core::file_path> _recent_root_documents;
	spell_check_mode _spell_check_mode = spell_check_mode::disabled;

	index_item_ptr _active_item;
	index_item_ptr _root_folder;
	view_mode _mode = view_mode::edit_text_files;
	app_commands _commands;

	std::atomic<uint32_t> _invalid = 0;

	struct split_state
	{
		double _ratio = 0.5;
		static constexpr double min_ratio = 0.05;
		static constexpr double max_ratio = 0.95;
	};
	// The sidebar's width as a share of the window: the Files and Search panels keep one, the Review queue, which
	// reads better wide, another
	split_state _panel_splitter{0.2};
	split_state _review_splitter{0.28};
	bool _changes_panel = false; // left pane shows the Review queue instead of the folder tree

	// The document pane never shrinks below this, however the splitters are dragged
	[[nodiscard]] int min_pane_width() const { return static_cast<int>(160 * _styles.dpi_scale); }

	void toggle_changes_panel();
	void set_changes_panel(bool visible);
	void populate_changes_panel();
	// The changed files in review order, unreviewed first
	[[nodiscard]] std::vector<core::file_path> all_changed_files() const;
	void step_changed_file(bool forward);
	// The divider's place, kept for the panel it was dragged beside, and put back for the panel shown
	void remember_panel_ratio();
	void apply_panel_ratio();

	// Where the splitter places every pane for a given client area; kept as pure arithmetic for headless checks.
	struct pane_bounds
	{
		core::recti panel, document;
	};

	[[nodiscard]] pane_bounds layout_bounds(const core::recti& bounds) const;

	std::vector<command_def> make_commands();
	explicit app_state(platform::executor executor);
	// Out of line, where the views it owns are complete types
	~app_state() override;

	// platform::app / ui::app lifecycle. Console modes are parsed before any frame is created. An agent's window out of
	// sight is drawn by the software renderer, whose pictures a screenshot captures
	bool wants_gpu() const override { return !_agent || _agent->options().presence == ui::agent_presence::visible; }
	const ui::frame_host* as_frame_host() const noexcept override { return this; }
	bool key_down(platform::key key, platform::key_state keys) override;
	bool text_input(std::string_view text) override;
	ui::focus_mode focus_mode() const override;
	void track_menu(ui::frame& parent, core::recti bounds, const std::vector<ui::command_ptr>& commands) override;
	bool pre_init() override;
	bool parse_command_line(std::string_view command_line) override;
	int run_console_mode() override;
	core::mcp::server_ptr agent_server() override { return ui::agent_server(_agent); }
	bool load_settings(const platform::setting_file_ptr& store) override;
	bool init(std::string_view command_line) override;
	// The folder init opens: one named on the command line, else the folder open last time or the current directory
	[[nodiscard]] core::file_path startup_root() const;
	void idle() override;
	void frame_tick() override;
	bool can_exit() override;
	void exit() override;
	void final_exit() override;

	// The main window; no_frame() before it is made and after it has gone
	[[nodiscard]] ui::window_frame& window() const { return _frame ? *_frame : ui::no_frame(); }

	// ui::agent_app: the window, its host, the command table's commands by their ids, what keeps it busy, and what it
	// shows
	core::mcp::server_info agent_info() override;
	std::vector<std::pair<std::string, std::string>> agent_help() override;
	ui::window_frame& agent_window() override { return window(); }
	ui::frame_host* agent_window_host() override { return this; }
	std::vector<ui::agent_command> agent_commands() override;
	std::vector<std::string> agent_busy() override;
	std::string agent_view(core::json::writer& json, size_t listed) override;
	void add_agent_tools(ui::agent_host& host);
	void add_document_mcp_tools(ui::agent_host& host);
	void add_navigation_mcp_tools(ui::agent_host& host);
	void add_workspace_mcp_tools(ui::agent_host& host);
	void add_explore_mcp_tools(ui::agent_host& host);
	void add_quality_mcp_tools(ui::agent_host& host);
	// What change_briefing and code_quality answer, once the workspace model is built
	core::mcp::tool_result change_briefing_result(int max_files);
	core::mcp::tool_result code_quality_result(const std::string& file_query, const std::string& prefix_filter,
	                                           bool exclude_tests, bool exclude_generated, size_t limit);
	core::mcp::tool_result file_quality_result(const explore::model_ptr& em, const std::string& file_query,
	                                           size_t limit);
	core::mcp::tool_result workspace_quality_result(const explore::model_ptr& em, const std::string& prefix_filter,
	                                                bool exclude_tests, bool exclude_generated, size_t limit);

	//
	// The workspace: the repositories the root holds and what git says of each
	//

	std::vector<repository> _repos;

	// The repository the document on screen is in, or the folder's only one
	[[nodiscard]] const repository* target_repository() const;
	[[nodiscard]] repository* find_repository(const core::file_path& path);
	// The repository holding path, the innermost where they nest
	[[nodiscard]] const repository* repository_of(const core::file_path& path) const;
	// Selects a folder in the Files panel, where a repository's projects and their buttons are
	void show_folder_in_files(const core::file_path& path);

	std::unique_ptr<git::status_runner> _git;
	std::unique_ptr<git::history_runner> _git_history;
	// git runs through this, so a test can stand in for it
	tools::spawn_function spawn_git = platform::spawn_child_process;
	core::file_path _git_path;
	bool _git_searched = false;
	int64_t _git_refreshed_ms = 0;
	// Reads git status for a repository, or every one where empty: never more than one at a time each
	void refresh_git(const core::file_path& repo = {});
	void on_git_status(const core::file_path& repo, const std::optional<git::status>& status);
	// Reads bounded read-only git commit history for timeline, churn heat and Explore
	void refresh_git_history(const core::file_path& repo = {});
	void on_git_history(const core::file_path& repo, std::optional<git::repo_history> history);

	//
	// Explore mode (F4), Sidebar Overview, Lexical References, Sticky Scope & Minimap Radar
	//
	void make_explore_view();
	void toggle_explore();
	void show_explore(bool show);
	[[nodiscard]] bool explore_shown() const noexcept { return _explore_shown; }
	void set_sidebar_overview_visible(bool visible);
	[[nodiscard]] bool sidebar_overview_visible() const noexcept { return _sidebar_overview_visible; }
	void refresh_sidebar_overview();
	void rebuild_explore_model();
	void filter_sidebar_by_day(uint32_t day);
	void filter_sidebar_by_day_range(uint32_t first_day, uint32_t last_day);
	void toggle_file_reviewed(const core::file_path& path);
	[[nodiscard]] bool is_file_reviewed(const core::file_path& path) const;
	void find_references_at_caret();
	void find_references_for(std::string_view name);
	void go_to_test();
	void refresh_minimap_markers();
	[[nodiscard]] std::pair<std::string, int> sticky_scope_at(int top_line_0based) const;
	void update_changed_symbols_for(const core::file_path& path, std::span<const int> changed_lines);
	// Applies root content element switch (panes <-> Explore)
	void sync_root_content();

	//
	// Projects: what the folder holds that runs, builds or tests, each a row in the Files panel whose buttons open a
	// console in its folder, running its command or not
	//

	std::vector<projects::project> _projects;
	uint64_t _projects_generation = 0;
	bool _projects_expanded = true;
	// Run commands the user wrote in place of the ones worked out, by project folder
	std::map<std::string, std::string, core::iless> _run_overrides;
	// Visual Studio's folder, found the first time a CMake project's console needs its environment
	core::file_path _vs_install;
	bool _vs_searched = false;

	// Finds the projects off the UI thread, from the manifests the folder index holds
	void detect_projects();
	// The project the document on screen belongs to, -1 for none
	[[nodiscard]] int document_project() const;
	enum class project_action : uint8_t
	{
		console,
		run,
		build,
		test,
	};
	// Opens a console in the project's folder, running the action's command, and says so in the message bar
	void run_project(size_t index, project_action action);
	[[nodiscard]] std::string project_command(const projects::project& p, project_action action);
	// Whether the document's project has the action's command
	[[nodiscard]] bool can_run_project(project_action action) const;
	[[nodiscard]] std::vector<ui::command_ptr> project_menu(size_t index);
	// The main menu's Project submenu: the document's project's commands, then every project to choose from
	[[nodiscard]] std::vector<ui::command_ptr> project_submenu();
	// The run command typed into the address box, kept for the project
	void edit_run_command(size_t index);
	// Opens a console where a test cannot see it: libdesktop's open_terminal, or a test's stand-in
	std::function<bool(const core::folder_path&, std::string_view, std::string_view)> open_terminal =
		[](const core::folder_path& folder, const std::string_view command, const std::string_view title)
	{
		return platform::open_terminal(folder, command, title);
	};
	// /projects: the projects a folder holds and their commands, printed
	static int print_projects(std::string_view folder);
	// /audit: what the review finds in each repository's recent commits - since a date git reads, when since names
	// one - as a report or a line of JSON a finding
	static int print_review_audit(std::string_view folder, size_t commits, std::string_view since, bool json);

	//
	// Review: everything changed since the checkpoint - or HEAD, before one is set - read off the UI thread, each
	// file's change analysed (functions, signals, dependencies, copies), and ordered for reading
	//

	struct checkpoint_state
	{
		int64_t time = 0; // seconds since 1970, as std::time gives them
		// Each repository's HEAD when the checkpoint was set, by repository path
		std::unordered_map<std::string, std::string, core::ihash, core::ieq> heads;
		// The text of each file that differed from HEAD then, by normalized path
		std::unordered_map<std::string, std::shared_ptr<const std::string>, core::ihash, core::ieq> texts;
	};
	std::optional<checkpoint_state> _checkpoint;
	bool _checkpoint_pending = false;
	review::model_ptr _review;
	uint32_t _review_generation = 0;
	int64_t _review_due_ms = 0;
	bool _review_building = false;
	// Asked for again while one was being read: read again once it is done
	bool _review_again = false;
	std::vector<review::note> _notes;
	// What a registry said of a package, by "ecosystem:name", for the session
	std::unordered_map<std::string, deps::verdict, core::ihash, core::ieq> _dependency_verdicts;
	std::unordered_set<std::string, core::ihash, core::ieq> _dependency_checks_running;
	bool _check_dependencies_online = false;
	// Whether a report a crashed run left is sent: on until the user turns it off
	bool _send_crash_reports = true;

	// The review is read again once git's answers about a burst of changes have arrived
	void request_review();
	void rebuild_review();
	void on_review_built(review::model_ptr model, uint32_t generation);
	void clear_review_state();
	// Marks everything reviewed and takes what is on disk now as the baseline the next turn is read against
	void set_checkpoint();
	void clear_checkpoint();
	[[nodiscard]] const review::file_entry* review_entry(const core::file_path& path) const;
	[[nodiscard]] bool is_review_changed_line(const core::file_path& path, int line_0based) const;
	// Whether the review found anything in a file not yet marked reviewed
	[[nodiscard]] bool has_findings() const;
	// The changed file the review commands act on: the one whose changes show, else the document if it changed
	[[nodiscard]] const review::file_entry* review_target() const;
	void mark_reviewed_and_next();
	// Opens the changes of the next file left to review after path, in the queue's order
	void review_next_after(const core::file_path& path);
	// Where Next Finding is: the line of the finding it showed last
	int _last_finding_line = -1;
	// The review's findings on a file as the changes view's chips
	void show_findings_of(const core::file_path& path);
	// Steps through the findings of the review, in queue order: in the changes while they show, else in the editor
	void step_finding(bool forward);
	// The finding chosen last - in the Review queue, by Next Finding or by its dot in the gutter - whose message the
	// editor shows over its line while its file is open; no path for none
	struct chosen_finding
	{
		core::file_path path;
		int line = -1;
	};
	chosen_finding _chosen_finding;
	// Opens a file in the editor at a finding's line, with why it needs a look over the line and a message in the status
	// bar, where one is given
	void open_finding(const core::file_path& path, int line, std::string message = {});
	void choose_finding(const core::file_path& path, int line);
	void clear_chosen_finding();
	// Gives the editor the chosen finding's message where its file shows, and takes it away elsewhere
	void annotate_document();
	[[nodiscard]] std::vector<ui::line_annotation> finding_annotations(const core::file_path& path, int line) const;
	// A note on a line, typed into the address box: by default the change shown's line, or the caret's
	void add_note(const core::file_path& path = {}, int line = -1);
	void remove_note(size_t index);
	// The notes and the findings left, as a prompt for the agent, on the clipboard
	void copy_prompt();
	void set_check_dependencies_online(bool enabled);
	void check_dependencies(const review::model& model);
	// The registries' answers so far, put into the review's findings
	void apply_dependency_verdicts();
	// What the baseline is, as the queue and the prompt name it: "HEAD", or "the checkpoint at 14:02"
	[[nodiscard]] std::string baseline_label() const;
	[[nodiscard]] const core::file_path& find_git();
	// Reads the baseline's texts: one git cat-file --batch for a repository, or a test's stand-in
	std::function<trends::object_reader(const core::file_path& git, const core::file_path& repo)> open_object_reader =
		[](const core::file_path& git, const core::file_path& repo) -> trends::object_reader
	{
		std::shared_ptr<trends::batch_process> process = trends::batch_process::start(git, repo);
		if (!process) return {};
		return [process](const std::string_view rev, const std::string_view path)
		{
			return process->read(rev, path);
		};
	};
	// Asks a package's registry about it, or a test's stand-in, so no test reaches the network
	std::function<deps::verdict(deps::ecosystem, std::string_view)> check_dependency_online =
		[](const deps::ecosystem e, const std::string_view name)
	{
		return deps::check_online(e, name);
	};

	//
	// Trends: what each week's commits did to the code, from bounded history read through git cat-file --batch
	//

	std::unordered_map<std::string, std::shared_ptr<const trends::model>, core::ihash, core::ieq> _trends;
	// The history each repository's trends were read from, so a history read again has them read again
	std::unordered_map<std::string, std::weak_ptr<const git::repo_history>, core::ihash, core::ieq> _trends_history;
	std::shared_ptr<const trends::model> _trends_total;
	bool _trends_building = false;
	void refresh_trends();

	core::file_path _clang_format_exe;
	bool _clang_format_searched = false;

	// Lines modified during the most recent external disk reload (per file, 0-based); cleared on local edit
	std::unordered_map<std::string, std::set<int>, core::hash, core::eq> _reloaded_lines;
	// External headers lazily indexed via compile_commands.json include directories
	std::set<std::string, core::iless> _indexed_external_headers;

	// Every question Rethinkify asks before acting goes through here, so a test can answer it
	std::function<int(std::string_view, uint32_t)> ask_user;
	[[nodiscard]] int ask(std::string_view text, uint32_t style) const;

	void format_active_document();
	[[nodiscard]] bool is_reloaded_changed_line(const core::file_path& path, int line_0based) const;
	[[nodiscard]] code_view_hooks make_view_hooks();
	// Says, while navigating, that the text does not change and how to edit it
	void say_edit_refused();

	// The browser's item for a file, adding one at the top when the index leaves the file
	// out - a sibling checkout, a fetched dependency, a gitignored build output - so opening
	// it never moves the root away from the project
	index_item_ptr item_in_browser(const core::file_path& path);

	//
	// C++ navigation
	//

	// Replaced wholesale by the worker; only the UI thread reads or mutates it
	// The C/C++ symbol index and compressed identifier/trigram reverse index (built in one pass off-thread)
	std::shared_ptr<cpp::index> _cpp_index;
	idx::reverse_index_ptr _reverse_index;
	uint64_t _cpp_index_generation = 0;

	// Where the last Go to Definition looked, so pressing it again offers the next
	std::string _goto_word;
	size_t _goto_next = 0;

	// A place Back and Forward return to: a document - in the editor, or its changes - where its caret or its changes
	// were, the sidebar's panel then, and the finding chosen in it, whose message showed over its line; or Explore, with
	// its lens and options, the folder it was zoomed into and the file whose neighbourhood it showed
	struct visited_location
	{
		core::file_path path;
		int line = 0;
		int column = 0;
		bool changes = false;
		sidebar_panel_kind panel = sidebar_panel_kind::files;
		int finding = -1;
		bool explore = false;
		explore::lens lens = explore::lens::map;
		explore::color_mode color = explore::color_mode::language;
		explore::dep_scope dep_scope = explore::dep_scope::includes;
		bool changes_as_map = false;
		std::string zoom{};
		core::file_path focus_file{};

		[[nodiscard]] bool empty() const { return !explore && path.is_empty(); }
	};
	core::file_path _goto_origin;
	visited_location _goto_destination;

	static constexpr size_t max_history = 64;
	static constexpr size_t max_indexed_source_size = 4 * 1024 * 1024;
	std::vector<visited_location> _back;
	std::vector<visited_location> _forward;

	void rebuild_cpp_index();

	// Resident documents, including undo back to saved text, override the disk index.
	void reindex_open_documents();

	[[nodiscard]] bool can_navigate_cpp() const;
	// The name at the caret and what is written before it: the qualifier of std::string - "std" - or of
	// ui::style::colors - "ui::style" - and whether it is reached as a member, through . or ->
	struct caret_name
	{
		std::string word;
		std::string qualifier;
		bool member = false;
	};
	[[nodiscard]] caret_name name_at_caret() const;
	[[nodiscard]] caret_name name_at(const text_location& at) const;

	// Navigating or editing: the code view's mode, which the status bar's two buttons switch and a setting keeps. A
	// session starts navigating; a test, editing, as the editor always did.
	bool _navigating = false;
	[[nodiscard]] bool navigating() const { return _navigating; }
	void set_navigating(bool on);
	// While navigating, the text a place in the document links from: a name the index declares, an include that
	// resolves to a file. The last line and word asked about are kept, as the pointer asks as it moves.
	[[nodiscard]] std::optional<ui::text_selection> link_at(const text_location& at);
	// Whether a place in the document is code, rather than in a comment or a string
	[[nodiscard]] bool is_code_at(const text_location& at) const;
	struct link_answer
	{
		const document* doc = nullptr;
		uint64_t content = 0;
		uint64_t index = 0;
		ui::text_selection range{};
		bool link = false;
		// Where it leads: what a C or C++ name means, or the file an include names
		std::optional<cpp::resolution> resolution;
		core::file_path include;
	};
	link_answer _link_answer;
	// What the status bar says while the pointer rests on a link: where a click goes
	std::string _hover_text;
	void hover_link(const std::optional<ui::text_selection>& link);
	[[nodiscard]] std::string describe_link(const link_answer& link) const;

	// The C and C++ resolver over the index and the open documents as they are now: made again when either changes,
	// with the texts it read, which live as long as it does
	std::unique_ptr<cpp::resolver> _resolver;
	const cpp::index* _resolver_index = nullptr;
	uint64_t _resolver_index_generation = 0;
	uint32_t _resolver_content = ~uint32_t{0};
	std::unordered_map<uint32_t, std::string> _resolver_texts;
	std::unordered_map<std::string, document_ptr> _resolver_documents;
	// The open documents were indexed as they are at this content generation
	uint32_t _indexed_content = ~uint32_t{0};
	const cpp::index* _indexed_index = nullptr;
	void ensure_open_documents_indexed();
	[[nodiscard]] cpp::resolver& resolver();
	[[nodiscard]] std::string_view indexed_text(uint32_t file);
	// What the name starting at a place in the document means, for C and C++; none for another language
	[[nodiscard]] std::optional<cpp::resolution> resolve_at(const text_location& word_start);
	// Goes where a resolution leads, the which-th of its candidates; qualifier is what the name was written with
	void go_to_resolution(const cpp::resolution& res, const std::string& word, size_t which,
	                      std::string_view qualifier = {});
	// What F12 is cycling through, and the name it was pressed on
	std::vector<cpp::symbol> _goto_candidates;
	cpp::resolution::basis _goto_basis = cpp::resolution::basis::none;
	// Follows the link at a place to the most relevant place: from a use to the definition, from a definition to its
	// declaration and back, from a name declared nowhere else to its references, and from an include to the file
	void follow_link(const text_location& at);
	// A link pressed in a Markdown document: a file in the folder, a heading in one by its anchor, or a page on the web
	void follow_markdown_link(std::string_view target);
	// The anchor a Markdown heading is linked to by, #what-it-says
	[[nodiscard]] static std::string heading_anchor(std::string_view heading);
	// Where the name at a place is declared rather than defined, or defined rather than declared
	void go_to_counterpart_at(const text_location& at, bool declaration);
	// Goes to one of a name's declarations, and says which of how many, so pressing Go to Definition again goes on; a
	// guess says it is one
	void go_to_candidate(const std::vector<cpp::symbol>& found, size_t which, const std::string& word,
	                     bool guessed = false);
	// What a name can mean as written: a qualified one only what its qualifier's scope declares, a member a class's
	// member where the folder has one
	[[nodiscard]] std::vector<cpp::symbol> filter_candidates(std::vector<cpp::symbol> found,
	                                                         const caret_name& name) const;
	[[nodiscard]] std::vector<cpp::symbol> rank_candidates(std::vector<cpp::symbol> found,
	                                                       const core::file_path& preferred_file = {}) const;
	[[nodiscard]] std::string describe_symbol(const cpp::symbol& s) const;
	void go_to_definition();
	// Resolves #include directives in the active file via compile_commands.json include dirs and indexes external headers lazily
	bool try_open_include_at_caret();
	bool index_included_external_headers(const core::file_path& source_path, std::string_view text);
	[[nodiscard]] std::span<const core::file_path> active_include_dirs() const;
	void go_to_symbol(const cpp::symbol& s, std::string message = {});
	void switch_header_source();
	// Remembers where the window is, before going somewhere else, for Back to return to
	void record_location() override;
	[[nodiscard]] visited_location current_location() const;
	// Puts the window back at a place: its document, in the editor or its changes, the sidebar's panel and its row; or
	// Explore as it was
	void go_to_location(const visited_location& place);
	void show_explore_at(const visited_location& place);
	// Whether a remembered place is still there to return to: its document not deleted since, or Explore
	[[nodiscard]] bool can_return_to(const visited_location& place) const;
	void go_back();
	void go_forward();
	[[nodiscard]] bool can_go_back() const { return !_back.empty(); }
	[[nodiscard]] bool can_go_forward() const { return !_forward.empty(); }

	// 'a.cpp' to 'a.h' and back, trying the usual extensions in order
	[[nodiscard]] static std::vector<std::string> counterpart_names(std::string_view name);
	[[nodiscard]] static bool is_indexable_source(std::string_view path);

	//
	// Quick open: what the address box's providers read on the UI thread, and what choosing a result does
	//

	// Bumped whenever the folder tree changes shape, so quick open takes its catalog again
	uint64_t _tree_generation = 0;
	uint64_t _catalog_generation = ~uint64_t{0};
	quick_open::file_catalog_ptr _catalog;
	// The C/C++ index's symbols as the index was last built, which '#' matches
	quick_open::symbol_catalog_ptr _symbols;
	static constexpr size_t max_recent_files = 50;
	static constexpr size_t saved_recent_files = 20;
	static constexpr size_t max_recent_files_shown = 10;
	static constexpr size_t max_recent_commands = 20;
	// Most recent first
	std::vector<core::file_path> _recent_files;
	std::vector<std::string> _recent_commands;

	// '@''s answer for a document, kept until the document changes
	struct symbols_cache
	{
		std::weak_ptr<document> doc;
		uint32_t generation = 0;
		std::vector<quick_open::symbol_entry> symbols;
	};
	symbols_cache _symbols_cache;

	[[nodiscard]] quick_open::file_catalog_ptr file_catalog();
	void remember_file(const core::file_path& path);
	void remember_command(const std::string& title);
	// What '@' lists for the document: its C/C++ declarations, or a Markdown document's headings
	[[nodiscard]] std::vector<quick_open::symbol_entry> document_symbols();
	// Opens a file where quick open points - a line and column, or where it was left - and records where the caret
	// was, so Back returns there
	void open_location(const core::file_path& path, int line = -1, int column = -1, int length = 0);
	void go_to_line(int line, int column);
	void open_root_folder(const core::file_path& folder);
	// Makes a folder the workspace, as starting Rethinkify on it does: false, and a message, when it is no folder
	bool open_folder(const core::file_path& folder);
	// Open Folder...: the folder the picker chooses
	void on_open_folder();
	// The folder picker, starting at path, which a test stands in for; true with the folder chosen
	std::function<bool(core::folder_path& path)> pick_folder = [](core::folder_path& path)
	{
		return platform::browse_for_folder(nullptr, path, "Open Folder");
	};
	void search_in_files(std::string_view text);
	void list_folder(const index_item_ptr& folder) override;
	[[nodiscard]] std::vector<ui::list_cell> row_cells(const index_item_ptr& item) const override;

	std::vector<ui::command_ptr> build_menu();
	// The editor's text size as a percentage of its usual size, which the menu's zoom row shows
	[[nodiscard]] int zoom_percent() const;
	// A copy of the table's command for a menu or a button, which runs what the table's does and is brought up to date
	// as the table's is, with what a menu changes of it
	ui::command_ptr command_menu_item(command_id id, std::function<void()> action_override = nullptr,
	                                  std::function<bool()> is_enabled_override = nullptr,
	                                  std::function<bool()> is_checked_override = nullptr,
	                                  std::string text_override = {}) const override;

	void ensure_visible(const text_location& pt) override;

	void invalidate_lines(int start, int end) override;
	void lines_changed(int start, int end) override;
	void line_count_changed(int at, int delta) override;

	void path_selected(const index_item_ptr& item) override
	{
		if (platform::is_directory(item->path)) return;
		if (_explore_shown) show_explore(false);
		if (item != active_item() || _changes_shown) record_location();
		load_doc(item);
	}

	// The document may still be loading, so the match is selected from the load continuation
	void open_path_and_select(const index_item_ptr& item, int line, int col, int length) override;
	void open_path_and_select(const index_item_ptr& item, int line, int col, int length, std::string message);

	void set_focus(view_focus v) override;

	void set_mode(view_mode m);

	void on_search(const std::string& text) override;
	void run_pending_search();

	void toggle_search_mode();

	// The list panel that currently has focus, and the one whose inline edit box is active
	[[nodiscard]] list_view* focused_list_view() const;
	[[nodiscard]] list_view* focused_edit_box_owner() const;
	[[nodiscard]] bool word_wrap() const { return _word_wrap; }
	void set_word_wrap(bool enabled);
	void toggle_word_wrap() { set_word_wrap(!_word_wrap); }

	void set_message(std::string text);

	// ui::frame_host callbacks keep the whole pane tree in one native frame.
	void on_window_layout(render::measure_context& mc, core::sizei extent, bool measure_only) override;
	void on_window_paint(render::draw_context& dc) override;
	void visit_elements(core::function_ref<void(ui::element&, core::pointi)> visit) override;
	bool on_event(const ui::frame_event& e) override;
	void tick();
	void system_event(platform::os_event_type event) override;
	void activate(bool is_active);
	bool is_caption_area(core::pointi loc) const override;
	void command_hover(const ui::command_ptr& c, core::recti window_bounds);
	void on_window_destroy();
	void focus_changed(bool has_focus, ui::control* child);
	platform::drop_effect drag_over(const platform::clipboard_data& data, platform::key_state keys,
	                                core::pointi loc) override;
	platform::drop_effect drag_drop(platform::clipboard_data& data, platform::key_state keys,
	                                core::pointi loc) override;

	void save_config() const;
	void apply_spell_check_mode(const document_ptr& target_doc) const;
	void set_spell_check_mode(spell_check_mode mode, bool persist = true);
	void remember_root_folder(const core::file_path& folder, const core::file_path& document = {});
	void remember_root_document(const core::file_path& folder, const core::file_path& document);

	struct recent_root_entry
	{
		core::file_path folder;
		core::file_path document;
	};

	// Entries arrive most-recent-first, the order they are written to config
	void restore_recent_root_folders(std::span<const recent_root_entry> entries);
	// Open Recent: the folders opened before and the files opened most recently
	[[nodiscard]] std::vector<ui::command_ptr> build_recent_menu();
	// The folders opened before, the one open now left out, most recent first: at most limit of them
	[[nodiscard]] std::vector<ui::command_ptr> recent_folder_items(size_t limit);
	// The status bar's folder button's menu: Open Folder, the folders opened before, and the folder open itself
	[[nodiscard]] std::vector<ui::command_ptr> build_folder_menu();
	[[nodiscard]] const std::vector<core::file_path>& recent_root_folders() const { return _recent_root_folders; }
	[[nodiscard]] const std::vector<core::file_path>& recent_root_documents() const { return _recent_root_documents; }

	[[nodiscard]] core::file_path recent_root_document(const core::file_path& folder) const
	{
		for (size_t i = 0; i < _recent_root_folders.size(); ++i)
		{
			if (_recent_root_folders[i] == folder)
				return i < _recent_root_documents.size() ? _recent_root_documents[i] : core::file_path{};
		}
		return {};
	}

	uint32_t on_about();
	void check_updates(bool manual);
	void show_available_update(std::string newest);
	void open_update_downloads() const;
	// What a crash report says of this run: its release, whether it sends reports, and the system it ran on
	[[nodiscard]] std::string crash_report_text() const;
	// Whether this run sends crash reports: not a self-test, nor an agent's session that may not reach the network
	[[nodiscard]] bool reports_crashes() const;
	void set_send_crash_reports(bool enabled);
	// Sends, drops or keeps the reports earlier runs that crashed left, as this run's settings say
	void send_crash_reports_left();

	void on_escape() override
	{
		if (_focus == view_focus::text && !_chosen_finding.path.is_empty())
		{
			clear_chosen_finding();
		}
		else if (is_search(get_mode()))
		{
			toggle_search_mode();
		}
		else if (_changes_panel)
		{
			set_changes_panel(false);
		}
	}

	std::string _message_bar_text;

	std::string_view message_bar_text() const override { return _message_bar_text; }

	void select_alternative();

	uint32_t on_run_tests();

	uint32_t on_open()
	{
		std::vector<core::file_path> paths;
		const std::vector<platform::file_dialog_filter> filters;
		if (platform::prompt_for_open_paths(nullptr, paths, filters, false) && !paths.empty()) load_doc(paths.front());
		return 0;
	}

	uint32_t on_refresh_focused_panel()
	{
		// F5 refreshes whatever the focused panel shows
		if (search_list_has_focus() && !_pending_search_text.empty())
		{
			run_pending_search();
			return 0;
		}
		return on_refresh();
	}

	uint32_t on_save()
	{
		const auto& path = active_item()->path;
		if (path.is_save_valid())
		{
			if (save_active_doc(path)) invalidate(invalid::files_layout | invalid::app_title);
		}
		else
		{
			on_save_as();
		}
		return 0;
	}

	uint32_t on_save_as()
	{
		if (save_doc())
		{
			refresh_index(root_item()->path, [this]
			{
				invalidate(invalid::files_populate);
				invalidate(invalid::app_title);
			});
		}
		return 0;
	}

	uint32_t on_new()
	{
		create_new_file(core::folder_path{save_folder().str()}.combine_file_ext("new-file", "md"), "");
		return 0;
	}

	uint32_t on_edit_reformat()
	{
		set_message(doc()->reformat_json() ? "Document reformatted." : "Only a JSON document can be reformatted.");
		return 0;
	}

	void calc_selection();

	uint32_t on_edit_remove_duplicates()
	{
		doc()->sort_remove_duplicates();
		return 0;
	}

	void update_title() const
	{
		// The document, then the folder it is worked on in, as VS Code's title names them; a file gone from the disk
		// says so
		auto name = std::string(active_item()->path.name().sv());
		if (!name.empty() && active_item()->missing_on_disk) name += " (deleted)";
		const auto folder = root_item() && !root_item()->path.is_empty() ? std::string(root_item()->path.name().sv())
		                                                                 : std::string{};
		std::string title;
		for (const auto& part : {name, folder})
			if (!part.empty()) title += part + " - ";
		title += g_app_name;
		if (_frame) _frame->title(title);
	}

	void set_active_item(const index_item_ptr& item);
	void update_info_message();

	uint32_t on_refresh()
	{
		refresh_index(root_item()->path,
		              [this] { invalidate(invalid::files_populate | invalid::search_populate | invalid::app_title); });
		return 0;
	}

	void on_navigate_next(bool forward);

	void load_doc(const index_item_ptr& item, std::function<void()> on_loaded = {});
	void load_doc(const core::file_path& path);

	bool is_path_modified(const index_item_ptr& item) const override { return is_item_modified(item); }

	// The bullet is spelled as UTF-8 bytes: without /utf-8 the compiler turns a \u escape in a
	// narrow literal into the ANSI code page, which the message box then shows as '?'
	[[nodiscard]] static std::string save_prompt_text(const std::span<const std::string> names)
	{
		auto msg = std::string("Save changes to the following files?\n\n");
		for (const auto& name : names)
		{
			msg += "  \xE2\x80\xA2 ";
			msg += name;
			msg += "\n";
		}
		return msg;
	}

	bool prompt_save_all_modified()
	{
		if (!has_any_modified()) return true;

		std::vector<std::string> modified_names;
		collect_modified_names(_root_folder->children, modified_names);

		const auto id = ask(save_prompt_text(modified_names), 3);

		if (id == static_cast<int>(platform::message_box_result::yes))
		{
			return save_all();
		}
		// No discards the changes; Cancel, or a question nothing could show, keeps them
		return id == static_cast<int>(platform::message_box_result::no);
	}

	bool save_all()
	{
		const auto success = save_all_items(_root_folder->children);
		if (!success)
		{
			set_message("Could not save one or more files.");
			return false;
		}
		invalidate(invalid::files_layout | invalid::app_title | invalid::projects);
		refresh_git();
		return true;
	}

	bool save_doc()
	{
		core::file_path path = active_item()->path;
		const std::vector<platform::file_dialog_filter> filters{{"All files", "*.*"}};
		return platform::prompt_for_save_path(nullptr, path, filters, "Save As") && save_active_doc(path);
	}

	void copy_files_to_folder(const std::vector<core::file_path>& sources, const core::file_path& dest_folder);
	void delete_item(const index_item_ptr& item);
	void rename_item(const index_item_ptr& item, const std::string& new_name) override;
	create_path_result create_new_file(const core::file_path& folder, std::string content) override;
	create_path_result create_new_folder(const core::file_path& folder);
	void show_generated_document(const core::file_path& path, const std::string& content);

	void on_idle();

	// The pane that last held the keyboard, given it back when the window is activated again
	void note_focus();
	void restore_focus() const;

	[[nodiscard]] index_item_ptr active_item() const override { return _active_item; }
	[[nodiscard]] index_item_ptr root_item() const override { return _root_folder; }
	[[nodiscard]] const view_styles& styles() const override { return _styles; }
	[[nodiscard]] view_mode get_mode() const { return _mode; }
	[[nodiscard]] app_commands& get_commands() { return _commands; }
	[[nodiscard]] const app_commands& get_commands() const { return _commands; }
	[[nodiscard]] ui::doc_view* focused_text_view() const;
	[[nodiscard]] bool list_has_focus() const;
	[[nodiscard]] bool file_list_has_focus() const;
	[[nodiscard]] bool search_list_has_focus() const;
	[[nodiscard]] bool inline_edit_has_focus() const;
	[[nodiscard]] list_view_item_ptr selected_file_list_item() const;
	[[nodiscard]] list_view_item_ptr selected_search_list_item() const;
	[[nodiscard]] bool can_copy_current_focus() const;
	[[nodiscard]] bool can_delete_current_focus() const;
	[[nodiscard]] bool copy_current_focus_to_clipboard() const;
	[[nodiscard]] bool delete_current_focus();
	// What a file command acts on: the browser's one selected row while it has the keyboard, else the document; none
	// for a document never saved
	[[nodiscard]] index_item_ptr target_item() const;
	[[nodiscard]] core::file_path target_path() const;
	void copy_target_path(bool relative);
	// A file's path on the clipboard: in full, or from the folder open
	void copy_item_path(const index_item_ptr& item, bool relative);
	// The file or folder in the system's file browser
	static void reveal_item(const index_item_ptr& item);
	[[nodiscard]] bool can_rename_target() const;
	// Starts the browser's rename of the target, in place, as F2 does there
	void rename_target();
	// A folder beside the target, or in it where it is one
	void new_folder_here();
	// Moves files and folders into a folder, as dragging them there in the browser does: documents open in them go
	// with them, unsaved work and all
	bool move_items(const std::vector<index_item_ptr>& items, const index_item_ptr& folder) override;

	//
	// A file's changes against HEAD, side by side in the document pane's place, in _diff_view
	//

	bool _changes_shown = false;
	index_item_ptr _changes_item;
	// Bumped by each request, so an answer a newer one overtook is dropped
	uint64_t _changes_generation = 0;
	platform::child_process_ptr _changes_process;
	// A process that has exited, kept until the next does rather than destroyed in its own callback
	platform::child_process_ptr _changes_retired;

	[[nodiscard]] bool changes_shown() const { return _changes_shown; }
	// The changes shown are against the file on disk rather than HEAD: Compare with Disk
	bool _changes_against_disk = false;
	// Whether git can say what changed in an item: a file, saved, in a repository with .git beside it
	[[nodiscard]] bool shows_changes_of(const index_item_ptr& item) const;
	// Whether the target is a file in a repository git reads
	[[nodiscard]] bool can_show_changes() const;
	// The changes follow the document while they show: another file's, or the editor where it has none
	void follow_changes(const index_item_ptr& item);
	// Shows the target's changes, or goes back to the editor where they show
	void toggle_changes();
	void show_changes(const index_item_ptr& item);
	// The document's edits beside its file as it is on disk
	void show_disk_changes(const index_item_ptr& item);
	[[nodiscard]] bool can_compare_with_disk() const;
	// Asks git for HEAD's text of the item, open and loaded - or reads its file, against the disk - and shows the two
	// side by side
	void read_changes(const index_item_ptr& item, uint64_t generation);
	void read_disk_changes(const index_item_ptr& item, uint64_t generation);
	// The view the changes show in, made when they first show
	void make_diff_view();
	// What the message bar says of the changes shown
	void describe_changes(const diff_model& model);
	void close_changes();
	void step_change(bool forward);
	// Reads the changes shown again, as the document they show was loaded
	void refresh_changes();
	// Something is waiting for git's text of HEAD, or for the rows worked out from it
	bool _changes_pending = false;
	// What the document pane holds: the editor, or the changes
	[[nodiscard]] ui::element* document_pane() const;
	// What the sidebar's body holds: the Files, Search or Review panel, whose scrollbar the divider beside it is
	[[nodiscard]] list_view* left_pane() const;
	// Puts the panes in the splits as the mode and the changes have them
	void place_panes();
	// True when a text-editing command should apply to the document pane
	[[nodiscard]] bool can_edit_document() const;

	//
	// Find in the document: the address box's '/', and F3 and Shift+F3 after it
	//

	// What was last looked for, which F3 finds again
	std::string _find_text;
	// Whether there is a document in the editor to look in
	[[nodiscard]] bool can_find_in_document() const;
	// Ctrl+F: the address box after '/', with the selection or what was looked for last
	void open_find();
	// Selects the match the box chose, the index-th of count, and remembers what was looked for
	void select_match(const std::string& text, const quick_open::text_match& m, int index, int count,
	                  std::string_view more);
	// The next match of what was looked for last, or going back the previous, from the selection and wrapping round
	bool find_next(bool forward);

	//
	// Following the disk: what the folder watcher reports, gathered until a burst of changes settles; open documents
	// whose files changed or went underneath them; and the tree, git and the C/C++ index brought up to date
	//

	static constexpr int64_t disk_settle_ms = 300;
	static constexpr std::chrono::milliseconds disk_tick{100};

	// How the folder open is watched: platform::monitor_folders once the window is made, so a test watches nothing
	std::function<void(const std::vector<platform::watched_folder>&)> watch_folders;
	core::file_path _watched_root;
	// The folders the index holds that changed, and the repositories whose .git did, since the burst began
	std::unordered_set<core::file_path, core::ihash> _changed_folders;
	std::unordered_set<core::file_path, core::ihash> _changed_repos;
	int64_t _disk_change_ms = 0;
	// Changed folders are being listed again, to tell whether the tree changed shape
	bool _disk_listing = false;
	// The folders the index has listed, as of _known_folders_generation
	std::unordered_set<core::file_path, core::ihash> _known_folders;
	uint64_t _known_folders_generation = ~uint64_t{0};
	// Each C/C++ source's time on disk when the index read it
	using source_times = std::unordered_map<core::file_path, uint64_t, core::ihash>;
	std::shared_ptr<const source_times> _source_times;

	// A changed folder listed again off the UI thread: the names the tree had in it, and what came and went on disk
	struct disk_listing
	{
		core::file_path path;
		// Its path from the root, '/' between its parts, as the .gitignore rules read it; empty for the root
		std::string relative;
		// Listed as it was opened, in a workspace's folder that is not a repository: no .gitignore keeps anything out of
		// it, and a folder new in it is listed in its turn
		bool opened_lazily = false;
		std::vector<std::string> shown;
		bool listed = false;
		// What is new, a new folder's tree listed with it; and the names gone
		std::vector<index_item_ptr> added;
		std::vector<std::string> removed;
	};
	// A C/C++ source's path, and its time on disk now
	using source_change = std::pair<core::file_path, uint64_t>;
	// What the listings found beside names: a C/C++ source come or gone, or changed since the index read it; and a
	// .gitignore changed since the whole tree was read, at _indexed_at, which only reading it again applies
	struct disk_findings
	{
		bool sources_moved = false;
		bool rules_changed = false;
		std::vector<source_change> changed_sources;
	};
	// When the whole tree was last read, in file-time ticks
	uint64_t _indexed_at = 0;

	void folder_changed(core::folder_path folder) override;
	// Watches the folder open, as another is opened
	void watch_root();
	[[nodiscard]] bool knows_folder(const core::file_path& folder);
	[[nodiscard]] bool disk_changes_pending() const { return !_changed_folders.empty() || !_changed_repos.empty(); }
	// Acts on a settled burst: the open documents, git's status, and the folders listed again off the UI thread
	void apply_disk_changes();
	// Puts what came and went in the tree, reading the whole tree again where a change is past patching - a document
	// open in what went, a repository come or gone, a .gitignore changed - and builds the C/C++ index again for a
	// source changed outside Rethinkify
	void apply_listings(const std::vector<disk_listing>& listings, const disk_findings& found);
	// Compares each open document with its file: one unedited is read again where it was, one edited keeps its edits
	// and says its file changed, and one whose file went is kept, marked, or let go where nothing of it would be lost
	void check_open_documents();
	// Reads a document's file again, keeping its caret and the view where they were; its edits go only when discard
	void reload_document(const index_item_ptr& item, bool discard = false);
	// What the message bar says of a document whose file changed, or went, underneath it
	void describe_disk_conflict(const index_item& item);
	// Reload from Disk: the file as it is on disk, after asking where that throws edits away
	[[nodiscard]] bool can_reload_from_disk() const;
	void reload_from_disk();

	// Where the editor's view of a document is, put back after its text is read again: the document keeps its own caret
	struct document_place
	{
		int scroll = 0;
		bool active = false;
	};
	[[nodiscard]] document_place place_of(const index_item_ptr& item) const;
	void restore_place(const index_item_ptr& item, const document_place& place);

	void invalidate(const uint32_t i) override
	{
		// A change of the tree's shape is what makes quick open take its catalog again
		if ((i & invalid::files_populate) != 0) ++_tree_generation;
		_invalid |= i;
		if (_frame) _frame->invalidate();
	}

	[[nodiscard]] uint32_t validate() { return _invalid.exchange(0); }

	[[nodiscard]] document_ptr& doc() { return _active_item->doc; }
	[[nodiscard]] const document_ptr& doc() const { return _active_item->doc; }

	// False when the file changed on disk since it was loaded and the user declined to overwrite
	[[nodiscard]] bool confirm_overwrite_external_changes(const core::file_path& path) const
	{
		const auto& d = _active_item->doc;
		if (!d || !(path == _active_item->path)) return true;

		const auto loaded_time = d->disk_modified_time();
		if (loaded_time <= 1) return true;

		const auto current_time = platform::file_attributes(path).modified;
		if (current_time == 0 || current_time == loaded_time) return true;

		return ask("This file has been modified on disk since it was opened. Overwrite those changes?", 2) ==
		       static_cast<int>(platform::message_box_result::yes);
	}

	bool save_active_doc(const core::file_path& path)
	{
		if (!confirm_overwrite_external_changes(path)) return false;

		if (_active_item->doc->save_to_file(path))
		{
			_active_item->doc->path(path);
			_active_item->path = path;
			_active_item->name = std::string(path.name().sv());
			// What is on disk is now the document's own
			_active_item->missing_on_disk = false;
			_active_item->disk_conflict = 0;
			_reloaded_lines.erase(path.str());
			invalidate(invalid::files_populate | invalid::projects);
			if (const auto repo = workspace::repository_of(_repos, path); repo >= 0)
				refresh_git(_repos[static_cast<size_t>(repo)].path);
			return true;
		}
		return false;
	}

	[[nodiscard]] bool has_any_modified() const { return any_doc_modified(_root_folder->children); }

	[[nodiscard]] bool is_item_modified(const index_item_ptr& item) const
	{
		return item->doc && item->doc->is_modified();
	}

	void update_styles();

	void on_zoom(int delta, zoom_target target) override;

	// ui::view_context — what every shared view asks the application for. The views draw no message bar of their own:
	// what the application has to say shows in the status bar.
	[[nodiscard]] std::string_view status_text() const override { return {}; }
	void on_zoom(const int delta) override { on_zoom(delta, zoom_target::text); }
	std::vector<ui::command_ptr> popup_menu_items(ui::doc_view& view, const core::pointi& at) override;
	// What a right-click offers while navigating: where the name pressed leads, and what reads the file
	std::vector<ui::command_ptr> navigation_menu_items(ui::doc_view& view, const core::pointi& at);

	void initialize_styles(const int lh, const int th)
	{
		_styles.list_font_height = std::clamp(lh, 8, 72);
		_styles.text_font_height = std::clamp(th, 8, 72);
		update_styles();
	}

	core::file_path save_folder() const override;

	// index_snapshot — Plain copy of the per-path state the index loader needs.
	// The loader runs on a worker thread and must never touch live index_item objects.
	struct index_snapshot
	{
		document_ptr doc;
		bool missing_on_disk = false;
		uint64_t disk_conflict = 0;
	};

	using index_snapshot_map = std::unordered_map<core::file_path, index_snapshot, core::ihash>;

	static void snapshot_index_items_recursive(index_snapshot_map& items_by_path, const index_item_ptr& item)
	{
		items_by_path[item->path] = {item->doc, item->missing_on_disk, item->disk_conflict};

		for (const auto& i : item->children)
		{
			snapshot_index_items_recursive(items_by_path, i);
		}
	}

	static void map_index_items_recursive(
		std::unordered_map<core::file_path, index_item_ptr, core::ihash>& items_by_path, const index_item_ptr& item)
	{
		items_by_path[item->path] = item;

		for (const auto& i : item->children)
		{
			map_index_items_recursive(items_by_path, i);
		}
	}

	static index_item_ptr make_item(const index_snapshot_map& existing, core::file_path path, bool is_folder)
	{
		auto item = std::make_shared<index_item>(path, std::string(path.name().sv()), is_folder);

		const auto found = existing.find(path);
		if (found != existing.end())
		{
			item->doc = found->second.doc;
			item->missing_on_disk = found->second.missing_on_disk;
			item->disk_conflict = found->second.disk_conflict;
		}

		return item;
	}

	// Reads a whole small file; used for .gitignore on the indexing thread
	static std::string read_text_file(const core::file_path& path)
	{
		const auto handle = platform::open_file(path, platform::file_open_mode::read);
		if (!handle) return {};

		const auto size = handle->size();
		if (size == 0 || size > 1024 * 1024) return {};

		std::string text(size, '\0');
		uint32_t total = 0;

		while (total < size)
		{
			const auto read = handle->read(reinterpret_cast<uint8_t*>(text.data()) + total, size - total);
			if (read == 0) break;
			total += static_cast<uint32_t>(read);
		}

		text.resize(total);
		return text;
	}

	// The .gitignore rules that apply in one folder of the tree, relative its path from the root: each .gitignore from
	// the root down to it, as load_index meets them on its way down
	static gitignore_rules ignore_rules_for(const core::file_path& root_path, const std::string_view relative)
	{
		gitignore_rules rules;
		auto folder = core::folder_path{root_path.str()};
		std::string base;
		const auto add = [&]
		{
			if (const auto text = read_text_file(folder.combine_file(".gitignore")); !text.empty())
				rules.add_file(text, base);
		};
		add();
		for (const auto part : std::views::split(relative, '/'))
		{
			const auto name = std::string_view(part.begin(), part.end());
			if (name.empty()) continue;
			folder = folder.combine(name);
			base = base.empty() ? std::string(name) : std::format("{}/{}", base, name);
			add();
		}
		return rules;
	}

	static index_item_ptr load_index(const core::file_path& root_path, const index_snapshot_map& existing)
	{
		index_item_ptr root = make_item(existing, root_path, true);

		// A workspace's own folders that are not repositories (nor depth-1 repo groups) - scratch space, symbols,
		// test-media - have no .gitignore above them and are left lazy until opened.
		const bool ws = workspace::is_workspace(root_path);
		if (!ws)
		{
			gitignore_rules ignores;
			load_folders(root, {}, ignores, false, existing, 0);
			return root;
		}

		// Multi-repo workspace: discover top-level & depth-2 repo groups, then walk each repository in parallel
		// across worker threads (each repo has its own independent .gitignore stack, zero shared mutation).
		gitignore_rules root_ignores;
		if (const auto text = read_text_file(core::folder_path{root_path.str()}.combine_file(".gitignore"));
		    !text.empty())
			root_ignores.add_file(text, {});

		struct repo_task
		{
			index_item_ptr item;
			std::string relative;
		};
		std::vector<repo_task> repo_tasks;

		const auto root_contents = platform::iterate_file_items(core::folder_path{root_path.str()}, false);
		root->children.clear();

		for (const auto& f : root_contents.folders)
		{
			const auto name = std::string(f.name.sv());
			if (workspace::is_artifact_folder(name)) continue;
			if (root_ignores.is_ignored(name, true)) continue;

			const auto child_folder = core::folder_path{root_path.str()}.combine_file(name);
			auto item = make_item(existing, child_folder, true);
			item->is_folder = true;
			root->children.push_back(item);

			if (workspace::is_repository(child_folder))
			{
				repo_tasks.push_back({item, name});
			}
			else if (workspace::is_repository_group(child_folder))
			{
				const auto grp_contents = platform::iterate_file_items(core::folder_path{child_folder.str()}, false);
				item->children.clear();
				for (const auto& gf : grp_contents.folders)
				{
					const auto gname = std::string(gf.name.sv());
					if (workspace::is_artifact_folder(gname)) continue;
					const auto grel = std::format("{}/{}", name, gname);
					if (root_ignores.is_ignored(grel, true)) continue;
					const auto gpath = core::folder_path{child_folder.str()}.combine_file(gname);
					auto gitem = make_item(existing, gpath, true);
					gitem->is_folder = true;
					item->children.push_back(gitem);
					if (workspace::is_repository(gpath)) repo_tasks.push_back({gitem, grel});
					else gitem->lazy = true;
				}
				for (const auto& gf : grp_contents.files)
				{
					const auto gname = std::string(gf.name.sv());
					const auto grel = std::format("{}/{}", name, gname);
					if (root_ignores.is_ignored(grel, false)) continue;
					auto gitem = make_item(existing, core::file_path{gf.folder, gf.name}, false);
					gitem->is_folder = false;
					gitem->file_size = gf.attributes.size;
					gitem->modified_time = gf.attributes.modified;
					item->children.push_back(std::move(gitem));
				}
				sort_children(item);
			}
			else
			{
				item->lazy = true;
			}
		}

		for (const auto& f : root_contents.files)
		{
			const auto name = std::string(f.name.sv());
			if (root_ignores.is_ignored(name, false)) continue;
			auto item = make_item(existing, core::file_path{f.folder, f.name}, false);
			item->is_folder = false;
			item->file_size = f.attributes.size;
			item->modified_time = f.attributes.modified;
			root->children.push_back(std::move(item));
		}
		sort_children(root);

		// Cap per-repo eager depth on mega-workspaces (> 20 repos, e.g. C:\code); deeper folders stay lazy on demand.
		const size_t per_repo_file_cap = repo_tasks.size() > 20 ? 3000u : 0u;
		const auto hw = std::thread::hardware_concurrency();
		const size_t workers = repo_tasks.size() < 3 ? 1u : std::clamp<size_t>(hw ? hw : 4u, 2u, 8u);

		if (workers == 1)
		{
			for (const auto& task : repo_tasks)
			{
				gitignore_rules local_ignores = root_ignores;
				load_folders(task.item, task.relative, local_ignores, false, existing, per_repo_file_cap);
			}
		}
		else
		{
			std::atomic<size_t> cursor{0};
			std::vector<std::thread> threads;
			threads.reserve(workers);
			for (size_t w = 0; w < workers; ++w)
			{
				threads.emplace_back([&]
				{
					for (;;)
					{
						const size_t idx = cursor.fetch_add(1, std::memory_order_relaxed);
						if (idx >= repo_tasks.size()) break;
						gitignore_rules local_ignores = root_ignores;
						load_folders(repo_tasks[idx].item, repo_tasks[idx].relative, local_ignores, false, existing,
						             per_repo_file_cap);
					}
				});
			}
			for (auto& t : threads) t.join();
		}
		return root;
	}

	// Lists a folder of the tree, and each folder below it that .gitignore leaves in, relative its path from the root:
	// ignores holds the rules from above it, and gains each .gitignore met on the way down. Hard-skips artifact dirs,
	// and when per_repo_file_cap > 0 bounds huge monorepos inside mega-workspaces by marking overflow subtrees lazy.
	static void load_folders(const index_item_ptr& folder, std::string folder_relative, gitignore_rules& ignores,
	                         const bool /*workspace*/, const index_snapshot_map& existing,
	                         const size_t per_repo_file_cap = 0)
	{
		struct pending_folder
		{
			index_item_ptr item;
			std::string relative; // '/' separated, relative to the root, empty at the root
		};

		// BFS queue guarantees top-level source files of a capped monorepo are always indexed before deep subtrees!
		std::deque<pending_folder> folders_to_load{{folder, std::move(folder_relative)}};
		size_t files_walked = 0;

		const auto join_relative = [](const std::string_view base, const std::string_view name)
		{
			return base.empty() ? std::string(name) : std::format("{}/{}", base, name);
		};

		while (!folders_to_load.empty())
		{
			const auto current = std::move(folders_to_load.front());
			folders_to_load.pop_front();

			// A folder's own .gitignore applies to everything below it
			if (const auto text = read_text_file(
					core::folder_path{current.item->path.str()}.combine_file(".gitignore"));
			    !text.empty())
				ignores.add_file(text, current.relative);

			const auto contents = platform::iterate_file_items(core::folder_path{current.item->path.str()}, false);
			current.item->children.clear();

			bool has_dotnet_project = false;
			for (const auto& f : contents.files)
			{
				const auto nm = f.name.sv();
				if (nm.size() > 7 && (core::icmp(nm.substr(nm.size() - 7), ".csproj") == 0 ||
				                      core::icmp(nm.substr(nm.size() - 7), ".fsproj") == 0))
				{
					has_dotnet_project = true;
					break;
				}
			}

			const bool capped = per_repo_file_cap > 0 && files_walked >= per_repo_file_cap;

			for (const auto& f : contents.folders)
			{
				const auto name = std::string(f.name.sv());
				if (workspace::is_artifact_folder(name)) continue;
				if (has_dotnet_project && core::icmp(name, "bin") == 0) continue;

				const auto relative = join_relative(current.relative, name);
				if (ignores.is_ignored(relative, true)) continue;

				const auto child_folder = core::folder_path{current.item->path.str()}.combine_file(name);
				auto item = make_item(existing, child_folder, true);
				item->is_folder = true;
				current.item->children.push_back(item);

				if (capped) item->lazy = true;
				else folders_to_load.push_back({item, relative});
			}

			for (const auto& f : contents.files)
			{
				const auto path = core::file_path{f.folder, f.name};
				const auto name = std::string(f.name.sv());
				if (ignores.is_ignored(join_relative(current.relative, name), false)) continue;

				auto item = make_item(existing, path, false);
				item->is_folder = false;
				item->file_size = f.attributes.size;
				item->modified_time = f.attributes.modified;
				current.item->children.push_back(item);
				++files_walked;
			}

			sort_children(current.item);
		}
	}

	static void sort_children(const index_item_ptr& folder)
	{
		std::ranges::sort(folder->children, [](const index_item_ptr& l, const index_item_ptr& r)
		{
			if (l->is_folder != r->is_folder) return l->is_folder > r->is_folder;
			return core::icmp(l->name, r->name) < 0;
		});
	}

	void refresh_index(const core::file_path& root_path, std::function<void()> on_complete = {},
	                   bool preserve_in_memory_documents = true);

	// Takes a newly indexed tree, and the repositories its folder holds
	void set_root(const index_item_ptr& root);

	// ── Search ─────────────────────────────────────────────────────────────

	struct search_input
	{
		core::file_path path;
		document_ptr doc;               // only used for direct in-process searches (tests); never crosses a thread
		std::vector<std::string> lines; // UI-thread snapshot of a modified document
		bool has_snapshot = false;
	};

	using search_results_map = std::unordered_map<core::file_path, std::vector<search_result>, core::ihash>;
	using path_set = std::unordered_set<core::file_path, core::ihash, core::ieq>;

	void execute_search(const std::string& text, std::function<void()> on_complete = {});
	static search_results_map perform_search(const std::vector<search_input>& inputs, const std::string& text,
	                                         const std::function<bool()>& is_cancelled = {});

private:
	bool _word_wrap = true;
	std::string _pending_search_text;
	// When the pending search runs, as core::now_ms; zero when none is waiting.
	int64_t _search_due_ms = 0;
	// The latest search, which a search running on a worker reads to see whether it has been overtaken
	std::shared_ptr<std::atomic<uint32_t>> _search_generation = std::make_shared<std::atomic<uint32_t>>(0);
	// The search whose results are shown; behind _search_generation while one runs.
	uint32_t _search_shown = 0;

	// Bumped by any edit or reindex; a search may only be narrowed while it is unchanged
	uint32_t _content_generation = 0;
	uint32_t _searched_generation = 0;
	std::string _searched_text;
	std::vector<core::file_path> _searched_matches;

	uint64_t _use_counter = 0;

public:
	void note_content_changed() { ++_content_generation; }
	void evict_unused_documents();
	[[nodiscard]] size_t resident_document_count() const;

private:
	[[nodiscard]] std::string relative_name(const core::file_path& path) const
	{
		auto rel_name = path.str();
		const auto root_view = _root_folder->path.str();
		if (rel_name.length() > root_view.length() &&
		    core::icmp(std::string_view(rel_name).substr(0, root_view.length()), root_view) == 0)
		{
			rel_name = rel_name.substr(root_view.length());
			if (!rel_name.empty() && (rel_name.starts_with(u8'\\') || rel_name.starts_with(u8'/')))
				rel_name = rel_name.substr(1);
		}
		return rel_name;
	}

	static bool any_doc_modified(const std::vector<index_item_ptr>& items)
	{
		for (const auto& item : items)
		{
			if (item->doc && item->doc->is_modified()) return true;
			if (item->is_folder && !item->children.empty() && any_doc_modified(item->children)) return true;
		}
		return false;
	}

	static void collect_modified_names(const std::vector<index_item_ptr>& items, std::vector<std::string>& names)
	{
		for (const auto& item : items)
		{
			if (item->doc && item->doc->is_modified()) names.push_back(item->name);
			if (item->is_folder && !item->children.empty()) collect_modified_names(item->children, names);
		}
	}

	static bool save_all_items(const std::vector<index_item_ptr>& items)
	{
		bool success = true;
		for (const auto& item : items)
		{
			if (item->doc && item->doc->is_modified() && !item->path.is_empty() && item->path.is_save_valid())
			{
				const auto saved = item->doc->save_to_file(item->path);
				if (saved)
				{
					item->missing_on_disk = false;
					item->disk_conflict = 0;
				}
				success = saved && success;
			}
			if (item->is_folder && !item->children.empty()) success = save_all_items(item->children) && success;
		}
		return success;
	}

public:
	// The document's lines as text, which a worker may read while the document changes
	static std::vector<std::string> snapshot_document_lines(const document& d)
	{
		std::vector<std::string> lines;
		lines.reserve(d.size());

		for (int i = 0; i < static_cast<int>(d.size()); i++)
		{
			std::string line_text;
			d[i].render(line_text);
			lines.push_back(std::move(line_text));
		}

		return lines;
	}

private:
	// Snapshots unsaved edits so the search worker never reads a live document.
	// Unmodified documents match the file on disk, so the worker reads those instead.
	static void collect_search_inputs(const std::vector<index_item_ptr>& items, std::vector<search_input>& inputs,
	                                  const path_set* only = nullptr)
	{
		for (const auto& item : items)
		{
			if (item->is_folder)
			{
				collect_search_inputs(item->children, inputs, only);
				continue;
			}

			if (only && !only->contains(item->path)) continue;

			search_input input;
			input.path = item->path;

			if (item->doc && (item->doc->is_modified() || !item->path.is_save_valid() || !platform::exists(item->path)))
			{
				input.doc = item->doc;
			}

			inputs.push_back(std::move(input));
		}
	}

	void collect_evictable_documents(const index_item_ptr& item, std::vector<index_item_ptr>& out) const
	{
		// Modified work is unsaved, and a generated document has a path but no matching file,
		// so neither can be recovered by reloading
		if (item->doc && item != _active_item && !item->doc->is_modified() && !item->doc->is_read_only() &&
		    platform::exists(item->path))
			out.push_back(item);

		for (const auto& child : item->children) collect_evictable_documents(child, out);
	}

	static void apply_search_results(const std::vector<index_item_ptr>& items, const search_results_map& results)
	{
		for (const auto& item : items)
		{
			if (!item->is_folder)
			{
				const auto it = results.find(item->path);
				item->search_results = (it != results.end()) ? it->second : std::vector<search_result>{};
			}
			apply_search_results(item->children, results);
		}
	}

	// What Rethinkify hands to a worker, queues for the UI thread or leaves with what may outlive it reaches Rethinkify through
	// this, and not at all once Rethinkify has gone: last, so it goes first
	platform::ui_scope _scope;
};
