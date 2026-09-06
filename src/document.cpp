// document.cpp — Document model implementation: text manipulation, undo/redo, file I/O

#include "pch.h"
#include "app.h"
#include "document.h"

static void find_utf8_line_boundaries(const ui::text_bytes_ptr& buffer, const int header_len,
                                      std::vector<ui::text_line>& lines)
{
	const auto* data = buffer->data();
	const auto size = static_cast<uint32_t>(buffer->size());
	uint32_t line_start = static_cast<uint32_t>(header_len);

	for (uint32_t pos = line_start; pos < size; pos++)
	{
		const auto c = data[pos];

		if (c == '\r' || c == '\n')
		{
			const auto line_len = pos - line_start;
			lines.emplace_back(buffer, line_start, line_len);

			if (c == '\r' && pos + 1 < size && data[pos + 1] == '\n') pos++; // skip \n after \r

			line_start = pos + 1;
		}
	}

	// Last line (no trailing newline)
	const auto line_len = size - line_start;
	lines.emplace_back(buffer, line_start, line_len);
}

// Decode UTF-16 file bytes into UTF-8, so the line model only ever holds UTF-8.
// Decoding is loading, which is this application's job; libdesktop-ui's buffer is
// defined as UTF-8 and never consults an encoding.
static std::vector<uint8_t> transcode_utf16_to_utf8(const std::vector<uint8_t>& data, const int header_len,
                                                    const bool is_be)
{
	const auto size = data.size();
	const auto start = static_cast<size_t>(header_len);
	const auto chars = start < size ? (size - start) / 2 : 0;

	std::wstring wide(chars, L'\0');
	const auto* src = reinterpret_cast<const uint16_t*>(data.data() + start);

	for (size_t i = 0; i < chars; i++) wide[i] = static_cast<wchar_t>(is_be ? std::byteswap(src[i]) : src[i]);

	std::string utf8;
	utf8 = platform::utf16_to_utf8(wide);
	return {utf8.begin(), utf8.end()};
}

static void find_binary_line_boundaries(const ui::text_bytes_ptr& buffer, std::vector<ui::text_line>& lines)
{
	const auto size = static_cast<uint32_t>(buffer->size());
	constexpr uint32_t bytes_per_line = 16;

	for (uint32_t pos = 0; pos < size; pos += bytes_per_line)
	{
		const auto line_len = std::min(bytes_per_line, size - pos);
		lines.emplace_back(buffer, pos, line_len);
	}
}

// Length of the longest prefix of data that ends on a complete UTF-8 sequence.
static uint32_t utf8_complete_prefix(const uint8_t* data, const uint32_t len)
{
	for (uint32_t back = 0; back < 4 && back < len; back++)
	{
		const auto c = data[len - 1 - back];
		if (core::is_utf8_continuation(static_cast<char>(c))) continue;

		uint32_t seq_len = 1;
		if ((c & 0xE0) == 0xC0) seq_len = 2;
		else if ((c & 0xF0) == 0xE0) seq_len = 3;
		else if ((c & 0xF8) == 0xF0) seq_len = 4;

		return back + 1 >= seq_len ? len : len - back - 1;
	}

	return len;
}

loaded_file_data load_lines(const core::file_path& path)
{
	loaded_file_data data;
	// The time is taken before the text is read: a write landing while it is read leaves the file newer than the time
	// kept, so the next look at the file reads it again
	const auto modified = platform::file_attributes(path).modified;
	const auto hFile = platform::open_file(path, platform::file_open_mode::read);

	if (hFile != nullptr)
	{
		const auto file_size = hFile->size();
		const auto is_bin_extension = is_binary_extension(path);
		const auto read_size = std::min(static_cast<uint32_t>(file_size), max_document_load_size);
		data.truncated = file_size > max_document_load_size;

		const auto buffer = std::make_shared<std::vector<uint8_t>>();
		buffer->resize(read_size);

		// Read the file into the buffer (may need multiple reads)
		uint32_t total_read = 0;
		while (total_read < read_size)
		{
			const auto bytes_read = hFile->read(buffer->data() + total_read, read_size - total_read);
			if (bytes_read == 0) break;
			total_read += static_cast<uint32_t>(bytes_read);
		}
		buffer->resize(total_read);

		const auto is_binary = is_binary_data({buffer->data(), total_read});

		if (is_binary || is_bin_extension)
		{
			data.encoding = file_encoding::binary;
			data.endings = line_endings::binary;

			find_binary_line_boundaries(buffer, data.lines);
		}
		else
		{
			int header_len = 0;
			const auto encoding = detect_encoding(buffer->data(), total_read, header_len);
			data.encoding = encoding;
			data.has_bom = header_len > 0;
			data.endings = detect_line_endings(buffer->data(), total_read);

			// A truncated read can stop mid-character — drop the partial tail
			if (data.truncated && (encoding == file_encoding::utf8 || encoding == file_encoding::ascii))
			{
				buffer->resize(utf8_complete_prefix(buffer->data(), total_read));
			}

			if (encoding == file_encoding::utf16 || encoding == file_encoding::utf16be)
			{
				// The line model is UTF-8 only, so decode once here rather than on
				// every render. data.encoding keeps the original, so a save writes
				// the file back in the encoding it arrived in.
				*buffer = transcode_utf16_to_utf8(*buffer, header_len, encoding == file_encoding::utf16be);
				header_len = 0;
			}

			find_utf8_line_boundaries(buffer, header_len, data.lines);
		}

		data.buffer = buffer;
		data.disk_modified_time = modified;
	}

	return data;
}

// Which documents get spell checked is an application judgement, so it stays here
// rather than in the shared buffer. Prose is checked; code and data are not.
static bool is_spell_check_extension(const std::string_view ext)
{
	static const std::set<std::string_view, core::iless> extensions = {"md", "txt"};

	return extensions.contains(ext);
}

bool should_spell_check_path(const core::file_path& path)
{
	auto ext = path.extension();
	if (!ext.empty() && ext.starts_with(L'.')) ext = ext.substr(1);
	return is_spell_check_extension(ext);
}

document::document(document_events& events, const std::string_view text, const bool is_modified,
                   const line_endings nCrlfStyle) : text_buffer(events), _events(events)
{
	_line_ending = nCrlfStyle;
	set_text(text);
	set_modified(is_modified);
}

document::document(document_events& events, const core::file_path& path, const uint64_t disk_modified_time,
                   const file_encoding encoding) :
	text_buffer(events), _events(events), _path(path), _disk_modified_time(disk_modified_time), _encoding(encoding)
{
}

void document::path(const core::file_path& path_in)
{
	_path = path_in;
	_events.invalidate(invalid::app_title);
}

file_encoding detect_encoding(const uint8_t* header, const size_t filesize, int& headerLen)
{
	if (filesize >= 4 && header[0] == 0xFF && header[1] == 0xFE && header[2] == 0x00 && header[3] == 0x00)
	{
		headerLen = 4;
		return file_encoding::utf32;
	}
	if (filesize >= 4 && header[0] == 0x00 && header[1] == 0x00 && header[2] == 0xFE && header[3] == 0xFF)
	{
		headerLen = 4;
		return file_encoding::utf32be;
	}
	if (filesize >= 3 && header[0] == 0xEF && header[1] == 0xBB && header[2] == 0xBF)
	{
		headerLen = 3;
		return file_encoding::utf8;
	}
	if (filesize >= 2 && header[0] == 0xFF && header[1] == 0xFE)
	{
		headerLen = 2;
		return file_encoding::utf16;
	}
	if (filesize >= 2 && header[0] == 0xFE && header[1] == 0xFF)
	{
		headerLen = 2;
		return file_encoding::utf16be;
	}

	headerLen = 0;

	if (filesize >= 4 && header[0] != 0 && header[1] == 0 && header[2] != 0 && header[3] == 0)
		return file_encoding::utf16; // little-endian: char,0,char,0
	if (filesize >= 4 && header[0] == 0 && header[1] != 0 && header[2] == 0 && header[3] != 0)
		return file_encoding::utf16be; // big-endian: 0,char,0,char

	return file_encoding::utf8;
}

line_endings default_line_endings()
{
	return windows_host ? line_endings::crlf_style_dos : line_endings::crlf_style_unix;
}

line_endings detect_line_endings(const uint8_t* buffer, const int len)
{
	for (int i = 0; i < len; i++)
	{
		if (buffer[i] == 0x0d)
		{
			// \r\n = DOS, \r alone = Mac
			if (i + 1 < len && buffer[i + 1] == 0x0a) return line_endings::crlf_style_dos;
			return line_endings::crlf_style_mac;
		}
		if (buffer[i] == 0x0a)
		{
			// \n alone = Unix
			return line_endings::crlf_style_unix;
		}
	}

	return default_line_endings(); // no line break to go by
}

file_lines_info iterate_file_lines(const platform::file_ptr& handle,
                                   const std::function<void(const std::string&, int)>& on_line)
{
	file_lines_info info;

	constexpr uint32_t buf_size = 64 * 1024;
	uint8_t buffer[buf_size];
	uint32_t read_len = 0;

	if ((read_len = static_cast<uint32_t>(handle->read(buffer, buf_size))) == 0) return info;

	// Sniff the first block rather than making the caller reopen the file
	if (is_binary_data({buffer, read_len}))
	{
		info.enc = file_encoding::binary;
		return info;
	}

	int header_len = 0;
	info.enc = detect_encoding(buffer, read_len, header_len);
	info.endings = detect_line_endings(buffer, read_len);

	int line_number = 0;

	if (info.enc == file_encoding::utf8)
	{
		std::string utf8_line;
		auto pos = static_cast<uint32_t>(header_len);
		bool skip_next_lf = false;

		for (;;)
		{
			for (; pos < read_len; pos++)
			{
				const auto c = buffer[pos];

				if (skip_next_lf && c == '\n')
				{
					skip_next_lf = false;
					continue;
				}
				skip_next_lf = false;

				if (c == '\r' || c == '\n')
				{
					on_line(utf8_line, line_number);
					utf8_line.clear();
					line_number++;

					if (c == '\r') skip_next_lf = true;
				}
				else
				{
					utf8_line += static_cast<char>(c);
				}
			}

			if ((read_len = static_cast<uint32_t>(handle->read(buffer, buf_size))) == 0) break;
			pos = 0;
		}

		on_line(utf8_line, line_number);
	}
	else if (info.enc == file_encoding::utf16 || info.enc == file_encoding::utf16be)
	{
		const bool is_be = (info.enc == file_encoding::utf16be);
		const auto* buffer16 = reinterpret_cast<const uint16_t*>(buffer);
		read_len /= 2;
		auto pos = static_cast<uint32_t>(header_len / 2);
		bool skip_next_lf = false;
		uint16_t pending_lead = 0;

		std::string line;

		for (;;)
		{
			for (; pos < read_len; pos++)
			{
				auto c = buffer16[pos];
				if (is_be) c = std::byteswap(c);

				if (pending_lead != 0)
				{
					if (core::is_trail_surrogate(c))
					{
						const uint32_t cp = 0x10000 + ((static_cast<uint32_t>(pending_lead) - 0xD800) << 10) +
						                    (c - 0xDC00);
						core::char32_to_utf8(std::back_inserter(line), cp);
						pending_lead = 0;
						continue;
					}
					pending_lead = 0;
				}

				if (skip_next_lf && c == '\n')
				{
					skip_next_lf = false;
					continue;
				}
				skip_next_lf = false;

				if (c == '\r' || c == '\n')
				{
					on_line(line, line_number);
					line.clear();
					line_number++;

					if (c == '\r') skip_next_lf = true;
				}
				else if (core::is_lead_surrogate(c))
				{
					pending_lead = c;
				}
				else
				{
					core::char32_to_utf8(std::back_inserter(line), c);
				}
			}

			if ((read_len = static_cast<uint32_t>(handle->read(buffer, buf_size))) == 0) break;
			buffer16 = reinterpret_cast<const uint16_t*>(buffer);
			read_len /= 2;
			pos = 0;
		}

		on_line(line, line_number);
	}

	return info;
}

bool document::save_to_file(const core::file_path& path, const line_endings nCrlfStyle /*= CRLF_STYLE_AUTOMATIC*/,
                            const bool bClearModifiedFlag /*= true*/) const
{
	auto success = false;

	// A truncated document holds only the first part of the file, so writing it back would
	// destroy the rest
	if (_read_only || _is_truncated) return false;

	// The final rename is atomic only within the destination filesystem.
	const auto tempPath = platform::temp_file(".rethinkify", path.folder());
	std::ofstream stream(platform::to_stream_path(tempPath), std::ios::binary);

	if (stream)
	{
		auto effective_style = nCrlfStyle;
		if (effective_style == line_endings::crlf_style_automatic)
			effective_style = _line_ending == line_endings::crlf_style_automatic ? default_line_endings()
			                                                                     : _line_ending;

		const char* eol;
		switch (effective_style)
		{
		case line_endings::crlf_style_unix: eol = "\n"; break;
		case line_endings::crlf_style_mac: eol = "\r"; break;
		default: eol = "\r\n"; break;
		}

		auto first = true;

		std::string line_text;

		// A file that arrived as UTF-16 is written back as UTF-16 rather than silently re-encoded
		const bool utf16 = _encoding == file_encoding::utf16 || _encoding == file_encoding::utf16be;
		const bool big_endian = _encoding == file_encoding::utf16be;
		// wchar_t is four bytes off Windows, so each UTF-16 unit is written as its own two bytes
		std::string units;

		const auto write_text = [&](const std::string_view s)
		{
			if (!utf16)
			{
				stream.write(s.data(), s.size());
				return;
			}

			units.clear();
			for (const auto ch : platform::utf8_to_utf16(s))
			{
				// NOLINTNEXTLINE(bugprone-signed-char-misuse): a wchar_t holds one UTF-16 unit, 0 to 0xFFFF, anywhere
				const auto unit = static_cast<uint16_t>(ch);
				units += static_cast<char>(big_endian ? unit >> 8 : unit & 0xFF);
				units += static_cast<char>(big_endian ? unit & 0xFF : unit >> 8);
			}
			stream.write(units.data(), static_cast<std::streamsize>(units.size()));
		};

		if (_has_bom)
		{
			if (_encoding == file_encoding::utf16)
			{
				static constexpr uint8_t bom[2] = {0xFF, 0xFE};
				stream.write(reinterpret_cast<const char*>(bom), 2);
			}
			else if (_encoding == file_encoding::utf16be)
			{
				static constexpr uint8_t bom[2] = {0xFE, 0xFF};
				stream.write(reinterpret_cast<const char*>(bom), 2);
			}
			else
			{
				static constexpr uint8_t utf8_bom[3] = {0xEF, 0xBB, 0xBF};
				stream.write(reinterpret_cast<const char*>(utf8_bom), 3);
			}
		}

		for (const auto& line : _lines)
		{
			if (!first) write_text(eol);
			line.render(line_text);
			write_text(line_text);
			first = false;
		}

		stream.close();

		if (stream.fail())
		{
			platform::delete_file(tempPath);
			platform::show_error(std::format("Could not write {}", path.str()));
			return false;
		}

		const auto replaced = platform::replace_file(path, tempPath);
		success = replaced.success();

		if (success && bClearModifiedFlag)
		{
			_modified = false;
			_saved_undo_pos = _undo_pos;
			_disk_modified_time = platform::file_attributes(path).modified;
		}

		if (!success)
		{
			// The failed atomic replace leaves the original intact; report the failure instead of clearing edits.
			platform::delete_file(tempPath);
			platform::show_error(std::format("Could not save {}: {}", path.str(), replaced.error_message));
		}
	}
	else platform::show_error(std::format("Could not stage {}", path.str()));

	return success;
}

namespace
{
	// A token of JSON, or of JSON with comments and trailing commas as VS Code's settings files hold it
	struct json_token
	{
		enum class kind
		{
			open,
			close,
			colon,
			comma,
			string,
			literal,
			line_comment,
			block_comment
		};

		kind type = kind::literal;
		std::string_view text;
		bool own_line = false; // a line break comes before it
	};

	bool is_json_space(const char c)
	{
		return c == ' ' || c == '\t' || c == '\r' || c == '\n';
	}

	std::optional<json_token::kind> structural_kind(const char c)
	{
		switch (c)
		{
		case '{':
		case '[': return json_token::kind::open;
		case '}':
		case ']': return json_token::kind::close;
		case ':': return json_token::kind::colon;
		case ',': return json_token::kind::comma;
		default: return std::nullopt;
		}
	}

	bool is_json_delimiter(const char c)
	{
		return is_json_space(c) || structural_kind(c).has_value() || c == '"' || c == '/';
	}

	// true, false, null or a number as JSON writes one
	bool is_json_literal(const std::string_view s)
	{
		if (s == "true" || s == "false" || s == "null") return true;
		size_t i = 0;
		const auto digits = [&]
		{
			const auto from = i;
			while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
			return i > from;
		};
		if (i < s.size() && s[i] == '-') ++i;
		if (i < s.size() && s[i] == '0') ++i;
		else if (!digits()) return false;
		if (i < s.size() && s[i] == '.')
		{
			++i;
			if (!digits()) return false;
		}
		if (i < s.size() && (s[i] == 'e' || s[i] == 'E'))
		{
			++i;
			if (i < s.size() && (s[i] == '+' || s[i] == '-')) ++i;
			if (!digits()) return false;
		}
		return i == s.size();
	}

	// Empty where a string or a block comment never ends
	std::vector<json_token> tokenize_json(const std::string_view text)
	{
		using kind = json_token::kind;
		std::vector<json_token> tokens;
		auto own_line = false;
		size_t i = 0;
		while (i < text.size())
		{
			const auto c = text[i];
			if (is_json_space(c))
			{
				own_line |= c == '\n';
				++i;
				continue;
			}

			const auto start = i;
			auto type = kind::literal;
			if (c == '"')
			{
				type = kind::string;
				for (++i; i < text.size() && text[i] != '"'; ++i)
				{
					if (text[i] == '\n') return {};
					if (text[i] == '\\' && ++i < text.size() && text[i] == '\n') return {};
				}
				if (i >= text.size()) return {};
				++i;
			}
			else if (text.substr(i).starts_with("//"))
			{
				type = kind::line_comment;
				i = std::min(text.find('\n', i), text.size());
			}
			else if (text.substr(i).starts_with("/*"))
			{
				type = kind::block_comment;
				const auto end = text.find("*/", i + 2);
				if (end == std::string_view::npos) return {};
				i = end + 2;
			}
			else if (const auto structural = structural_kind(c))
			{
				type = *structural;
				++i;
			}
			else
			{
				++i;
				while (i < text.size() && !is_json_delimiter(text[i])) ++i;
			}

			auto token = text.substr(start, i - start);
			while (type == kind::line_comment && is_json_space(token.back())) token.remove_suffix(1);
			tokens.push_back({type, token, own_line});
			own_line = false;
		}
		return tokens;
	}

	// Whether the tokens hold one JSON value, comments aside
	class json_checker
	{
	public:
		explicit json_checker(const std::vector<json_token>& tokens) : _tokens(tokens) {}

		bool check() { return value(0) && !next(); }

	private:
		static constexpr int max_depth = 512;
		const std::vector<json_token>& _tokens;
		size_t _at = 0;

		const json_token* next()
		{
			while (_at < _tokens.size() && (_tokens[_at].type == json_token::kind::line_comment ||
			                                _tokens[_at].type == json_token::kind::block_comment))
				++_at;
			return _at < _tokens.size() ? &_tokens[_at] : nullptr;
		}

		bool value(const int depth)
		{
			const auto* t = next();
			if (!t || depth > max_depth) return false;
			++_at;
			switch (t->type)
			{
			case json_token::kind::string: return true;
			case json_token::kind::literal: return is_json_literal(t->text);
			case json_token::kind::open: return items(t->text == "{" ? '}' : ']', depth + 1);
			default: return false;
			}
		}

		// An object's members or an array's elements, through the bracket that closes them; a trailing comma is let be
		bool items(const char close, const int depth)
		{
			for (;;)
			{
				const auto* t = next();
				if (!t) return false;
				if (t->type == json_token::kind::close)
				{
					++_at;
					return t->text[0] == close;
				}
				if (close == '}')
				{
					if (t->type != json_token::kind::string) return false;
					++_at;
					t = next();
					if (!t || t->type != json_token::kind::colon) return false;
					++_at;
				}
				if (!value(depth)) return false;
				t = next();
				if (!t || (t->type != json_token::kind::comma && t->type != json_token::kind::close)) return false;
				if (t->type == json_token::kind::comma) ++_at;
			}
		}
	};

	// Each member and element on a line of its own, a tab deeper than the brackets around it, as JSON.stringify and
	// VS Code lay JSON out; an empty object or array stays {} or []. A comment stays at the end of its line or on a
	// line of its own.
	std::string print_json(const std::vector<json_token>& tokens)
	{
		using kind = json_token::kind;
		std::string out;
		auto depth = 0;
		auto break_pending = false;
		auto space_pending = false;

		const auto put = [&](const std::string_view text)
		{
			if (!out.empty() && break_pending)
			{
				out += '\n';
				out.append(static_cast<size_t>(depth), '\t');
			}
			else if (!out.empty() && space_pending) out += ' ';
			break_pending = space_pending = false;
			out += text;
		};

		for (size_t i = 0; i < tokens.size(); ++i)
		{
			const auto& t = tokens[i];
			switch (t.type)
			{
			case kind::open:
				put(t.text);
				if (i + 1 < tokens.size() && tokens[i + 1].type == kind::close) out += tokens[++i].text;
				else
				{
					++depth;
					break_pending = true;
				}
				break;
			case kind::close:
				--depth;
				break_pending = true;
				put(t.text);
				break;
			case kind::comma:
				put(t.text);
				break_pending = true;
				break;
			case kind::colon:
				put(t.text);
				space_pending = true;
				break;
			case kind::line_comment:
			case kind::block_comment:
				if (!t.own_line && !out.empty())
				{
					out += ' ';
					out += t.text;
				}
				else
				{
					break_pending = true;
					put(t.text);
				}
				if (t.type == kind::line_comment) break_pending = true;
				else space_pending = true;
				break;
			default: put(t.text); break;
			}
		}
		out += '\n';
		return out;
	}
}

bool document::is_json() const
{
	const auto text = str();
	const auto tokens = tokenize_json(text);
	return !tokens.empty() && json_checker(tokens).check();
}

bool document::reformat_json()
{
	const auto text = str();
	const auto tokens = tokenize_json(text);
	if (tokens.empty() || !json_checker(tokens).check()) return false;

	const auto result = print_json(tokens);
	if (result != text)
	{
		undo_group ug(*this);
		select(replace_text(ug, all(), result));
	}
	return true;
}
void document::sort_remove_duplicates()
{
	std::vector<std::string> lines;
	lines.reserve(_lines.size());

	std::string line_text;
	for (const auto& line : _lines)
	{
		line.render(line_text);
		lines.emplace_back(line_text);
	}

	// The empty line after a final newline is where the file ends, not a line to sort to the top
	const auto ends_with_newline = lines.size() > 1 && lines.back().empty();
	if (ends_with_newline) lines.pop_back();

	std::ranges::sort(lines);
	const auto [first, last] = std::ranges::unique(lines);
	lines.erase(first, last);

	if (ends_with_newline) lines.emplace_back();

	undo_group ug(*this);
	select(replace_text(ug, all(), combine(lines, "\n")));
}

void document::drop_lines(const int first, const int count)
{
	const auto line_count = static_cast<int>(_lines.size());
	const auto from = std::clamp(first, 0, line_count);
	const auto n = std::clamp(count, 0, line_count - from);

	// The buffer always holds one line, so it can never be emptied
	if (n == 0 || n == line_count) return;

	_lines.erase(_lines.begin() + from, _lines.begin() + from + n);

	const auto shift = [&](text_location& at)
	{
		if (at.y >= from + n) at.y -= n;
		else if (at.y >= from) at = {0, from};
	};

	shift(_anchor_loc);
	shift(_cursor_loc);
	shift(_selection.start);
	shift(_selection.end);
	_max_line_len = -1;
	clamp_locations();
}

void document::apply_loaded_data(const core::file_path& path, loaded_file_data data)
{
	if (data.disk_modified_time != 0)
	{
		// The caret and selection stay where they were, on lines the text still has: reading a file again that changed
		// on disk keeps the place in it, as an editor does
		const auto anchor = _anchor_loc;
		const auto cursor = _cursor_loc;

		std::swap(_lines, data.lines);
		_bytes = std::move(data.buffer);

		if (_lines.empty()) append_line("");

		_is_truncated = data.truncated;
		_read_only = data.encoding == file_encoding::binary || data.truncated;
		_spell_check = should_spell_check_path(path);
		_encoding = data.encoding;
		_has_bom = data.has_bom;
		_line_ending = data.endings;
		_modified = false;
		// The steps undo and redo replay were taken in the text replaced
		_undo.clear();
		_undo_pos = 0;
		_saved_undo_pos = 0;
		_path = path;
		_disk_modified_time = data.disk_modified_time;

		reset();
		const auto clamp = [this](text_location at)
		{
			at.y = std::clamp(at.y, 0, static_cast<int>(_lines.size()) - 1);
			const auto text = _lines[at.y].view();
			at.x = std::clamp(at.x, 0, static_cast<int>(text.size()));
			if (at.x < static_cast<int>(text.size()) && core::is_utf8_continuation(text[at.x]))
				at.x = core::utf8_prev(text, at.x);
			return at;
		};
		_anchor_loc = clamp(anchor);
		_cursor_loc = clamp(cursor);
		_selection = text_selection(_anchor_loc, _cursor_loc);
		_events.invalidate(invalid::doc | invalid::app_title);
	}
}

bool is_binary_extension(const core::file_path& path)
{
	// is binary
	// clang-format off
	static const std::unordered_set<std::string_view, core::ihash, core::ieq> binary_extensions = {
		".exe", ".dll", ".obj", ".lib", ".pdb", ".ilk", ".pch",
		".o", ".a", ".so",
		".png", ".jpg", ".jpeg", ".gif", ".bmp", ".ico",
		".zip", ".7z", ".rar", ".tar", ".gz",
		".pdf", ".doc", ".docx", ".xls", ".xlsx",
		".mp3", ".mp4", ".avi", ".mov", ".wav",
		".ttf", ".otf", ".woff", ".woff2",
		".bin", ".dat", ".db", ".sqlite",
		".res", ".recipe",
	};
	// clang-format on
	return binary_extensions.contains(path.extension());
}

bool is_binary_data(const std::span<const uint8_t> buf)
{
	const auto readLen = buf.size();

	if (readLen == 0) return false;

	// Check for BOM signatures indicating a text encoding
	if (readLen >= 2)
	{
		if (buf[0] == 0xFF && buf[1] == 0xFE) return false; // UTF-16 LE (or UTF-32 LE)
		if (buf[0] == 0xFE && buf[1] == 0xFF) return false; // UTF-16 BE
	}
	if (readLen >= 3 && buf[0] == 0xEF && buf[1] == 0xBB && buf[2] == 0xBF) return false; // UTF-8 BOM

	// Check for UTF-16 without BOM (alternating null byte pattern)
	if (readLen >= 4)
	{
		if (buf[0] != 0 && buf[1] == 0 && buf[2] != 0 && buf[3] == 0) return false; // UTF-16 LE
		if (buf[0] == 0 && buf[1] != 0 && buf[2] == 0 && buf[3] != 0) return false; // UTF-16 BE
	}

	for (uint32_t i = 0; i < readLen; i++)
	{
		const auto c = buf[i];
		if (c == 0) return true;
		if (c < 8 && c != 7) return true;
	}

	return false;
}
