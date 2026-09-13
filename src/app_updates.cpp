// app_updates.cpp - Checks for a newer stable release and exposes its downloads in the title bar, and sends the crash
// reports earlier runs left.
#include "pch.h"
#include "app_state.h"
#include "json.h"
#include "updates.h"

#include <charconv>

namespace
{
	constexpr std::string_view release_api = "https://api.github.com/repos/ZacWalk/rethinkify/releases/latest";
	constexpr std::string_view downloads = "https://github.com/ZacWalk/rethinkify/releases/latest";

	std::optional<std::array<unsigned, 3>> version(std::string_view text)
	{
		std::array<unsigned, 3> parts{};
		for (size_t i = 0; i < parts.size(); ++i)
		{
			const auto at = text.find('.');
			if ((at == std::string_view::npos) != (i == parts.size() - 1)) return std::nullopt;
			const auto part = text.substr(0, at);
			const auto end = part.data() + part.size();
			const auto [ptr, error] = std::from_chars(part.data(), end, parts[i]);
			if (error != std::errc{} || ptr != end) return std::nullopt;
			if (at != std::string_view::npos) text.remove_prefix(at + 1);
		}
		return parts;
	}
}

updates::check_result updates::latest_version(const int status, const std::string_view body,
                                             const std::string_view current)
{
	if (status == 404) return std::string{}; // GitHub has no published stable release yet.
	if (status == 0) return std::unexpected("Could not reach GitHub to check for updates.");
	if (status != 200) return std::unexpected(std::format("GitHub update check returned HTTP {}.", status));

	const auto response = json::parse(body);
	if (!response || !response.root.is_object())
		return std::unexpected("GitHub returned an invalid release response.");
	if (response.root["draft"].boolean() || response.root["prerelease"].boolean()) return std::string{};

	const auto tag = response.root["tag_name"].text();
	const auto available = tag.starts_with('v') ? tag.substr(1) : tag;
	const auto newest = version(available);
	const auto installed = version(current);
	if (!newest || !installed) return std::unexpected("Could not read the release version.");
	return *newest > *installed ? std::string(available) : std::string{};
}

void app_state::check_updates(const bool manual)
{
	if (_checking_updates) return;
	_checking_updates = true;
	in_background([] {
		const auto response = platform::fetch(release_api, {{"Accept", "application/vnd.github+json"}});
		return updates::latest_version(response.status_code, response.body, RETHINKIFY_VERSION);
	}, [this, manual](updates::check_result result) {
		_checking_updates = false;
		if (!result)
		{
			core::log("updates", result.error());
			if (manual) (void)ask(result.error(), 0);
			return;
		}
		show_available_update(std::move(*result));
		if (manual)
			(void)ask(_available_version.empty() ? "No newer Rethinkify release is available."
			                                    : std::format("Rethinkify {} is available. Use the lightbulb to open downloads.",
			                                                  _available_version),
			          0);
	});
}

void app_state::show_available_update(std::string newest)
{
	_available_version = std::move(newest);
	if (!_update_command) return;
	_update_command->visible = !_available_version.empty();
	_update_command->enable = _update_command->visible;
	_update_command->tooltip_text = _update_command->visible
	                                   ? std::format("Rethinkify {} is available - open downloads", _available_version)
	                                   : std::string{};
	if (_frame) _frame->layout();
}

void app_state::open_update_downloads() const
{
	if (!platform::open(downloads)) (void)ask("Could not open the Rethinkify downloads page.", 0);
}

std::string app_state::crash_report_text() const
{
	// NDEBUG says the configuration on every platform: _DEBUG is the Microsoft compiler's alone
	constexpr std::string_view config =
#ifdef NDEBUG
		"release";
#else
		"debug";
#endif
	// An agent's session sends nothing unless it may reach the network
	return platform::crash_run_text(RETHINKIFY_VERSION, {}, reports_crashes()) +
	       std::format("\nSystem: {} {}-bit {}\nId: {}", platform::OS(), sizeof(void*) * 8, config,
	                   core::to_hex(core::crc32c(platform::user_name()), false));
}

bool app_state::reports_crashes() const
{
	return !_self_test && (!_agent || _agent->options().allow.network);
}

void app_state::set_send_crash_reports(const bool enabled)
{
	_send_crash_reports = enabled;
	set_message(enabled ? "A crash will be reported to diffractor.com by the start after it, so it can be fixed."
	                    : "Crash reports are no longer sent.");
}

void app_state::send_crash_reports_left()
{
	// Whether or not it can reach the network: a report the user has turned off is removed, not asked about again.
	// Rethinkify links no compressor, so its zip is stored.
	platform::crash_report_policy policy{.run_may_report = reports_crashes(), .user_allows = _send_crash_reports};
	in_background([policy]() mutable
	{
		const auto reports = platform::read_pending_crash_reports();
		if (reports.empty()) return size_t{0};
		policy.online = platform::test_crash_post || platform::is_online();
		return platform::send_crash_reports(reports, policy, {.host = "diffractor.com", .product = "Rethinkify"});
	}, [](size_t) {});
}
