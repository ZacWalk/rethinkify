// spawn.h — How Rethinkify starts a child process: libdesktop's spawn_child_process, or a test's stand-in

#pragma once

namespace tools
{
	using spawn_function = std::function<
		platform::child_process_ptr(const core::file_path&, std::span<const std::string>, const core::file_path&,
	                                platform::child_process_callbacks, std::span<const std::string>)>;
}
