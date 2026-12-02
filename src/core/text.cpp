#include "core/text.h"

#include "core/canvas.h"

#include <algorithm>
#include <cmath>

namespace Notes
{
	namespace
	{
		bool Cont(char c) { return (static_cast<unsigned char>(c) & 0xC0) == 0x80; }

		// x of the cursor within its line
		float XAt(const Canvas& a_measure, const std::string& a_text, const Line& a_line, std::size_t a_pos, float a_px)
		{
			const auto pos = a_measure.Positions(a_text.substr(a_line.start, a_line.end - a_line.start), a_px);
			return pos[std::min(a_pos, a_line.end) - a_line.start];
		}

		// the offset in a line closest to x
		std::size_t AtX(const Canvas& a_measure, const std::string& a_text, const Line& a_line, float a_x, float a_px)
		{
			const std::string part = a_text.substr(a_line.start, a_line.end - a_line.start);
			const auto        pos = a_measure.Positions(part, a_px);
			std::size_t       best = 0;
			float             bestD = 1e30f;
			for (std::size_t i = 0; i <= part.size(); i = (i < part.size() ? NextCp(part, i) : part.size() + 1)) {
				const float d = std::fabs(pos[i] - a_x);
				if (d < bestD) bestD = d, best = i;
				if (i == part.size()) break;
			}
			return a_line.start + best;
		}
	}

	std::size_t PrevCp(const std::string& s, std::size_t pos)
	{
		if (pos == 0) return 0;
		pos = std::min(pos, s.size()) - 1;
		while (pos > 0 && Cont(s[pos])) --pos;
		return pos;
	}

	std::size_t NextCp(const std::string& s, std::size_t pos)
	{
		if (pos >= s.size()) return s.size();
		++pos;
		while (pos < s.size() && Cont(s[pos])) ++pos;
		return pos;
	}

	std::vector<Line> WrapLines(const Canvas& a_measure, const std::string& a_text, float a_px, int a_maxW)
	{
		std::vector<Line> out;
		const float       maxW = float(std::max(10, a_maxW));
		std::size_t       ps = 0;
		while (true) {
			std::size_t pe = a_text.find('\n', ps);
			if (pe == std::string::npos) pe = a_text.size();
			if (pe == ps) {
				out.push_back({ ps, ps });
			} else {
				const std::string para = a_text.substr(ps, pe - ps);
				const auto        pos = a_measure.Positions(para, a_px);
				std::size_t       ls = 0;  // line start in para
				while (ls < para.size()) {
					// furthest end that fits
					std::size_t i = ls, lastSpace = std::string::npos, fit = ls;
					while (i < para.size()) {
						const std::size_t n = NextCp(para, i);
						if (pos[n] - pos[ls] > maxW && i > ls) break;
						if (para[i] == ' ') lastSpace = i;
						fit = n;
						i = n;
					}
					if (i >= para.size()) {
						out.push_back({ ps + ls, ps + para.size() });
						break;
					}
					// break at the last space in the line (the space is dropped), else inside the word
					std::size_t end = fit, next = fit;
					if (lastSpace != std::string::npos && lastSpace > ls) {
						end = lastSpace;
						next = lastSpace + 1;
					}
					out.push_back({ ps + ls, ps + end });
					ls = next;
					if (ls >= para.size()) {
						// the text ends with the space we broke at: an empty line for the cursor after it
						out.push_back({ ps + para.size(), ps + para.size() });
					}
				}
			}
			if (pe >= a_text.size()) break;
			ps = pe + 1;
		}
		if (out.empty()) out.push_back({ 0, 0 });
		return out;
	}

	int LineOf(const std::vector<Line>& a_lines, std::size_t a_cursor)
	{
		int at = 0;
		for (int i = 0; i < int(a_lines.size()); ++i) {
			if (a_lines[std::size_t(i)].start <= a_cursor) at = i;
			else break;
		}
		return at;
	}

	void Field::Set(std::string a_text)
	{
		text = std::move(a_text);
		if (text.size() > maxBytes) text.resize(PrevCp(text, maxBytes + 1));
		cursor = text.size();
	}

	bool Field::Insert(const std::string& a)
	{
		if (a.empty()) return false;
		if (!multiline && a.find('\n') != std::string::npos) return false;
		if (text.size() + a.size() > maxBytes) return false;
		cursor = std::min(cursor, text.size());
		text.insert(cursor, a);
		cursor += a.size();
		return true;
	}

	void Field::Backspace()
	{
		if (cursor == 0) return;
		const std::size_t p = PrevCp(text, cursor);
		text.erase(p, cursor - p);
		cursor = p;
	}

	void Field::Delete()
	{
		if (cursor >= text.size()) return;
		text.erase(cursor, NextCp(text, cursor) - cursor);
	}

	void Field::Left() { cursor = PrevCp(text, cursor); }
	void Field::Right() { cursor = NextCp(text, cursor); }

	void Field::WordLeft()
	{
		while (cursor > 0 && (text[PrevCp(text, cursor)] == ' ' || text[PrevCp(text, cursor)] == '\n')) cursor = PrevCp(text, cursor);
		while (cursor > 0 && text[PrevCp(text, cursor)] != ' ' && text[PrevCp(text, cursor)] != '\n') cursor = PrevCp(text, cursor);
	}

	void Field::WordRight()
	{
		while (cursor < text.size() && text[cursor] != ' ' && text[cursor] != '\n') cursor = NextCp(text, cursor);
		while (cursor < text.size() && (text[cursor] == ' ' || text[cursor] == '\n')) cursor = NextCp(text, cursor);
	}

	void Field::Home(const std::vector<Line>& a_lines)
	{
		if (a_lines.empty()) return;
		cursor = a_lines[std::size_t(LineOf(a_lines, cursor))].start;
	}

	void Field::End(const std::vector<Line>& a_lines)
	{
		if (a_lines.empty()) return;
		cursor = a_lines[std::size_t(LineOf(a_lines, cursor))].end;
	}

	void Field::Up(const Canvas& a_measure, const std::vector<Line>& a_lines, float a_px)
	{
		const int l = LineOf(a_lines, cursor);
		if (l <= 0) {
			cursor = 0;
			return;
		}
		const float x = XAt(a_measure, text, a_lines[std::size_t(l)], cursor, a_px);
		cursor = AtX(a_measure, text, a_lines[std::size_t(l - 1)], x, a_px);
	}

	void Field::Down(const Canvas& a_measure, const std::vector<Line>& a_lines, float a_px)
	{
		const int l = LineOf(a_lines, cursor);
		if (l + 1 >= int(a_lines.size())) {
			cursor = text.size();
			return;
		}
		const float x = XAt(a_measure, text, a_lines[std::size_t(l)], cursor, a_px);
		cursor = AtX(a_measure, text, a_lines[std::size_t(l + 1)], x, a_px);
	}
}
