// Tests for the notebook core: entries, text editing, the keyboard and the app driven through a fake phone.
//
//   NotesTest <scratch folder> [font file]
//
// Pictures of every view are written to the scratch folder (notes_*.png). Exit code 0 = all passed.

#include "core/app.h"
#include "core/util.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#if __has_include(<stb_image_write.h>)
#	include <stb_image_write.h>
#else
#	include <stb/stb_image_write.h>
#endif

#include <cstdio>
#include <deque>
#include <filesystem>
#include <map>
#include <string>

using namespace Notes;

namespace
{
	int g_failed = 0, g_checks = 0;

#define CHECK(cond)                                                       \
	do {                                                                  \
		++g_checks;                                                       \
		if (!(cond)) {                                                    \
			++g_failed;                                                   \
			std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		}                                                                 \
	} while (0)

	std::filesystem::path g_scratch;

	struct FakeHost : Host
	{
		std::string                        page, widget, dialogTag, lastSound;
		std::map<std::string, std::string> store[2];
		std::map<std::string, std::string> query = { { "name", "Kris" }, { "system", "Volii" }, { "planet", "Volii Alpha" }, { "place", "Neon" },
			{ "level", "24" }, { "credits", "182400" }, { "gps", "1" }, { "lat", "33.1" }, { "lon", "-12.8" } };
		bool                               character = true;
		GameDate                           now{ 2330, 6, 14, 21, 40 };
		std::map<std::string, bool>        topics;
		std::map<std::string, uint32_t>    timers;
		std::deque<Typed>                  typed;
		uint32_t                           pad = 0;
		bool                               capture = false, phoneKeysOff = true;
		int                                w = 1332, h = 737;
		Image                              screen;
		int                                images = 0;

		void SetPage(const std::string& a_json) override { page = a_json; }
		void SetImage(const std::string& a_name, const Image* a_image) override
		{
			if (a_name == "screen" && a_image) screen = *a_image, ++images;
		}
		bool StoreGet(int s, const std::string& k, std::string& v) override
		{
			if (s == kCharacter && !character) return false;
			const auto it = store[s].find(k);
			if (it == store[s].end()) return false;
			v = it->second;
			return true;
		}
		bool StoreSet(int s, const std::string& k, const std::string* v) override
		{
			if (s == kCharacter && !character) return false;
			if (v) store[s][k] = *v;
			else store[s].erase(k);
			return true;
		}
		bool Query(const std::string& k, std::string& v) override
		{
			const auto it = query.find(k);
			if (it == query.end()) return false;
			v = it->second;
			return true;
		}
		bool GameNow(GameDate& d) override
		{
			if (!character) return false;
			d = now;
			return true;
		}
		void Subscribe(const std::string& t, bool on) override { topics[t] = on; }
		void SetTimer(const std::string& t, uint32_t ms, bool) override { timers[t] = ms; }
		void SetWidget(const std::string& t) override { widget = t; }
		void Dialog(const std::string& tag, const std::string&, const std::string&, const std::string&, const std::string&) override { dialogTag = tag; }
		void Sound(const std::string& s) override { lastSound = s; }
		bool PreferGerman() override { return true; }
		int64_t Now() override { return 1700000000; }
		void Post(Job j) override
		{
			if (auto then = j()) then();
		}
		void Log(const std::string& t) override { std::printf("  log: %s\n", t.c_str()); }
		void PressBack() override { ++backs; }
		int  backs = 0;
		void CanvasSize(int& a_w, int& a_h) override { a_w = w, a_h = h; }
		bool Capture(bool on) override
		{
			capture = on;
			return phoneKeysOff;
		}
		std::vector<Typed> TakeTyped() override
		{
			std::vector<Typed> out(typed.begin(), typed.end());
			typed.clear();
			return out;
		}
		uint32_t PadButtons() override { return pad; }

		// typing helpers: what the plugin's keyboard reader would queue
		void Type(const std::string& a_utf8)
		{
			for (std::size_t i = 0; i < a_utf8.size();) {
				std::size_t n = i + 1;
				while (n < a_utf8.size() && (static_cast<unsigned char>(a_utf8[n]) & 0xC0) == 0x80) ++n;
				Typed t;
				t.text = a_utf8.substr(i, n - i);
				if (t.text == "\n") t.kind = Typed::kEnter, t.text.clear();
				typed.push_back(t);
				i = n;
			}
		}
		void Special(Typed::Kind k, bool ctrl = false)
		{
			Typed t;
			t.kind = k;
			t.ctrl = ctrl;
			typed.push_back(t);
		}
	};

	int Key(App& a, int k) { return a.OnEvent({ kKeyEvent, "", k, 0, "" }); }
	// selects one of the list's buttons (0 new, 1 quick note, 2 search, 3 settings) and presses it
	void Button(App& a, int n)
	{
		for (int i = 0; i < 100 && a.ListSelection() >= 0; ++i) Key(a, kUp);
		Key(a, kUp);  // tabs -> buttons
		for (int i = 0; i < 8 && a.ListBar() > 4 + n; ++i) Key(a, kLeft);
		for (int i = 0; i < 8 && a.ListBar() < 4 + n; ++i) Key(a, kRight);
		Key(a, kEnter);
	}
	void Tick(App& a) { a.OnEvent({ kTimer, "tick", 0, 0, "" }); }

	void Save(const FakeHost& h, const char* a_name)
	{
		const auto path = Utf8(g_scratch / a_name);
		stbi_write_png(path.c_str(), h.screen.w, h.screen.h, 4, h.screen.rgba.data(), h.screen.w * 4);
	}

	void TestEntry()
	{
		Entry e;
		e.id = 7;
		e.title = "Höhle mit Uran";
		e.text = "Eingang hinter dem Wasserfall\nVorsicht \"Nest\"";
		e.cat = kPlace;
		e.date = { 2330, 6, 14, 21, 40 };
		e.place = "Neon";
		e.planet = "Volii Alpha";
		e.gps = true;
		e.lat = 33.1;
		Entry b;
		CHECK(b.Load(e.Save()));
		CHECK(b.title == e.title && b.text == e.text && b.cat == kPlace && b.date.Stamp() == e.date.Stamp() && b.gps && b.lat == 33.1);
		CHECK(FormatDate(e.date, true) == "14. Juli 2330, 21:40");
		CHECK(FormatDate(e.date, false) == "July 14, 2330, 21:40");
		CHECK(FormatDay(e.date, true) == "14. JULI 2330");
		CHECK(PlaceLine(e) == "Neon, Volii Alpha");
		CHECK(Matches(e, "HÖHLE") && Matches(e, "wasser") && Matches(e, "neon") && !Matches(e, "Akila"));
		const GameDate g = GameDate::FromGameHours(((330.0 * 12 + 6) * 31 + 14) * 24 + 21.5);
		CHECK(g.y == 2330 && g.m0 == 6 && g.d == 14 && g.h == 21 && g.min == 30);
		CHECK(!b.Load("{}") && !b.Load("kaputt"));
	}

	void TestText()
	{
		Field f;
		f.Set("Grüße");
		CHECK(f.cursor == f.text.size());
		f.Backspace();
		CHECK(f.text == "Grüß");
		f.Left();
		f.Left();
		CHECK(f.cursor == 2);  // before "ü"
		f.Insert("ö");
		CHECK(f.text == "Größß" || f.text == "Gröüß");
		CHECK(f.text == "Gröüß");
		f.Delete();
		CHECK(f.text == "Größ");
		Field one;
		one.multiline = false;
		CHECK(!one.Insert("a\nb"));
		one.maxBytes = 3;
		CHECK(one.Insert("abc") && !one.Insert("d"));

		const Canvas measure(1, 1);
		const std::string t = "Ein recht langer Satz, der umbrechen muss, weil er nicht in eine Zeile passt.\n\nNeuer Absatz";
		const auto        lines = WrapLines(measure, t, 20.0f, 200);
		CHECK(lines.size() >= 4);
		bool covered = true;
		for (const auto& l : lines) covered = covered && l.end <= t.size() && l.start <= l.end;
		CHECK(covered);
		CHECK(LineOf(lines, t.size()) == int(lines.size()) - 1);
		CHECK(t.substr(lines.back().start, lines.back().end - lines.back().start) == "Neuer Absatz");
		Field g;
		g.Set(t);
		g.cursor = 0;
		g.Down(measure, lines, 20.0f);
		CHECK(LineOf(lines, g.cursor) == 1);
		g.Up(measure, lines, 20.0f);
		CHECK(LineOf(lines, g.cursor) == 0);
		g.cursor = 0;
		g.WordRight();
		CHECK(g.cursor == 4);  // after "Ein "
	}

	void TestKeyboard()
	{
		Keyboard k;
		for (int layer = 0; layer < 3; ++layer) {
			int units[5] = {};
			const auto& rows = k.Rows();
			for (int r = 0; r < 5; ++r)
				for (const auto& key : rows[std::size_t(r)]) units[r] += key.span;
			CHECK(rows.size() == 5 && units[0] == 12 && units[1] == 12 && units[2] == 12 && units[3] == 12 && units[4] == 12);
			k.ToggleLayer();
			if (layer == 0) k.ToggleLayer(), k.ToggleShift();  // lower -> upper -> symbols
		}
		k.Reset();
		CHECK(k.Selected().text == "q");
		k.Move(0, -1);
		CHECK(k.Selected().text == "+");
		k.Move(1, 0);
		CHECK(k.Selected().kind == Key::kEnter);
		k.Move(1, 0);
		k.Move(1, 0);
		CHECK(k.Selected().kind == Key::kDone);
		k.ToggleShift();
		CHECK(k.CurrentLayer() == Keyboard::kUpper);
		k.Typed();
		CHECK(k.CurrentLayer() == Keyboard::kLower);
	}

	void TestApp()
	{
		FakeHost h;
		App      app(h);
		app.Start();
		CHECK(h.topics["quest_update"] && h.topics["location_change"] && !h.topics["photo_taken"]);

		// no character: a message, and the app leaves on Back
		h.character = false;
		app.OnEvent({ kOpen, "", 0, 0, "" });
		CHECK(app.CurrentView() == App::View::kNoCharacter);
		Save(h, "notes_nochar.png");
		CHECK(Key(app, kBack) == 0);
		app.OnEvent({ kClose, "", 0, 0, "" });
		h.character = true;

		// an empty list
		app.OnEvent({ kOpen, "", 0, 0, "" });
		CHECK(app.CurrentView() == App::View::kList);
		CHECK(h.page.find("mem:screen") != std::string::npos);
		CHECK(h.screen.w == 1332 && h.screen.h == 737);
		Save(h, "notes_empty.png");

		// automatic entries
		h.now = { 2330, 6, 13, 8, 57 };
		app.OnEvent({ kTopic, "location_change", 0, 0, R"({"location_id":"00012345","system":"Alpha Centauri","planet":"Jemison","place":"Akila City"})" });
		app.OnEvent({ kTopic, "location_change", 0, 0, R"({"location_id":"00012345","system":"Alpha Centauri","planet":"Jemison","place":"Akila City"})" });
		CHECK(app.Entries().size() == 1);
		h.now.h = 9, h.now.min = 30;
		app.OnEvent({ kTopic, "location_change", 0, 0, R"({"location_id":"00054321","system":"Alpha Centauri","planet":"Jemison","place":"The Lodge"})" });
		app.OnEvent({ kTopic, "level_up", 0, 0, R"({"level":24})" });  // level ups: the phone itself shows them
		app.OnEvent({ kTopic, "photo_taken", 0, 0, R"({"source":"camera"})" });  // off by default
		CHECK(app.Entries().size() == 2);
		h.now = { 2330, 6, 14, 19, 5 };
		app.OnEvent({ kTopic, "quest_update", 0, 0, R"({"kind":"new","quest":"Hoch hinaus","goal":"Sprich mit Ularu Chen"})" });
		h.now.min = 30;
		app.OnEvent({ kTopic, "quest_update", 0, 0, R"({"kind":"update","quest":"Hoch hinaus","goal":"Geh zum Ryujin Tower"})" });
		CHECK(app.Entries().size() == 3);
		CHECK(app.Entries()[0].title == "Mission begonnen: Hoch hinaus" && app.Entries()[0].text == "Sprich mit Ularu Chen\nGeh zum Ryujin Tower");
		CHECK(app.Entries()[0].place == "Neon" && app.Entries()[0].level == 24);

		// a new entry typed on the PC keyboard
		h.now = { 2330, 6, 14, 21, 40 };
		CHECK(app.ListSelection() == -1 && app.ListBar() == 0);  // opened empty: on the tabs
		CHECK(Key(app, kDown) == 1 && app.ListSelection() == 0);  // into the list
		CHECK(Key(app, kUp) == 1 && app.ListSelection() == -1 && app.ListBar() == 0);  // back to the tabs
		CHECK(Key(app, kUp) == 1 && app.ListBar() == 4);  // to the buttons: "+ New"
		CHECK(Key(app, kDown) == 1 && app.ListBar() == 0);  // back to the tabs
		CHECK(Key(app, kRight) == 1 && app.ListBar() == 1 && app.VisibleCount() == 0);  // notes: none yet
		CHECK(Key(app, kDown) == 1 && app.ListSelection() == -1);  // nothing to go into
		CHECK(Key(app, kLeft) == 1 && app.ListBar() == 0 && app.VisibleCount() == 3);
		Key(app, kUp);
		CHECK(Key(app, kLeft) == 1 && app.ListBar() == 0);  // from the first button back to the current tab
		Key(app, kUp);
		CHECK(app.ListBar() == 4);
		Key(app, kRight);
		Key(app, kRight);
		CHECK(app.ListBar() == 6);
		Save(h, "notes_list_bar.png");
		Key(app, kLeft);
		Key(app, kLeft);
		CHECK(Key(app, kEnter) == 1);
		CHECK(app.CurrentView() == App::View::kEdit && app.Typing() && !app.OnScreenKeyboard() && h.capture);
		CHECK(h.timers["tick"] > 0);
		h.Type("Händler in Neon hat Aldumit");
		h.Special(Typed::kRight);  // in the title: the category beside it
		h.Special(Typed::kRight);
		h.Special(Typed::kLeft);
		Tick(app);
		CHECK(app.EditCategory() == 1 && app.Typing() && app.EditTitle() == "Händler in Neon hat Aldumit");
		h.Special(Typed::kLeft, true);  // Ctrl+Left: the cursor
		h.Type("X");
		h.Special(Typed::kBackspace);
		Tick(app);
		CHECK(app.EditTitle() == "Händler in Neon hat Aldumit");
		h.Special(Typed::kLeft);
		Tick(app);
		CHECK(app.EditCategory() == 0);
		h.Special(Typed::kTab);  // -> text
		h.Type("Der Händler in Ebbside verkauft Aldumit für 260 Cr.\nMit genug Credits zurückkommen – 30 Stück!");
		Tick(app);
		CHECK(app.EditTitle() == "Händler in Neon hat Aldumit");
		CHECK(app.EditText() == "Der Händler in Ebbside verkauft Aldumit für 260 Cr.\nMit genug Credits zurückkommen – 30 Stück!");
		Save(h, "notes_edit_pc.png");
		// keys from the phone while typing are swallowed and do nothing
		CHECK(Key(app, kBack) == 1 && app.Typing());
		h.Special(Typed::kBackspace);
		Tick(app);
		CHECK(app.EditText().back() == 'k');
		h.Type("!");
		h.Special(Typed::kEnter, true);  // Ctrl+Enter: save
		Tick(app);
		CHECK(!app.Typing() && !h.capture && h.timers["tick"] == 0);
		CHECK(app.CurrentView() == App::View::kRead);
		CHECK(app.Entries().size() == 4 && app.Entries()[0].title == "Händler in Neon hat Aldumit" && !app.Entries()[0].Auto());
		CHECK(app.Entries()[0].gps && app.Entries()[0].credits == 182400);
		CHECK(h.widget == "Händler in Neon hat Aldumit");
		Save(h, "notes_read.png");
		const int64_t id = app.ReadId();

		// pin it: the actions are active right away
		Key(app, kDown);
		Key(app, kEnter);
		CHECK(app.Entries()[0].pinned);
		Save(h, "notes_read_actions.png");
		Key(app, kBack);
		CHECK(app.CurrentView() == App::View::kList);
		Save(h, "notes_list.png");

		// saved per character: a new app reads them back
		{
			App again(h);
			again.Start();
			again.OnEvent({ kOpen, "", 0, 0, "" });
			CHECK(again.Entries().size() == 4);
		}

		// filters
		Key(app, kRight);  // notes
		CHECK(app.VisibleCount() == 1);
		Key(app, kRight);  // auto log
		CHECK(app.VisibleCount() == 3);
		Key(app, kRight);  // pinned
		CHECK(app.VisibleCount() == 1);
		Key(app, kRight);  // all
		CHECK(app.VisibleCount() == 4);

		// search
		Button(app, 1);
		CHECK(app.Typing());
		h.Type("ryujin");
		Tick(app);
		CHECK(app.VisibleCount() == 1);
		Save(h, "notes_search.png");
		h.Special(Typed::kEscape);
		Tick(app);
		CHECK(!app.Typing() && app.VisibleCount() == 1);
		CHECK(Key(app, kBack) == 1 && app.VisibleCount() == 4);  // Back clears the search
		CHECK(Key(app, kBack) == 0);  // then leaves

		// a new entry with the controller: the on-screen keyboard, the title first
		h.pad = kPadA;
		Button(app, 0);
		h.pad = 0;
		CHECK(app.CurrentView() == App::View::kEdit && app.Typing() && app.OnScreenKeyboard());
		Tick(app);
		// RB / LB: the category while writing
		h.pad = kPadRB;
		Tick(app);
		h.pad = 0;
		Tick(app);
		h.pad = kPadRB;
		Tick(app);
		h.pad = 0;
		Tick(app);
		CHECK(app.EditCategory() == 2 && app.Typing());
		h.pad = kPadLB;
		Tick(app);
		h.pad = 0;
		Tick(app);
		CHECK(app.EditCategory() == 1);
		// type "Hi": shift, h, i
		h.pad = kPadY;
		Tick(app);
		h.pad = 0;
		Tick(app);
		// the selection starts on "q"; "h" is row 2 col 5
		Key(app, kDown);
		for (int i = 0; i < 5; ++i) Key(app, kRight);
		Key(app, kEnter);
		Key(app, kUp);
		for (int i = 0; i < 2; ++i) Key(app, kRight);  // row 1: "i" is col 7
		Key(app, kEnter);
		CHECK(app.EditTitle() == "Hi");
		Save(h, "notes_edit_osk.png");
		h.pad = kPadX;
		Tick(app);
		h.pad = 0;
		Tick(app);
		CHECK(app.EditTitle() == "H");
		Key(app, kBack);  // B: done typing
		CHECK(!app.Typing() && app.CurrentView() == App::View::kEdit);
		Save(h, "notes_edit_nav.png");
		Key(app, kBack);  // changed: asks
		CHECK(h.dialogTag == "leave");
		app.OnEvent({ kDialog, "leave", 0, 1, "" });  // discard
		CHECK(app.CurrentView() == App::View::kList && app.Entries().size() == 4);

		// put away while writing: a draft that comes back
		Button(app, 0);
		h.Type("Entwurf");
		Tick(app);
		app.OnEvent({ kClose, "", 0, 0, "" });
		CHECK(!h.capture && h.store[kCharacter].count("draft"));
		{
			App again(h);
			again.Start();
			again.OnEvent({ kOpen, "", 0, 0, "" });
			CHECK(again.CurrentView() == App::View::kEdit && again.EditTitle() == "Entwurf");
		}
		app.OnEvent({ kOpen, "", 0, 0, "" });
		CHECK(app.CurrentView() == App::View::kEdit);
		Key(app, kDown);
		Key(app, kDown);
		Key(app, kDown);  // save
		Key(app, kEnter);
		CHECK(app.Entries().size() == 5 && !h.store[kCharacter].count("draft"));
		Key(app, kBack);

		// an older save: entries after its date are grey, or hidden
		h.now = { 2330, 6, 14, 10, 0 };
		app.OnEvent({ kOpen, "", 0, 0, "" });
		Save(h, "notes_future.png");
		app.OnEvent({ kOpen, "settings", 0, 0, "" });
		CHECK(app.CurrentView() == App::View::kSettings);
		for (int i = 0; i < 6; ++i) Key(app, kDown);
		Key(app, kRight);
		CHECK(app.CurrentSettings().hideFuture);
		Save(h, "notes_settings.png");
		Key(app, kBack);
		CHECK(app.VisibleCount() == 2);

		// English
		Button(app, 2);
		CHECK(app.CurrentView() == App::View::kSettings);
		for (int i = 0; i < 8; ++i) Key(app, kUp);  // eight rows: once around
		Key(app, kRight);  // auto -> German
		Key(app, kRight);  // -> English
		CHECK(app.CurrentSettings().language == 2);
		Key(app, kBack);
		h.now = { 2330, 6, 15, 10, 0 };
		app.OnEvent({ kOpen, "", 0, 0, "" });
		Save(h, "notes_list_en.png");

		// delete
		app.OnEvent({ kOpen, "", 0, 0, "" });
		for (int i = 0; i < 3 && app.ListSelection() < 0; ++i) Key(app, kDown);  // buttons -> tabs -> list
		Key(app, kDown);
		Key(app, kEnter);
		CHECK(app.CurrentView() == App::View::kRead);
		const int64_t del = app.ReadId();
		Key(app, kUp);  // delete (wraps)
		Key(app, kEnter);
		CHECK(h.dialogTag == "delete");
		app.OnEvent({ kDialog, "delete", 0, 0, "" });
		CHECK(app.Entries().size() == 4);
		bool gone = true;
		for (const auto& e : app.Entries()) gone = gone && e.id != del;
		CHECK(gone && !h.store[kCharacter].count("e" + std::to_string(del)));
		// short texts: Left / Right go to the next entry
		CHECK(app.CurrentView() == App::View::kList);
		Key(app, kEnter);
		{
			const int64_t first = app.ReadId();
			Key(app, kRight);
			CHECK(app.CurrentView() == App::View::kRead && app.ReadId() != first);
			Key(app, kLeft);
			CHECK(app.ReadId() == first);
			Key(app, kBack);
		}
		(void)id;

		// the auto log switched off: its entries and tabs are put away
		{
			int notes = 0;
			for (const auto& e : app.Entries()) notes += e.Auto() ? 0 : 1;
			app.OnEvent({ kOpen, "settings", 0, 0, "" });
			Key(app, kDown);  // still on the language row from before
			Key(app, kDown);
			Key(app, kRight);  // the third row: auto log
			CHECK(!app.CurrentSettings().autoLog);
			Save(h, "notes_settings_noauto.png");
			Key(app, kBack);
			CHECK(app.VisibleCount() == notes);
			for (int i = 0; i < 20 && app.ListSelection() >= 0; ++i) Key(app, kUp);
			CHECK(app.ListBar() == 0);  // "notes", the first tab now
			Key(app, kRight);           // pinned
			Key(app, kRight);           // the buttons
			CHECK(app.ListBar() == 4);
			Key(app, kDown);
			Key(app, kDown);
			Save(h, "notes_list_noauto.png");
			const size_t before = app.Entries().size();
			app.OnEvent({ kTopic, "location_change", 0, 0, R"({"location_id":"00099999","system":"Sol","planet":"Mars","place":"Cydonia"})" });
			CHECK(app.Entries().size() == before);
			app.OnEvent({ kOpen, "settings", 0, 0, "" });
			Key(app, kRight);  // still on the auto log row
			CHECK(app.CurrentSettings().autoLog);
			Key(app, kBack);
		}

		// upright screen
		h.w = 756, h.h = 1230;
		app.OnEvent({ kOpen, "", 0, 0, "" });
		CHECK(h.screen.w == 756);
		Save(h, "notes_list_upright.png");
	}

	// the phone's cursor over a target, and a click there; false: it is not on the page
	bool Point(App& a, int a_target, bool a_click)
	{
		Event e;
		if (!a.Targets().Middle(a_target, e.x, e.y)) return false;
		e.type = kPointer;
		a.OnEvent(e);
		if (!a_click) return true;
		if (!a.Targets().Middle(a_target, e.x, e.y)) return false;
		e.type = kKeyEvent;
		e.key = kEnter;
		e.mouse = e.click = true;
		a.OnEvent(e);
		return true;
	}

	void TestMouse()
	{
		using PM = PhoneMouse::Targets;
		FakeHost h;
		App      app(h);
		app.Start();
		app.OnEvent({ kOpen, "", 0, 0, "" });
		app.OnEvent({ kMouse, "", 0, 1, "" });
		const auto write = [&](const char* a_title) {
			CHECK(Point(app, kTargetBar, true) && app.CurrentView() == App::View::kEdit && app.Typing());
			h.Type(a_title);
			app.OnEvent({ kTimer, "tick", 0, 0, "" });
		};
		write("Eins");
		CHECK(Point(app, kTargetField + 2, false) && app.Typing());
		CHECK(Point(app, kTargetCat + 3, true) && app.EditCategory() == 3 && app.Typing());
		CHECK(Point(app, kTargetField + 2, true) && app.Typing());
		h.Type("Ein Text");
		app.OnEvent({ kTimer, "tick", 0, 0, "" });
		CHECK(app.EditTitle() == "Eins" && app.EditText() == "Ein Text");
		Save(h, "mouse_1_edit.png");
		CHECK(Point(app, PM::kEscape, true) && !app.Typing());
		CHECK(Point(app, kTargetField + 3, true) && app.CurrentView() == App::View::kRead);
		CHECK(Point(app, kTargetAction + 1, true) && app.Entries()[0].pinned);
		CHECK(Point(app, PM::kBack, true) && h.backs == 1);
		Key(app, kBack);
		write("Zwei");
		CHECK(Point(app, PM::kEnter, true) && app.Typing());  // on to the text
		CHECK(Point(app, PM::kEscape, true) && Point(app, kTargetField + 3, true));
		Key(app, kBack);
		CHECK(app.CurrentView() == App::View::kList && app.VisibleCount() == 2);
		CHECK(Point(app, kTargetEntry + 1, false) && app.ListSelection() == 1 && Point(app, kTargetEntry, false) && app.ListSelection() == 0);
		Save(h, "mouse_2_list.png");
		CHECK(Point(app, kTargetTab + 3, false) && app.VisibleCount() == 2 && app.ListSelection() == 0);
		CHECK(Point(app, kTargetTab + 3, true) && app.VisibleCount() == 1);
		CHECK(Point(app, PM::kLeft, true) && app.VisibleCount() == 0 && Point(app, kTargetTab, true) && app.VisibleCount() == 2);
		CHECK(Point(app, kTargetBar + 1, true) && app.Typing());
		h.Type("Eins");
		app.OnEvent({ kTimer, "tick", 0, 0, "" });
		CHECK(app.VisibleCount() == 1 && Point(app, kTargetEntry, true) && !app.Typing() && app.CurrentView() == App::View::kRead);
		// the right button ends the writing
		CHECK(Point(app, kTargetAction, true) && app.Typing());
		Event back{ kKeyEvent, "", kBack, 0, "" };
		back.mouse = true;
		app.OnEvent(back);
		CHECK(!app.Typing() && app.CurrentView() == App::View::kEdit);
		// the keyboard on the screen
		h.pad = 1;
		CHECK(Point(app, kTargetField, true) && app.OnScreenKeyboard());
		h.pad = 0;
		CHECK(Point(app, kTargetKey + 101, true) && app.EditTitle() == "Einsw" && Point(app, kTargetCat + 1, true) && app.EditCategory() == 1);
		Save(h, "mouse_3_keys.png");
		app.OnEvent(back);
		CHECK(Point(app, kTargetField + 4, true) && app.CurrentView() == App::View::kRead);
		app.OnEvent({ kOpen, "settings", 0, 0, "" });
		CHECK(Point(app, kTargetMore + 1, true) && app.CurrentSettings().osk == 1 && Point(app, kTargetLess + 1, true) && app.CurrentSettings().osk == 0);
		CHECK(Point(app, kTargetSetting + 2, true) && !app.CurrentSettings().autoLog);
		Save(h, "mouse_4_settings.png");
	}
}

int main(int argc, char** argv)
{
	if (argc < 2) {
		std::printf("NotesTest <scratch folder> [font file]\n");
		return 2;
	}
	g_scratch = std::filesystem::path(argv[1]);
	std::filesystem::create_directories(g_scratch);
	if (argc > 2) SetFontSearch({ argv[2] });
	TestEntry();
	TestText();
	TestKeyboard();
	TestApp();
	TestMouse();
	std::printf("%d of %d checks failed\n", g_failed, g_checks);
	return g_failed ? 1 : 0;
}
