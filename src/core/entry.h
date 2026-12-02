// The notebook's entries: what one entry holds, how it is saved (JSON, one value per entry in the phone's store) and
// the game date it was written on.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace Notes
{
	// a moment of the game's calendar (RE::Calendar: year, month 0..11, day 1..31, hour and minute)
	struct GameDate
	{
		int y = 0, m0 = 0, d = 0, h = 0, min = 0;

		bool Valid() const { return y > 0; }
		// minutes on the game's calendar with 31 days a month: only for ordering and comparing
		int64_t Stamp() const { return ((int64_t(y) * 12 + m0) * 31 + d) * 1440 + int64_t(h) * 60 + min; }
		// game hours as the phone's Query "game_hours" gives them ((year * 12 + month) * 31 + day) * 24 + hour
		static GameDate FromGameHours(double a_hours);
	};

	// "14. Juli 2330, 21:40" / "July 14, 2330, 21:40"; a_withTime false: without the time
	std::string FormatDate(const GameDate& a_d, bool a_german, bool a_withTime = true);
	// "21:40"
	std::string FormatTime(const GameDate& a_d);
	// "14. JULI 2330" / "JULY 14, 2330" (the list's day headings)
	std::string FormatDay(const GameDate& a_d, bool a_german);

	// categories of an entry; the colours and letters of their badges
	enum Category { kNote = 0, kMission, kTrade, kPlace, kCrew, kTodo, kCategoryCount };
	std::string CategoryName(int a_cat, bool a_german);

	// what wrote an automatic entry ("" for one the player wrote)
	inline constexpr const char* kAutoMission = "mission";
	inline constexpr const char* kAutoPlace = "place";
	inline constexpr const char* kAutoLevel = "level";
	inline constexpr const char* kAutoPhoto = "photo";

	struct Entry
	{
		int64_t     id = 0;
		std::string title, text;  // UTF-8; paragraphs in text are separated by '\n'
		int         cat = kNote;
		bool        pinned = false;
		std::string source;  // "" written by the player, else kAuto*
		std::string key;     // automatic entries: what they are about (the mission's name), to update instead of repeat

		// where and when it was written (from the game at that moment)
		GameDate    date;
		std::string system, planet, place;
		int         level = 0;
		int64_t     credits = -1;
		bool        gps = false;
		double      lat = 0, lon = 0;
		int64_t     edited = 0;  // real time of the last change, seconds since 1970

		bool Auto() const { return !source.empty(); }

		std::string Save() const;               // JSON
		bool        Load(const std::string& a);  // false if it is not an entry
	};

	// "Neon, Volii Alpha" (place and planet, without repeats)
	std::string PlaceLine(const Entry& a_e);

	// case-insensitive search in title and text (ASCII and German umlauts folded)
	bool Matches(const Entry& a_e, const std::string& a_query);
	std::string Fold(const std::string& a_utf8);
}
