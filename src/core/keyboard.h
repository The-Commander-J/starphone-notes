// The notebook's own on-screen keyboard (for the controller): German layout with upper and lower case, umlauts,
// digits and punctuation. Five rows of twelve units; the selection moves with the D-pad.
#pragma once

#include <string>
#include <vector>

namespace Notes
{
	struct Key
	{
		enum Kind { kChar, kBackspace, kEnter, kShift, kLayer, kLeft, kRight, kSpace, kDone };
		Kind        kind = kChar;
		std::string text;  // kChar: what it types; else its label
		int         span = 1;
	};

	class Keyboard
	{
	public:
		enum Layer { kLower, kUpper, kSymbols };

		const std::vector<std::vector<Key>>& Rows() const;
		int  Row() const { return m_row; }
		int  Col() const { return m_col; }
		int  CurrentLayer() const { return m_layer; }
		bool ShiftOnce() const { return m_once; }

		// moves the selection; false for a key it does not use
		void Move(int a_dRow, int a_dCol);
		void Select(int a_row, int a_col);
		const Key& Selected() const;

		// after a character was typed: a one-time shift goes back to lower case
		void Typed();
		void ToggleShift();  // lower -> upper (one character) -> upper (stays) -> lower
		void ToggleLayer();  // letters <-> symbols
		void Reset();

	private:
		int  m_row = 1, m_col = 0, m_layer = kLower;
		bool m_once = false;
	};
}
