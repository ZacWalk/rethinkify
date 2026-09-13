// cpp_resolve.h — Where a C or C++ name leads, worked out lexically as a reader would: a local or a parameter to where
// its function declares it; a member, reached through an object or written in a method, to the class it belongs to,
// its bases searched; any other name to what its namespaces and the file's #includes let it see; and a declaration to
// its other half. Not a compiler: docs/cpp.md says what that leaves out.

#pragma once

#include "cpp_index.h"

namespace cpp
{
	// The text of an indexed file - as the editor holds it where it is open, else as it is on disk - or empty. What it
	// returns stays valid while the resolver that read it lives
	using text_reader = std::function<std::string_view(uint32_t file)>;

	// What a name means, the likeliest first
	struct resolution
	{
		enum class basis : uint8_t
		{
			// Nothing in the folder it could mean
			none,
			// A local or a parameter of the function the name is in
			local,
			// A member of the class it is reached through, or of the class whose method it is in, or of their bases
			member,
			// Declared where the name is qualified to, in a namespace the code is in, or where the file's #includes
			// reach
			visible,
			// Declared somewhere by that name, though nothing the file can see says it is the one meant
			guessed,
		};

		basis found = basis::none;
		// Several classes or scopes declare what a guess found, and nothing says which is meant
		bool ambiguous = false;
		// The name is where it is declared: a local's or a parameter's declaration, or one the index holds
		bool at_declaration = false;
		// Where a local or a parameter is declared, 0-based, in the name's own file
		uint32_t local_line = 0;
		uint32_t local_column = 0;
		// What it may mean; for a name the index declares there, its other half - a definition's declaration, a
		// declaration's definition - where it has one
		std::vector<symbol> candidates;
	};

	class resolver
	{
	public:
		// Reads the index and the text as they are while it lives, keeping what it works out of them
		resolver(const index& idx, text_reader read);
		~resolver();
		resolver(const resolver&) = delete;
		resolver& operator=(const resolver&) = delete;

		// The name whose first character is at a 0-based line and byte column of an indexed file
		[[nodiscard]] resolution resolve(uint32_t file, uint32_t line, uint32_t column);

		// Where a guess - a name nothing the file sees declares - may be found: the folder its file is worked on in,
		// its repository; anywhere where none is given
		void guess_within(std::string_view folder);

		// Whether a file is one of those another reaches through its #includes, itself among them
		[[nodiscard]] bool sees(uint32_t file, uint32_t other);

	private:
		struct impl;
		std::unique_ptr<impl> _impl;
	};
}
