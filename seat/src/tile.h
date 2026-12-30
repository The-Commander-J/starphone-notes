#pragma once
// The phone's list of apps, for taking one out and putting it back. No game headers, also built by test/pose_test.cpp.

#include <algorithm>

namespace Tile
{
	// a std::vector of pointers as it lies in memory
	struct List
	{
		void** begin;
		void** end;
		void** cap;

		bool Has(const void* a_app) const { return std::find(begin, end, a_app) != end; }
	};

	// What was done to put the app in: another one may have had to give up its place.
	struct Place
	{
		void* gone = nullptr;
	};

	// At the end, so that no other app's number changes. The list cannot grow from here; when it is full, the app takes
	// the place of a_standIn until it is taken out again.
	inline bool Put(List& a_list, void* a_app, void* a_standIn, Place& a_place)
	{
		a_place = {};
		if (a_list.Has(a_app)) return true;
		if (a_list.end < a_list.cap) {
			*a_list.end = a_app;  // before it counts: the list may be read by another thread
			++a_list.end;
			return true;
		}
		auto** at = a_standIn ? std::find(a_list.begin, a_list.end, a_standIn) : a_list.end;
		if (at == a_list.end) return false;
		a_place.gone = a_standIn;
		*at = a_app;
		return true;
	}

	inline void Take(List& a_list, void* a_app, Place& a_place)
	{
		auto** at = std::find(a_list.begin, a_list.end, a_app);
		if (at == a_list.end) return;
		if (a_place.gone) {
			*at = a_place.gone;
			a_place = {};
			return;
		}
		std::copy(at + 1, a_list.end, at);
		// The entry behind the end keeps a valid app: the phone may still draw the number it had, while it closes.
		--a_list.end;
		*a_list.end = a_app;
	}
}
