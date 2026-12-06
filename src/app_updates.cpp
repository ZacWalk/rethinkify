// app_updates.cpp - Checks for a newer stable release and exposes its downloads in the title bar.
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
