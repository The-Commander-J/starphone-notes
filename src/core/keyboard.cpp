#include "core/keyboard.h"

#include <algorithm>

namespace Notes
{
	namespace
	{
		using Rows = std::vector<std::vector<Key>>;

		std::vector<Key> Chars(std::initializer_list<const char*> a_chars)
		{
			std::vector<Key> out;
			for (const char* c : a_chars) out.push_back({ Key::kChar, c, 1 });
			return out;
		}

		Rows Make(int a_layer)
		{
			Rows r;
			const Key bs{ Key::kBackspace, "\xE2\x8C\xAB", 1 };     // ⌫
			const Key enter{ Key::kEnter, "\xE2\x86\xB5", 1 };      // ↵
			const Key shift{ Key::kShift, "\xE2\x87\xA7", 1 };      // ⇧
			if (a_layer == Keyboard::kSymbols) {
				r.push_back(Chars({ "!", "\"", "\xC2\xA7", "$", "%", "&", "/", "(", ")", "=", "?" }));
				r.push_back(Chars({ "@", "\xE2\x82\xAC", "#", "'", "*", "+", "~", "<", ">", "[", "]", "|" }));
				r.push_back(Chars({ "\xC2\xB0", "^", "`", "\xC2\xB4", "\\", ";", ":", "_", "{", "}", "\xC2\xB2" }));
				r.push_back(Chars({ "\xE2\x80\x93", "\xE2\x80\xA6", "\xE2\x80\x9E", "\xE2\x80\x9C", "\xC2\xBB", "\xC2\xAB", "\xC2\xB7", "\xC2\xB3", ",", ".", "-" }));
			} else {
				const bool up = a_layer == Keyboard::kUpper;
				r.push_back(Chars({ "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", up ? "?" : "\xC3\x9F" }));
				r.push_back(up ? Chars({ "Q", "W", "E", "R", "T", "Z", "U", "I", "O", "P", "\xC3\x9C", "*" })
				               : Chars({ "q", "w", "e", "r", "t", "z", "u", "i", "o", "p", "\xC3\xBC", "+" }));
				r.push_back(up ? Chars({ "A", "S", "D", "F", "G", "H", "J", "K", "L", "\xC3\x96", "\xC3\x84" })
				               : Chars({ "a", "s", "d", "f", "g", "h", "j", "k", "l", "\xC3\xB6", "\xC3\xA4" }));
				r.push_back(up ? Chars({ "Y", "X", "C", "V", "B", "N", "M", ";", ":", "_", "!" })
				               : Chars({ "y", "x", "c", "v", "b", "n", "m", ",", ".", "-", "?" }));
			}
			r[0].push_back(bs);
			r[2].push_back(enter);
			r[3].insert(r[3].begin(), shift);
			r.push_back({ { Key::kLayer, a_layer == Keyboard::kSymbols ? "ABC" : "?123", 2 }, { Key::kLeft, "\xE2\x86\x90", 1 },
				{ Key::kSpace, "", 5 }, { Key::kRight, "\xE2\x86\x92", 1 }, { Key::kChar, a_layer == Keyboard::kSymbols ? "!" : "!", 1 },
				{ Key::kDone, "", 2 } });
			return r;
		}

		int UnitOf(const std::vector<Key>& a_row, int a_col)
		{
			int u = 0;
			for (int i = 0; i < a_col && i < int(a_row.size()); ++i) u += a_row[std::size_t(i)].span;
			return u;
		}

		int ColAt(const std::vector<Key>& a_row, int a_unit)
		{
			int u = 0;
			for (int i = 0; i < int(a_row.size()); ++i) {
				u += a_row[std::size_t(i)].span;
				if (a_unit < u) return i;
			}
			return int(a_row.size()) - 1;
		}
	}

	const std::vector<std::vector<Key>>& Keyboard::Rows() const
	{
		static const Notes::Rows lower = Make(kLower), upper = Make(kUpper), symbols = Make(kSymbols);
		return m_layer == kUpper ? upper : m_layer == kSymbols ? symbols : lower;
	}

	void Keyboard::Move(int a_dRow, int a_dCol)
	{
		const auto& rows = Rows();
		if (a_dCol != 0) {
			const int n = int(rows[std::size_t(m_row)].size());
			m_col = ((m_col + a_dCol) % n + n) % n;
		}
		if (a_dRow != 0) {
			const int unit = UnitOf(rows[std::size_t(m_row)], m_col);
			const int n = int(rows.size());
			m_row = ((m_row + a_dRow) % n + n) % n;
			m_col = ColAt(rows[std::size_t(m_row)], unit);
		}
	}

	void Keyboard::Select(int a_row, int a_col)
	{
		const auto& rows = Rows();
		m_row = std::clamp(a_row, 0, int(rows.size()) - 1);
		m_col = std::clamp(a_col, 0, int(rows[std::size_t(m_row)].size()) - 1);
	}

	const Key& Keyboard::Selected() const
	{
		const auto& rows = Rows();
		const auto& row = rows[std::size_t(std::clamp(m_row, 0, int(rows.size()) - 1))];
		return row[std::size_t(std::clamp(m_col, 0, int(row.size()) - 1))];
	}

	void Keyboard::Typed()
	{
		if (m_layer == kUpper && m_once) {
			m_layer = kLower;
			m_once = false;
		}
	}

	void Keyboard::ToggleShift()
	{
		if (m_layer == kSymbols) {
			m_layer = kLower;
			m_once = false;
		} else if (m_layer == kLower) {
			m_layer = kUpper;
			m_once = true;
		} else if (m_once) {
			m_once = false;  // caps lock
		} else {
			m_layer = kLower;
		}
	}

	void Keyboard::ToggleLayer()
	{
		m_layer = m_layer == kSymbols ? kLower : kSymbols;
		m_once = false;
	}

	void Keyboard::Reset()
	{
		m_row = 1, m_col = 0, m_layer = kLower;
		m_once = false;
	}
}
