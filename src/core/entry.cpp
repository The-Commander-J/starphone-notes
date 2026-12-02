#include "core/entry.h"

#include "core/util.h"

#include <nlohmann/json.hpp>

#include <cmath>
#include <cstdio>

namespace Notes
{
	namespace
	{
		const char* const kMonthsDe[12] = { "Januar", "Februar", "März", "April", "Mai", "Juni", "Juli", "August", "September", "Oktober",
			"November", "Dezember" };
		const char* const kMonthsEn[12] = { "January", "February", "March", "April", "May", "June", "July", "August", "September", "October",
			"November", "December" };

		std::string Upper(const std::string& a)
		{
			std::string out;
			for (std::size_t i = 0; i < a.size(); ++i) {
				const unsigned char c = static_cast<unsigned char>(a[i]);
				if (c >= 'a' && c <= 'z') {
					out += char(c - 32);
				} else if (c == 0xC3 && i + 1 < a.size()) {
					// ä ö ü (C3 A4 / B6 / BC) -> Ä Ö Ü (C3 84 / 96 / 9C)
					const unsigned char n = static_cast<unsigned char>(a[i + 1]);
					out += char(c);
					out += char(n == 0xA4 || n == 0xB6 || n == 0xBC ? n - 0x20 : n);
					++i;
				} else {
					out += char(c);
				}
			}
			return out;
		}
	}

	GameDate GameDate::FromGameHours(double a_hours)
	{
		GameDate g;
		if (!(a_hours > 0)) return g;
		const double  whole = std::floor(a_hours);
		const int64_t h = int64_t(whole);
		g.min = int((a_hours - whole) * 60.0) % 60;
		g.h = int(h % 24);
		const int64_t days = h / 24;
		g.d = int(days % 31);
		const int64_t months = days / 31;
		g.m0 = int(months % 12);
		g.y = int(months / 12);
		if (g.y < 1000) g.y += 2000;  // as the phone shows it (Stats::GeoWith)
		return g;
	}

	std::string FormatTime(const GameDate& a_d)
	{
		char buf[16];
		std::snprintf(buf, sizeof(buf), "%02d:%02d", a_d.h % 24, a_d.min % 60);
		return buf;
	}

	std::string FormatDate(const GameDate& a_d, bool a_german, bool a_withTime)
	{
		if (!a_d.Valid()) return a_german ? "unbekannt" : "unknown";
		const int m = ((a_d.m0 % 12) + 12) % 12;
		char      buf[96];
		if (a_german) std::snprintf(buf, sizeof(buf), "%d. %s %d", a_d.d, kMonthsDe[m], a_d.y);
		else std::snprintf(buf, sizeof(buf), "%s %d, %d", kMonthsEn[m], a_d.d, a_d.y);
		std::string s = buf;
		if (a_withTime) s += ", " + FormatTime(a_d);
		return s;
	}

	std::string FormatDay(const GameDate& a_d, bool a_german) { return Upper(FormatDate(a_d, a_german, false)); }

	std::string CategoryName(int a_cat, bool a_german)
	{
		static const char* const de[kCategoryCount] = { "Notiz", "Mission", "Handel", "Ort", "Crew", "To-do" };
		static const char* const en[kCategoryCount] = { "Note", "Mission", "Trade", "Place", "Crew", "To-do" };
		const int c = a_cat >= 0 && a_cat < kCategoryCount ? a_cat : 0;
		return a_german ? de[c] : en[c];
	}

	std::string Entry::Save() const
	{
		nlohmann::json j = { { "id", id }, { "title", title }, { "text", text }, { "cat", cat }, { "pin", pinned },
			{ "date", { date.y, date.m0, date.d, date.h, date.min } }, { "edited", edited } };
		if (!source.empty()) j["src"] = source;
		if (!key.empty()) j["key"] = key;
		if (!system.empty()) j["system"] = system;
		if (!planet.empty()) j["planet"] = planet;
		if (!place.empty()) j["place"] = place;
		if (level > 0) j["level"] = level;
		if (credits >= 0) j["credits"] = credits;
		if (gps) j["gps"] = { lat, lon };
		return j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
	}

	bool Entry::Load(const std::string& a)
	{
		const auto j = nlohmann::json::parse(a, nullptr, false);
		if (!j.is_object() || !j.contains("id")) return false;
		try {
			id = j.value("id", int64_t(0));
			title = j.value("title", std::string());
			text = j.value("text", std::string());
			cat = j.value("cat", 0);
			if (cat < 0 || cat >= kCategoryCount) cat = kNote;
			pinned = j.value("pin", false);
			source = j.value("src", std::string());
			key = j.value("key", std::string());
			if (const auto it = j.find("date"); it != j.end() && it->is_array() && it->size() >= 5) {
				date.y = (*it)[0].get<int>();
				date.m0 = (*it)[1].get<int>();
				date.d = (*it)[2].get<int>();
				date.h = (*it)[3].get<int>();
				date.min = (*it)[4].get<int>();
			}
			system = j.value("system", std::string());
			planet = j.value("planet", std::string());
			place = j.value("place", std::string());
			level = j.value("level", 0);
			credits = j.value("credits", int64_t(-1));
			if (const auto it = j.find("gps"); it != j.end() && it->is_array() && it->size() == 2) {
				gps = true;
				lat = (*it)[0].get<double>();
				lon = (*it)[1].get<double>();
			}
			edited = j.value("edited", int64_t(0));
		} catch (...) {
			return false;
		}
		return id > 0;
	}

	std::string PlaceLine(const Entry& a_e)
	{
		std::string s = a_e.place;
		if (!a_e.planet.empty() && a_e.planet != a_e.place) s += (s.empty() ? "" : ", ") + a_e.planet;
		if (s.empty()) s = a_e.system;
		return s;
	}

	std::string Fold(const std::string& a_utf8)
	{
		std::string out;
		out.reserve(a_utf8.size());
		for (std::size_t i = 0; i < a_utf8.size(); ++i) {
			const unsigned char c = static_cast<unsigned char>(a_utf8[i]);
			if (c >= 'A' && c <= 'Z') {
				out += char(c + 32);
			} else if (c == 0xC3 && i + 1 < a_utf8.size()) {
				const unsigned char n = static_cast<unsigned char>(a_utf8[i + 1]);
				// Ä Ö Ü -> ä ö ü
				out += char(c);
				out += char(n == 0x84 || n == 0x96 || n == 0x9C ? n + 0x20 : n);
				++i;
			} else {
				out += char(c);
			}
		}
		return out;
	}

	bool Matches(const Entry& a_e, const std::string& a_query)
	{
		const std::string q = Fold(Trim(a_query));
		if (q.empty()) return true;
		return Fold(a_e.title).find(q) != std::string::npos || Fold(a_e.text).find(q) != std::string::npos ||
		       Fold(PlaceLine(a_e)).find(q) != std::string::npos;
	}
}
