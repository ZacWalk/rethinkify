// updates.h - Interprets the latest stable GitHub release for the running version.
#pragma once

#include <expected>
#include <string>
#include <string_view>

namespace updates
{
	using check_result = std::expected<std::string, std::string>;

	// A successful result contains the newer version, or an empty string when there is none.
	check_result latest_version(int status, std::string_view body, std::string_view current);
}
