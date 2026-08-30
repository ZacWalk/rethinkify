// diff.h — Which lines two versions of a text share, as the rows of a view that shows them side by side

#pragma once

namespace diff
{
	enum class row_kind : uint8_t
	{
		same,
		// A line of the old text replaced by the line of the new across from it
		changed,
		// A line only the old text has, across from a gap
		removed,
		// A line only the new text has
		added,
	};

	// One row of a side-by-side view: a line of the old text, of the new, or one of each
	struct row
	{
		int left = -1;  // the old text's line, -1 where the row has none
		int right = -1; // the new text's line
		row_kind kind = row_kind::same;
	};

	// The rows that show two texts side by side: the lines both keep across from each other, a run of lines replaced by
	// another beside it a row at a time, and lines only one has across from a gap. Myers' algorithm finds the fewest
	// lines to add and remove; beyond max_edits it stops looking and shows the rest as replaced.
	[[nodiscard]] std::vector<row> side_by_side(std::span<const std::string> left, std::span<const std::string> right,
	                                            int max_edits = 2000);

	// What a changed row's two lines share: as many bytes at the start and at the end, ending at a character, so a view
	// can mark the middle, which is what changed
	struct shared_ends
	{
		int prefix = 0;
		int suffix = 0;
	};

	[[nodiscard]] shared_ends common_ends(std::string_view a, std::string_view b);

	// Where each change starts: the first row of every run of rows that are not the same
	[[nodiscard]] std::vector<int> change_starts(std::span<const row> rows);
}
