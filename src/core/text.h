// Editing UTF-8 text with a cursor (a byte offset that always sits on a code point boundary), and wrapping it into
// lines that remember where they are in the text, so the cursor can be drawn and moved up and down.
#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace Notes
{
	class Canvas;

	std::size_t PrevCp(const std::string& a_s, std::size_t a_pos);  // start of the code point before a_pos
	std::size_t NextCp(const std::string& a_s, std::size_t a_pos);  // end of the code point at a_pos

	// one wrapped line: bytes [start, end) of the text; the space or '\n' after it is not part of it
	struct Line
	{
		std::size_t start = 0, end = 0;
	};

	// word-wrapped lines of a text with '\n' paragraphs (an empty text has one empty line)
	std::vector<Line> WrapLines(const Canvas& a_measure, const std::string& a_text, float a_px, int a_maxW);

	// the line the cursor is on
	int LineOf(const std::vector<Line>& a_lines, std::size_t a_cursor);

	struct Field
	{
		std::string text;
		std::size_t cursor = 0;
		std::size_t maxBytes = 16000;
		bool        multiline = true;

		void Set(std::string a_text);  // cursor to the end
		bool Insert(const std::string& a_utf8);  // false if it does not fit (or is a newline in a one-line field)
		void Backspace();
		void Delete();
		void Left();
		void Right();
		void WordLeft();
		void WordRight();
		// home / end of the wrapped line; up / down keep the x position
		void Home(const std::vector<Line>& a_lines);
		void End(const std::vector<Line>& a_lines);
		void Up(const Canvas& a_measure, const std::vector<Line>& a_lines, float a_px);
		void Down(const Canvas& a_measure, const std::vector<Line>& a_lines, float a_px);
	};
}
