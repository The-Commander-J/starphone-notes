#include "core/app.h"

#include "core/util.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace Notes
{
	namespace
	{
		constexpr int kBarNew = 4, kBarSearch = 5, kBarSettings = 6, kBarCount = 7;  // 0..3: the tabs
		constexpr int kFieldTitle = 0, kFieldText = 2, kFieldSave = 3, kFieldDiscard = 4, kFieldSearch = 9;

		std::string FirstLine(const std::string& a_text, std::size_t a_max)
		{
			std::string l = Trim(a_text.substr(0, a_text.find('\n')));
			return Shorten(l, a_max);
		}

		std::string Credits(int64_t a_c)
		{
			std::string s = std::to_string(a_c), out;
			for (std::size_t i = 0; i < s.size(); ++i) {
				if (i > 0 && (s.size() - i) % 3 == 0) out += '.';
				out += s[i];
			}
			return out + " Cr";
		}
	}

	// ---- settings ----

	std::string Settings::Save() const
	{
		nlohmann::json j = { { "language", language }, { "osk", osk }, { "mission", autoMission }, { "place", autoPlace }, 
			{ "photo", autoPhoto }, { "autoLog", autoLog }, { "hideFuture", hideFuture }, { "widget", widget } };
		return j.dump();
	}

	void Settings::Load(const std::string& a_text)
	{
		const auto j = nlohmann::json::parse(a_text, nullptr, false);
		if (!j.is_object()) return;
		try {
			language = std::clamp(j.value("language", 0), 0, 2);
			osk = std::clamp(j.value("osk", 0), 0, 2);
			autoMission = j.value("mission", true);
			autoPlace = j.value("place", true);
			autoPhoto = j.value("photo", false);
			autoLog = j.value("autoLog", true);
			hideFuture = j.value("hideFuture", false);
			widget = j.value("widget", true);
		} catch (...) {
		}
	}

	// ---- app ----

	App::App(Host& a_host) :
		m_host(a_host)
	{
		m_title.multiline = false;
		m_title.maxBytes = 200;
		m_text.maxBytes = 16000;
		m_search.multiline = false;
		m_search.maxBytes = 80;
	}

	bool App::German() const { return m_settings.language == 1 || (m_settings.language == 0 && m_host.PreferGerman()); }

	void App::Start()
	{
		std::string s;
		if (m_host.StoreGet(kGlobal, "settings", s)) m_settings.Load(s);
		Subscribe();
	}

	void App::Subscribe()
	{
		const bool on = m_settings.autoLog;
		m_host.Subscribe("quest_update", on && m_settings.autoMission);
		m_host.Subscribe("location_change", on && m_settings.autoPlace);
		m_host.Subscribe("photo_taken", on && m_settings.autoPhoto);
	}

	// ---- entries in the phone's store (per character): "index" = ids, "e<id>" = one entry as JSON ----

	bool App::Load(bool a_force)
	{
		std::string index;
		if (!m_host.StoreGet(kCharacter, "index", index)) {
			// no character loaded, or one without entries yet: tell them apart by the store's answer for a write
			std::string name;
			m_host.Query("name", name);
			if (!m_host.StoreGet(kCharacter, "created", index)) {
				const std::string v = "1";
				if (!m_host.StoreSet(kCharacter, "created", &v)) {
					m_entries.clear();
					m_loaded = false;
					return false;
				}
			}
			index.clear();
		}
		std::string name;
		m_host.Query("name", name);
		if (!a_force && m_loaded && index == m_index && name == m_charName) return true;
		m_index = index;
		m_charName = name;
		m_entries.clear();
		m_nextId = 1;
		for (const auto& id : Split(index, ',')) {
			if (id.empty()) continue;
			std::string json;
			Entry       e;
			if (m_host.StoreGet(kCharacter, "e" + id, json) && e.Load(json)) {
				m_nextId = std::max(m_nextId, e.id + 1);
				m_entries.push_back(std::move(e));
			}
		}
		Sort();
		m_loaded = true;
		m_host.Log("notes: " + std::to_string(m_entries.size()) + " entries for '" + name + "'");
		return true;
	}

	void App::Sort()
	{
		std::stable_sort(m_entries.begin(), m_entries.end(), [](const Entry& a, const Entry& b) {
			if (a.date.Stamp() != b.date.Stamp()) return a.date.Stamp() > b.date.Stamp();
			return a.id > b.id;
		});
	}

	void App::SaveIndex()
	{
		std::vector<int64_t> ids;
		for (const auto& e : m_entries) ids.push_back(e.id);
		std::sort(ids.begin(), ids.end());
		std::string index;
		for (auto id : ids) index += (index.empty() ? "" : ",") + std::to_string(id);
		m_host.StoreSet(kCharacter, "index", &index);
		m_index = index;
	}

	Entry* App::Find(int64_t a_id)
	{
		for (auto& e : m_entries)
			if (e.id == a_id) return &e;
		return nullptr;
	}

	bool App::Put(Entry& a_e)
	{
		if (!m_loaded && !Load()) return false;
		a_e.edited = m_host.Now();
		if (a_e.id == 0) {
			if (int(m_entries.size()) >= kMaxEntries) {
				// full: the oldest automatic entry that is not pinned makes room
				for (auto it = m_entries.rbegin(); it != m_entries.rend(); ++it) {
					if (it->Auto() && !it->pinned) {
						Remove(it->id);
						break;
					}
				}
				if (int(m_entries.size()) >= kMaxEntries) return false;
			}
			a_e.id = m_nextId++;
			const std::string json = a_e.Save();
			if (!m_host.StoreSet(kCharacter, "e" + std::to_string(a_e.id), &json)) return false;
			m_entries.push_back(a_e);
			SaveIndex();
		} else {
			const std::string json = a_e.Save();
			if (!m_host.StoreSet(kCharacter, "e" + std::to_string(a_e.id), &json)) return false;
			if (Entry* old = Find(a_e.id)) *old = a_e;
			else {
				m_entries.push_back(a_e);
				SaveIndex();
			}
		}
		Sort();
		UpdateWidget();
		return true;
	}

	void App::Remove(int64_t a_id)
	{
		m_host.StoreSet(kCharacter, "e" + std::to_string(a_id), nullptr);
		std::erase_if(m_entries, [&](const Entry& e) { return e.id == a_id; });
		SaveIndex();
		UpdateWidget();
	}

	Entry App::NewEntry()
	{
		Entry e;
		m_host.GameNow(e.date);
		std::string v;
		if (m_host.Query("system", v) && v != "\xE2\x80\x94") e.system = v;
		if (m_host.Query("planet", v)) e.planet = v;
		if (m_host.Query("place", v)) e.place = v;
		if (e.place == e.planet && e.planet == e.system) e.place.clear();
		if (m_host.Query("level", v)) e.level = std::atoi(v.c_str());
		if (m_host.Query("credits", v) && !v.empty()) e.credits = std::atoll(v.c_str());
		if (m_host.Query("gps", v) && v == "1") {
			std::string lat, lon;
			if (m_host.Query("lat", lat) && m_host.Query("lon", lon) && !lat.empty() && !lon.empty()) {
				e.gps = true;
				e.lat = std::atof(lat.c_str());
				e.lon = std::atof(lon.c_str());
			}
		}
		return e;
	}

	bool App::Future(const Entry& a_e) const
	{
		GameDate now;
		if (!m_host.GameNow(now) || !now.Valid() || !a_e.date.Valid()) return false;
		return a_e.date.Stamp() > now.Stamp() + 60;
	}

	void App::UpdateWidget()
	{
		if (!m_settings.widget) {
			m_host.SetWidget("");
			return;
		}
		for (const auto& e : m_entries) {
			if (!e.Auto() && !Future(e)) {
				m_host.SetWidget(Shorten(e.title, 40));
				return;
			}
		}
		m_host.SetWidget("");
	}

	// ---- automatic entries ----

	void App::OnTopic(const std::string& a_topic, const std::string& a_json)
	{
		const auto j = nlohmann::json::parse(a_json, nullptr, false);
		if (!j.is_object()) return;
		if (!Load()) return;  // no character
		auto str = [&](const char* k) {
			const auto it = j.find(k);
			if (it == j.end()) return std::string();
			if (it->is_string()) return it->get<std::string>();
			if (it->is_number_integer()) return std::to_string(it->get<int64_t>());
			return std::string();
		};
		Entry e = NewEntry();
		if (!m_settings.autoLog) return;
		if (a_topic == "quest_update" && m_settings.autoMission) {
			const std::string kind = str("kind"), quest = Trim(str("quest")), goal = Trim(str("goal"));
			if (quest.empty()) return;
			e.source = kAutoMission;
			e.cat = kMission;
			e.key = quest;
			if (kind == "update") {
				// the same mission again within two game hours: one entry, the objectives as paragraphs
				for (auto& old : m_entries) {
					if (old.source == kAutoMission && old.key == quest && !Future(old) && e.date.Stamp() - old.date.Stamp() <= 120) {
						if (!goal.empty() && old.text.find(goal) == std::string::npos) {
							old.text += (old.text.empty() ? "" : "\n") + goal;
							Put(old);
							if (m_view == View::kList || m_view == View::kRead) Show();
						}
						return;
					}
					if (old.date.Stamp() < e.date.Stamp() - 120) break;
				}
			}
			const char* de = kind == "new" ? "Mission begonnen: " : kind == "done" ? "Mission abgeschlossen: " : kind == "failed" ? "Mission gescheitert: " : "Mission aktualisiert: ";
			const char* en = kind == "new" ? "Mission started: " : kind == "done" ? "Mission completed: " : kind == "failed" ? "Mission failed: " : "Mission updated: ";
			e.title = T(de, en) + quest;
			e.text = goal;
		} else if (a_topic == "location_change" && m_settings.autoPlace) {
			const std::string place = Trim(str("place")), planet = Trim(str("planet")), system = Trim(str("system"));
			const std::string where = !place.empty() ? place : planet;
			if (where.empty()) return;
			for (const auto& old : m_entries) {
				if (old.source == kAutoPlace && !Future(old)) {
					if (old.key == where) return;  // the last place we wrote down
					break;
				}
			}
			e.source = kAutoPlace;
			e.cat = kPlace;
			e.key = where;
			if (!place.empty()) e.place = place;
			if (!planet.empty()) e.planet = planet;
			if (!system.empty()) e.system = system;
			e.title = T("Angekommen: ", "Arrived: ") + where;
		} else if (a_topic == "photo_taken" && m_settings.autoPhoto) {
			e.source = kAutoPhoto;
			e.cat = kNote;
			e.title = T("Foto aufgenommen", "Photo taken");
		} else {
			return;
		}
		if (Put(e) && (m_view == View::kList || m_view == View::kRead)) {
			Rebuild();
			Show();
		}
	}

	// ---- events ----

	int App::OnEvent(const Event& ev)
	{
		switch (ev.type) {
		case kOpen:
			if (!Load()) {
				m_view = View::kNoCharacter;
				m_pageSet = false;
				Show();
				return 0;
			}
			if (ev.target == "settings") {
				m_settingsBack = View::kList;
				m_view = View::kSettings;
			} else if (m_view == View::kNoCharacter) {
				m_view = View::kList;
			}
			if (m_view != View::kEdit && LoadDraft()) m_view = View::kEdit;
			if (m_view == View::kRead && !Find(m_readId)) m_view = View::kList;
			m_pageSet = false;
			Rebuild();
			Show();
			return 0;
		case kClose:
			if (m_typing) StopTyping();
			if (m_view == View::kEdit) SaveDraft();
			m_searching = false;
			return 0;
		case kKeyEvent:
			if (ev.click) return Click(ev.x, ev.y);
			if (ev.mouse && ev.key == kBack && m_typing) {
				StopTyping();
				Show();
				return 1;
			}
			return PressKey(ev.key);
		case kPointer: {
			const int at = Targets().At(ev.x, ev.y);
			if (at == m_hover) return 0;
			m_hover = at;
			if (PointAt(at, false)) Show();
			return 0;
		}
		case kMouse:
			if (m_mouse != (ev.value == 1)) {
				m_mouse = ev.value == 1;
				if (m_pageSet) Show();
			}
			return 0;
		case kTimer:
			if (ev.target == "tick") OnTick();
			return 0;
		case kTopic: OnTopic(ev.target, ev.text); return 0;
		case kLanguage:
			Show();
			return 0;
		case kDialog:
			if (ev.target == "delete" && ev.value == 0) {
				Remove(m_readId);
				m_action = 0;
				Rebuild();
				Go(View::kList);
			} else if (ev.target == "leave") {
				if (ev.value == 0) SaveEdit();
				else if (ev.value == 1) {
					m_dirty = false;
					LeaveEdit();
				}
			}
			return 0;
		default: return 0;
		}
	}

	void App::OnGameLoad()
	{
		if (m_typing) StopTyping();
		m_loaded = false;  // another save: maybe another character
	}

	int App::PressKey(int a_key)
	{
		switch (m_view) {
		case View::kList: return ListKey(a_key);
		case View::kRead: return ReadKey(a_key);
		case View::kEdit: return EditKey(a_key);
		case View::kSettings: return SettingsKey(a_key);
		case View::kNoCharacter: return 0;
		}
		return 0;
	}

	// ---- mouse ----

	PhoneMouse::Targets App::Targets()
	{
		std::lock_guard lk(m_drawLock);
		return m_targets;
	}

	int App::Click(float a_x, float a_y)
	{
		using PM = PhoneMouse::Targets;
		const int at = Targets().At(a_x, a_y);
		if (at == PM::kNone || at == PM::kIdle) return 0;
		if (at >= PM::kEnter && m_typing && !m_osk) {
			// the prompts of the PC keyboard
			Typed t;
			t.kind = at == PM::kEnter ? Typed::kEnter : at == PM::kBack ? Typed::kBackspace : at == PM::kLeft ? Typed::kLeft : at == PM::kRight ? Typed::kRight : Typed::kEscape;
			OnTyped(t);
			Show();
			return 1;
		}
		if (at == PM::kBack) {
			m_host.PressBack();
			return 0;
		}
		if (at == PM::kLeft || at == PM::kRight) return PressKey(at == PM::kLeft ? kLeft : kRight);
		if (at == PM::kEscape) return 0;
		if (at == PM::kEnter || PointAt(at, true)) return PressKey(kEnter);
		Show();
		return 1;
	}

	// As in the phone's own apps: the cursor passing over a row or a button selects it, passing over a tab, a category or a
	// value does nothing. A click takes it at once. Writing goes on until something else is clicked.
	bool App::PointAt(int a_id, bool a_click)
	{
		const auto in = [&](int a_first, int a_n) { return a_id >= a_first && a_id < a_first + a_n; };
		if (m_typing && !a_click && !(m_osk && in(kTargetKey, 1000))) return false;
		switch (m_view) {
		case View::kList: {
			if (a_id == kTargetSearch) {
				if (a_click && !m_typing) StartTyping(kFieldSearch);
				return false;
			}
			const bool entry = a_id >= kTargetEntry && a_id < kTargetEntry + int(m_vis.size());
			if (!entry && !in(kTargetTab, int(Tabs().size())) && !in(kTargetBar, kBarCount - kBarNew)) return false;
			if (m_typing) StopTyping();
			if (entry) {
				m_sel = a_id - kTargetEntry;
				return true;
			}
			if (in(kTargetBar, kBarCount - kBarNew)) {
				m_sel = -1;
				m_bar = kBarNew + a_id - kTargetBar;
				return true;
			}
			if (!a_click) return false;
			m_tab = Tabs()[std::size_t(a_id - kTargetTab)];
			m_sel = 0;
			m_top = 0;
			Rebuild();
			if (m_vis.empty()) {
				m_sel = -1;
				m_bar = TabPos(m_tab);
			}
			return false;
		}
		case View::kRead:
			if (!in(kTargetAction, 3)) return false;
			m_action = a_id - kTargetAction;
			return true;
		case View::kEdit:
			if (in(kTargetKey, 1000)) {
				if (!m_typing || !m_osk) return false;
				m_kbd.Select((a_id - kTargetKey) / 100, (a_id - kTargetKey) % 100);
				return true;
			}
			if (in(kTargetCat, kCategoryCount) || a_id == kTargetCatLess || a_id == kTargetCatMore) {
				if (!a_click) return false;
				ChangeCategory(a_id == kTargetCatLess ? -1 : a_id == kTargetCatMore ? 1 : a_id - kTargetCat - m_edit.cat);
				return false;
			}
			if (!in(kTargetField, 5)) return false;
			if (m_typing) {
				const int field = a_id - kTargetField;
				if (field == m_typingField) return false;
				if (field == kFieldTitle || field == kFieldText) {
					StartTyping(field);
					return false;
				}
				StopTyping();
			}
			m_field = a_id - kTargetField;
			return true;
		case View::kSettings: {
			const auto rows = SettingRows();
			const int  n = int(rows.size());
			const bool less = in(kTargetLess, n), more = in(kTargetMore, n);
			if (!less && !more && !in(kTargetSetting, n)) return false;
			m_settingsSel = (a_id - kTargetSetting) % 100;
			if (!a_click || !less) return true;
			ChangeSetting(rows[std::size_t(m_settingsSel)], -1);
			return false;
		}
		case View::kNoCharacter: return false;
		}
		return false;
	}

	// ---- list ----

	void App::Rebuild()
	{
		int64_t selId = m_sel >= 0 && m_sel < int(m_vis.size()) ? m_entries[std::size_t(m_vis[std::size_t(m_sel)])].id : 0;
		m_vis.clear();
		const bool searching = !m_search.text.empty();
		{
			const auto tabs = Tabs();
			if (std::find(tabs.begin(), tabs.end(), m_tab) == tabs.end()) m_tab = tabs[0];
		}
		for (int i = 0; i < int(m_entries.size()); ++i) {
			const Entry& e = m_entries[std::size_t(i)];
			if (m_settings.hideFuture && Future(e)) continue;
			if (!m_settings.autoLog && e.Auto()) continue;  // the auto log switched off: its entries are put away
			if (searching) {
				if (!Matches(e, m_search.text)) continue;
			} else if ((m_tab == 1 && e.Auto()) || (m_tab == 2 && !e.Auto()) || (m_tab == 3 && !e.pinned)) {
				continue;
			}
			m_vis.push_back(i);
		}
		if (m_sel >= 0) {
			m_sel = m_vis.empty() ? -1 : 0;
			for (int k = 0; k < int(m_vis.size()); ++k)
				if (m_entries[std::size_t(m_vis[std::size_t(k)])].id == selId) m_sel = k;
			if (m_sel < 0) m_bar = searching ? kBarNew : TabPos(m_tab);
		}
		ScrollList();
	}

	void App::ScrollList()
	{
		// rows: a day heading before the first entry of each day
		int w = 0, h = 0;
		m_host.CanvasSize(w, h);
		const ListMetrics lm = ListLayout(w, h);
		std::vector<int> rowH, rowOf;  // height of each row; the row of each visible entry
		int64_t          day = -1;
		for (int k = 0; k < int(m_vis.size()); ++k) {
			const Entry&  e = m_entries[std::size_t(m_vis[std::size_t(k)])];
			const int64_t d = e.date.Stamp() / 1440;
			if (d != day) {
				rowH.push_back(lm.headH);
				day = d;
			}
			rowOf.push_back(int(rowH.size()));
			rowH.push_back(lm.rowH);
		}
		if (m_sel < 0 || rowOf.empty()) {
			if (m_sel < 0) return;
			m_top = 0;
			return;
		}
		const int r = rowOf[std::size_t(std::min(m_sel, int(rowOf.size()) - 1))];
		const int first = r > 0 && rowH[std::size_t(r - 1)] == lm.headH ? r - 1 : r;  // with its heading
		if (first < m_top) m_top = first;
		auto height = [&](int a, int b) {
			int s = 0;
			for (int i = a; i <= b; ++i) s += rowH[std::size_t(i)];
			return s;
		};
		while (m_top < r && height(m_top, r) > lm.areaH) ++m_top;
		m_top = std::clamp(m_top, 0, std::max(0, int(rowH.size()) - 1));
	}

	int App::ListKey(int a_key)
	{
		if (m_typing) {
			if (a_key == kBack && (m_osk || (m_host.PadButtons() & kPadB))) StopTyping(), Show();
			else if (m_osk) OnOskKey(a_key);
			return 1;
		}
		// the top bar (m_sel -1) has two rows: the four filter tabs (a tab filters at once), and above them the buttons.
		// Up: entries -> tabs -> buttons, Down back; Right from the last tab reaches the buttons, Left from the first
		// button returns to the current tab. While searching the tabs are hidden.
		const bool searching = !m_search.text.empty();
		const bool onButtons = m_sel < 0 && m_bar >= kBarNew;
		switch (a_key) {
		case kUp:
			if (m_sel > 0) --m_sel;
			else if (m_sel == 0) {
				m_sel = -1;
				m_bar = searching ? kBarNew : TabPos(m_tab);
			} else if (!onButtons) m_bar = kBarNew;
			else return 1;
			break;
		case kDown:
			if (onButtons && !searching) m_bar = TabPos(m_tab);
			else if (m_sel < 0) {
				if (m_vis.empty()) return 1;
				m_sel = 0;
			} else if (m_sel + 1 < int(m_vis.size())) {
				++m_sel;
			} else {
				return 1;
			}
			break;
		case kLeft:
		case kRight: {
			const int d = a_key == kLeft ? -1 : 1;
			if (onButtons) {
				if (d < 0 && m_bar == kBarNew) {
					if (searching) return 1;
					m_bar = TabPos(m_tab);
				} else if (d > 0 && m_bar + 1 == kBarCount) return 1;
				else m_bar += d;
			} else if (m_sel < 0) {
				const auto tabs = Tabs();
				if (d > 0 && m_bar + 1 >= int(tabs.size())) m_bar = kBarNew;
				else if (d < 0 && m_bar == 0) return 1;
				else {
					m_bar += d;
					m_tab = tabs[std::size_t(m_bar)];
					m_top = 0;
					Rebuild();
				}
			} else if (!searching) {
				const auto tabs = Tabs();
				const int  n = int(tabs.size());
				m_tab = tabs[std::size_t((TabPos(m_tab) + d + n) % n)];
				m_sel = 0;
				m_top = 0;
				Rebuild();
				if (m_vis.empty()) {
					m_sel = -1;
					m_bar = TabPos(m_tab);
				}
			}
			break;
		}
		case kEnter:
			if (m_sel >= 0 && m_sel < int(m_vis.size())) {
				OpenEntry(m_entries[std::size_t(m_vis[std::size_t(m_sel)])].id);
				return 1;
			}
			if (m_bar < kBarNew) {
				// on a tab: into its list
				if (m_vis.empty()) return 1;
				m_sel = 0;
				break;
			}
			if (m_bar == kBarNew) {
				StartEdit(NewEntry(), true, kFieldTitle);
				return 1;
			}
			if (m_bar == kBarSearch) {
				StartTyping(kFieldSearch);
				Show();
				return 1;
			}
			m_settingsBack = View::kList;
			m_settingsSel = 0;
			Go(View::kSettings);
			return 1;
		case kBack:
			if (!m_search.text.empty()) {
				m_search.Set("");
				Rebuild();
				break;
			}
			return 0;  // leaves the app
		default: return 0;
		}
		ScrollList();
		Show();
		return 1;
	}

	void App::OpenEntry(int64_t a_id)
	{
		m_readId = a_id;
		m_scroll = 0;
		m_action = 0;
		// the list keeps it selected
		for (int k = 0; k < int(m_vis.size()); ++k)
			if (m_entries[std::size_t(m_vis[std::size_t(k)])].id == a_id) m_sel = k;
		ScrollList();
		Go(View::kRead);
	}

	// ---- reading ----

	int App::ReadKey(int a_key)
	{
		Entry* e = Find(m_readId);
		if (!e) {
			Go(View::kList);
			return 1;
		}
		const int nActions = 3;
		if (m_action < 0) m_action = 0;
		// lines of the text and the lines that fit
		int w = 0, h = 0;
		m_host.CanvasSize(w, h);
		const ReadMetrics rm = ReadLayout(w, h);
		const Canvas      measure(1, 1);
		const int         nLines = int(WrapLines(measure, e->text, rm.px, rm.textW).size());
		const int         maxScroll = std::max(0, nLines - rm.lines);
		const int         page = std::max(1, rm.lines - 1);
		switch (a_key) {
		case kUp: m_action = (m_action + nActions - 1) % nActions; break;
		case kDown: m_action = (m_action + 1) % nActions; break;
		case kLeft:
		case kRight: {
			// a long text turns its pages first, then the previous / next entry
			if (a_key == kLeft && m_scroll > 0) {
				m_scroll = std::max(0, m_scroll - page);
				break;
			}
			if (a_key == kRight && m_scroll < maxScroll) {
				m_scroll = std::min(maxScroll, m_scroll + page);
				break;
			}
			int k = -1;
			for (int i = 0; i < int(m_vis.size()); ++i)
				if (m_entries[std::size_t(m_vis[std::size_t(i)])].id == m_readId) k = i;
			const int n = k + (a_key == kLeft ? -1 : 1);
			if (k < 0 || n < 0 || n >= int(m_vis.size())) return 1;
			m_sel = n;
			m_readId = m_entries[std::size_t(m_vis[std::size_t(n)])].id;
			m_scroll = 0;
			ScrollList();
			break;
		}
		case kEnter:
			if (m_action == 0) {
				StartEdit(*e, false, kFieldText);
				return 1;
			}
			if (m_action == 1) {
				Entry c = *e;
				c.pinned = !c.pinned;
				Put(c);
				Rebuild();
			} else {
				m_host.Dialog("delete", T("Eintrag löschen?", "Delete entry?"), Shorten(e->title, 60), T("Löschen", "Delete"), T("Abbrechen", "Cancel"));
				return 1;
			}
			break;
		case kBack: Go(View::kList); return 1;
		default: return 0;
		}
		Show();
		return 1;
	}

	// ---- editor ----

	void App::StartEdit(const Entry& a_e, bool a_new, int a_field)
	{
		m_edit = a_e;
		m_editNew = a_new;
		m_dirty = false;
		m_title.Set(a_e.title);
		m_text.Set(a_e.text);
		m_field = a_field;
		m_kbd.Reset();
		Go(View::kEdit);
		if (a_field == kFieldTitle || a_field == kFieldText) {
			StartTyping(a_field);
			Show();
		}
	}

	void App::SaveEdit()
	{
		if (m_typing) StopTyping();
		Entry e = m_edit;
		e.title = Trim(m_title.text);
		e.text = m_text.text;
		while (!e.text.empty() && (e.text.back() == '\n' || e.text.back() == ' ')) e.text.pop_back();
		if (e.title.empty()) e.title = FirstLine(e.text, 60);
		if (e.title.empty() && e.text.empty()) {
			// nothing written: nothing to keep
			m_dirty = false;
			LeaveEdit();
			return;
		}
		if (e.title.empty()) e.title = CategoryName(e.cat, German());
		if (!Put(e)) {
			m_host.Dialog("full", T("Logbuch voll", "Logbook full"),
				T("Es passen höchstens 950 Einträge hinein. Lösche alte Einträge.", "It holds at most 950 entries. Delete old ones."), "", "");
			return;
		}
		m_host.StoreSet(kCharacter, "draft", nullptr);
		m_dirty = false;
		m_host.Sound("ok");
		Rebuild();
		OpenEntry(e.id);
	}

	void App::LeaveEdit()
	{
		if (m_typing) StopTyping();
		m_host.StoreSet(kCharacter, "draft", nullptr);
		if (!m_editNew && Find(m_edit.id)) Go(View::kRead);
		else Go(View::kList);
	}

	void App::SaveDraft()
	{
		nlohmann::json j = { { "entry", nlohmann::json::parse(m_edit.Save(), nullptr, false) }, { "new", m_editNew }, { "title", m_title.text },
			{ "text", m_text.text }, { "cat", m_edit.cat }, { "dirty", m_dirty } };
		const std::string s = j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
		m_host.StoreSet(kCharacter, "draft", &s);
	}

	bool App::LoadDraft()
	{
		std::string s;
		if (!m_host.StoreGet(kCharacter, "draft", s)) return false;
		const auto j = nlohmann::json::parse(s, nullptr, false);
		if (!j.is_object() || !j.contains("entry")) return false;
		Entry e;
		e.Load(j["entry"].dump());
		m_edit = e;
		m_editNew = j.value("new", true);
		m_title.Set(j.value("title", std::string()));
		m_text.Set(j.value("text", std::string()));
		m_edit.cat = j.value("cat", e.cat);
		m_dirty = j.value("dirty", true);
		m_field = kFieldText;
		return true;
	}

	int App::EditKey(int a_key)
	{
		if (m_typing) {
			if (m_osk) {
				OnOskKey(a_key);
				return 1;
			}
			// the PC keyboard is read directly; keys from the phone here come from the controller (or from the
			// keyboard if the phone's keys could not be switched off: ignored)
			if (a_key == kBack && (m_host.PadButtons() & kPadB)) {
				StopTyping();
				Show();
			}
			return 1;
		}
		switch (a_key) {
		case kUp:
			if (m_field == kFieldSave || m_field == kFieldDiscard) m_field = kFieldText;
			else m_field = kFieldTitle;
			break;
		case kDown:
			if (m_field == kFieldTitle) m_field = kFieldText;
			else if (m_field == kFieldText) m_field = kFieldSave;
			break;
		case kLeft:
		case kRight: {
			const int d = a_key == kLeft ? -1 : 1;
			if (m_field == kFieldTitle) {
				ChangeCategory(d);  // the title row: the categories beside the title
			} else if (m_field == kFieldSave || m_field == kFieldDiscard) {
				m_field = m_field == kFieldSave ? kFieldDiscard : kFieldSave;
			}
			break;
		}
		case kEnter:
			if (m_field == kFieldTitle || m_field == kFieldText) StartTyping(m_field);
			else if (m_field == kFieldSave) {
				SaveEdit();
				return 1;
			} else {
				m_dirty = false;
				LeaveEdit();
				return 1;
			}
			break;
		case kBack:
			if (m_dirty || (m_editNew && (!m_title.text.empty() || !m_text.text.empty()))) {
				m_host.Dialog("leave", T("Änderungen speichern?", "Save changes?"), Shorten(m_title.text.empty() ? m_text.text : m_title.text, 60),
					T("Speichern", "Save"), T("Verwerfen", "Discard"));
				return 1;
			}
			LeaveEdit();
			return 1;
		default: return 0;
		}
		Show();
		return 1;
	}

	// ---- write mode ----

	Field* App::Typed_()
	{
		if (m_typingField == kFieldSearch) return &m_search;
		return m_typingField == kFieldTitle ? &m_title : &m_text;
	}

	void App::ChangeCategory(int a_dir)
	{
		m_edit.cat = (m_edit.cat + a_dir + kCategoryCount) % kCategoryCount;
		m_dirty = true;
	}

	void App::StartTyping(int a_field)
	{
		m_typingField = a_field;
		if (a_field == kFieldSearch) m_searching = true;
		else m_field = a_field;
		{
			Field* f = Typed_();
			f->cursor = f->text.size();
		}
		if (!m_typing) {
			const uint32_t pad = m_host.PadButtons();
			m_osk = m_settings.osk == 1 || (m_settings.osk == 0 && pad != 0);
			m_padPrev = pad;
			m_shoulderPrev = pad;
			m_captureOk = m_host.Capture(true);
			m_host.TakeTyped();  // keys already on their way belong to what came before
			m_host.SetTimer("tick", 30, true);
			m_typing = true;
		}
		if (a_field == kFieldSearch) m_osk = m_osk && true;
	}

	void App::StopTyping()
	{
		if (!m_typing) return;
		m_typing = false;
		m_host.SetTimer("tick", 0, false);
		m_host.Capture(false);
		if (m_typingField == kFieldSearch) {
			m_searching = false;
			Rebuild();
		}
	}

	void App::Lines(std::vector<Line>& a_lines, float& a_px)
	{
		int w = 0, h = 0;
		m_host.CanvasSize(w, h);
		const EditMetrics em = EditLayout(w, h, m_osk);
		const Canvas      measure(1, 1);
		Field*            f = Typed_();
		if (m_typingField == kFieldText || m_osk) {
			a_px = em.px;
			a_lines = WrapLines(measure, f->text, em.px, em.textW);
		} else {
			a_px = em.titlePx;
			a_lines = WrapLines(measure, f->text, em.titlePx, 1 << 20);
		}
	}

	void App::OnTyped(const Typed& t)
	{
		if (m_typingField != kFieldSearch) {
			// Ctrl+Up / Ctrl+Down: the category, from any field
			if (t.ctrl && (t.kind == Typed::kUp || t.kind == Typed::kDown)) {
				ChangeCategory(t.kind == Typed::kUp ? -1 : 1);
				return;
			}
			if (m_typingField == kFieldTitle && !t.ctrl && (t.kind == Typed::kLeft || t.kind == Typed::kRight)) {
				// the title row: Left / Right choose the category beside it (Ctrl+Left / Right move the cursor)
				ChangeCategory(t.kind == Typed::kLeft ? -1 : 1);
				return;
			}
		}
		Field*     f = Typed_();
		const bool search = m_typingField == kFieldSearch;
		const bool text = m_typingField == kFieldText;
		const bool title = m_typingField == kFieldTitle;
		const std::string before = f->text;
		switch (t.kind) {
		case Typed::kChar:
			if (!f->Insert(t.text)) m_host.Sound("back");
			break;
		case Typed::kBackspace:
			if (t.ctrl) {
				const std::size_t end = f->cursor;
				f->WordLeft();
				f->text.erase(f->cursor, end - f->cursor);
			} else {
				f->Backspace();
			}
			break;
		case Typed::kDelete: f->Delete(); break;
		case Typed::kLeft:
			if (t.ctrl && !title) f->WordLeft();
			else f->Left();
			break;
		case Typed::kRight:
			if (t.ctrl && !title) f->WordRight();
			else f->Right();
			break;
		case Typed::kHome:
		case Typed::kEnd: {
			if (t.ctrl || !text) {
				f->cursor = t.kind == Typed::kHome ? 0 : f->text.size();
			} else {
				std::vector<Line> lines;
				float             px = 0;
				Lines(lines, px);
				t.kind == Typed::kHome ? f->Home(lines) : f->End(lines);
			}
			break;
		}
		case Typed::kUp:
		case Typed::kDown: {
			if (text) {
				std::vector<Line> lines;
				float             px = 0;
				Lines(lines, px);
				const Canvas measure(1, 1);
				if (t.kind == Typed::kUp) {
					if (LineOf(lines, f->cursor) == 0 && !search) {
						StartTyping(kFieldTitle);  // up out of the text: the title
						break;
					}
					f->Up(measure, lines, px);
				} else {
					f->Down(measure, lines, px);
				}
			} else if (!search && t.kind == Typed::kDown) {
				StartTyping(kFieldText);
			}
			break;
		}
		case Typed::kEnter:
			if (search) {
				StopTyping();
			} else if (t.ctrl) {
				SaveEdit();
				return;
			} else if (text) {
				f->Insert("\n");
			} else {
				StartTyping(kFieldText);
			}
			break;
		case Typed::kTab:
			if (!search) StartTyping(m_typingField == kFieldTitle ? kFieldText : kFieldTitle);
			break;
		case Typed::kEscape:
			StopTyping();
			if (search && m_search.text.empty()) Rebuild();
			break;
		}
		if (f->text != before) {
			if (search) {
				m_sel = 0;
				m_top = 0;
				Rebuild();
				if (m_vis.empty()) m_sel = -1;
			} else {
				m_dirty = true;
			}
		}
	}

	void App::OnOskKey(int a_key)
	{
		switch (a_key) {
		case kUp: m_kbd.Move(-1, 0); break;
		case kDown: m_kbd.Move(1, 0); break;
		case kLeft: m_kbd.Move(0, -1); break;
		case kRight: m_kbd.Move(0, 1); break;
		case kBack:
			StopTyping();
			break;
		case kEnter: {
			const Key k = m_kbd.Selected();
			Typed     t;
			switch (k.kind) {
			case Key::kChar:
				t.text = k.text;
				OnTyped(t);
				m_kbd.Typed();
				break;
			case Key::kSpace:
				t.text = " ";
				OnTyped(t);
				break;
			case Key::kBackspace: t.kind = Typed::kBackspace, OnTyped(t); break;
			case Key::kEnter: t.kind = Typed::kEnter, OnTyped(t); break;
			case Key::kLeft: t.kind = Typed::kLeft, OnTyped(t); break;
			case Key::kRight: t.kind = Typed::kRight, OnTyped(t); break;
			case Key::kShift: m_kbd.ToggleShift(); break;
			case Key::kLayer: m_kbd.ToggleLayer(); break;
			case Key::kDone: StopTyping(); break;
			}
			break;
		}
		default: return;
		}
		Show();
	}

	void App::OnTick()
	{
		if (!m_typing) {
			m_host.SetTimer("tick", 0, false);
			return;
		}
		bool changed = false;
		for (const auto& t : m_host.TakeTyped()) {
			OnTyped(t);
			changed = true;
			if (!m_typing) break;
		}
		if (m_typing && m_osk) {
			// X and Y: the phone does not pass them on, so they are read here
			const uint32_t pad = m_host.PadButtons();
			const uint32_t down = pad & ~m_padPrev;
			m_padPrev = pad;
			if (down & kPadX) {
				Typed t;
				t.kind = Typed::kBackspace;
				OnTyped(t);
				changed = true;
			}
			if (down & kPadY) {
				m_kbd.ToggleShift();
				changed = true;
			}
		}
		if (m_typing && m_typingField != kFieldSearch) {
			// LB / RB: the category, with the controller at any time while writing
			const uint32_t pad = m_host.PadButtons();
			const uint32_t down = pad & ~m_shoulderPrev;
			m_shoulderPrev = pad;
			if (down & (kPadLB | kPadRB)) {
				ChangeCategory(down & kPadLB ? -1 : 1);
				changed = true;
			}
		}
		if (changed) Show();
	}

	// ---- settings and quick notes ----

	std::vector<int> App::SettingRows() const
	{
		std::vector<int> rows = { 0, 1, 8 };
		if (m_settings.autoLog) rows.insert(rows.end(), { 2, 3, 5 });
		rows.insert(rows.end(), { 6, 7 });
		return rows;
	}

	std::vector<int> App::Tabs() const
	{
		if (m_settings.autoLog) return { 0, 1, 2, 3 };
		return { 1, 3 };  // without the auto log only notes are left: no "all", no "auto log"
	}

	int App::TabPos(int a_tab) const
	{
		const auto tabs = Tabs();
		for (int i = 0; i < int(tabs.size()); ++i)
			if (tabs[std::size_t(i)] == a_tab) return i;
		return 0;
	}

	void App::ChangeSetting(int a_row, int a_dir)
	{
		Settings& s = m_settings;
		switch (a_row) {
		case 8:
			s.autoLog = !s.autoLog;
			Rebuild();
			UpdateWidget();
			break;
		case 0: s.language = (s.language + a_dir + 3) % 3; break;
		case 1: s.osk = (s.osk + a_dir + 3) % 3; break;
		case 2: s.autoMission = !s.autoMission; break;
		case 3: s.autoPlace = !s.autoPlace; break;
		case 5: s.autoPhoto = !s.autoPhoto; break;
		case 6:
			s.hideFuture = !s.hideFuture;
			Rebuild();
			break;
		case 7:
			s.widget = !s.widget;
			UpdateWidget();
			break;
		}
		const std::string v = s.Save();
		m_host.StoreSet(kGlobal, "settings", &v);
		Subscribe();
	}

	int App::SettingsKey(int a_key)
	{
		const auto rows = SettingRows();
		const int  n = int(rows.size());
		m_settingsSel = std::clamp(m_settingsSel, 0, n - 1);
		switch (a_key) {
		case kUp: m_settingsSel = (m_settingsSel + n - 1) % n; break;
		case kDown: m_settingsSel = (m_settingsSel + 1) % n; break;
		case kLeft: ChangeSetting(rows[std::size_t(m_settingsSel)], -1); break;
		case kRight:
		case kEnter: ChangeSetting(rows[std::size_t(m_settingsSel)], 1); break;
		case kBack: Go(m_settingsBack); return 1;
		default: return 0;
		}
		Show();
		return 1;
	}

	// ---- drawing ----

	void App::Go(View a_view)
	{
		m_view = a_view;
		Show();
	}

	void App::Show()
	{
		if (!m_pageSet) {
			// the whole page is our picture; the phone sends us every key
			m_host.SetPage("{ \"id\": \"notes\", \"canvas\": \"mem:screen\", \"blocks\": [] }");
			m_pageSet = true;
		}
		Redraw();
	}

	void App::Redraw()
	{
		int w = 0, h = 0;
		m_host.CanvasSize(w, h);
		w = std::clamp(w, 64, 2048);
		h = std::clamp(h, 64, 2048);
		const bool             de = German();
		const std::string      back = T("Rücktaste", "Backspace");
		// the prompts name the mouse buttons while it is in use (not while the PC keyboard writes: Enter stays Enter there)
		const auto prompts = [&](Prompts& a_p) {
			for (auto& [key, label] : a_p) key = PhoneMouse::PromptName(key, m_mouse && !(m_typing && !m_osk), de);
		};
		std::function<Image()> draw;

		switch (m_view) {
		case View::kNoCharacter: {
			MessageScene s;
			s.header = T("Logbuch", "Logbook");
			s.title = T("Kein Logbuch geöffnet", "No logbook open");
			s.text = T("Das Logbuch gehört seinem Besitzer. Sobald jemand angemeldet ist, stehen hier die Einträge.",
				"The logbook belongs to its owner. As soon as someone is signed in, the entries are here.");
			s.prompts = { { back, T("Zurück", "Back") } };
			prompts(s.prompts);
			draw = [s, w, h]() { return DrawMessage(s, w, h); };
			break;
		}
		case View::kList: {
			ListScene s;
			s.header = T("Logbuch", "Logbook");
			int count = 0;
			for (const auto& e : m_entries) count += m_settings.autoLog || !e.Auto() ? 1 : 0;
			s.count = std::to_string(count) + (count == 1 ? T(" Eintrag", " entry") : T(" Einträge", " entries"));
			if (!m_charName.empty()) s.count += "  \xC2\xB7  " + m_charName;
			const std::string tabNames[] = { T("Alle", "All"), T("Notizen", "Notes"), T("Auto-Log", "Auto log"), T("Angeheftet", "Pinned") };
			for (int t : Tabs()) {
				s.tabs.push_back(tabNames[t]);
				s.tabIcons.push_back(t == 3 ? 0xE735 : 0);  // Pinned: a star
			}
			s.tab = TabPos(m_tab);
			s.search = m_search.text;
			s.searchTyping = m_typing && m_typingField == kFieldSearch;
			s.searchCursor = m_search.cursor;
			s.buttons = { T("+ Neuer Eintrag", "+ New entry"), T("Suchen", "Search"), T("Einstellungen", "Settings") };
			s.buttonIcons = { 0, 0xE721, 0xE713 };  // Search, Settings (Segoe Fluent Icons)
			s.bar = m_sel < 0 ? m_bar : -1;
			s.top = m_top;
			int64_t day = -1;
			int     selRow = -1;
			for (int k = 0; k < int(m_vis.size()); ++k) {
				const Entry&  e = m_entries[std::size_t(m_vis[std::size_t(k)])];
				const int64_t d = e.date.Stamp() / 1440;
				if (d != day) {
					ListRow hr;
					hr.heading = true;
					hr.title = e.date.Valid() ? FormatDay(e.date, de) : T("OHNE DATUM", "NO DATE");
					s.rows.push_back(hr);
					day = d;
				}
				ListRow r;
				r.badge = BadgeFor(e.cat, e.source, de);
				r.title = e.title;
				const std::string kind = e.Auto() ? "Auto" : CategoryName(e.cat, de);
				r.sub = kind;
				const std::string where = PlaceLine(e);
				if (!where.empty()) r.sub += "  \xC2\xB7  " + where;
				if (e.date.Valid()) r.sub += "  \xC2\xB7  " + FormatTime(e.date);
				r.pinned = e.pinned;
				r.future = Future(e);
				r.entry = k;
				if (k == m_sel) selRow = int(s.rows.size());
				s.rows.push_back(r);
			}
			s.sel = m_sel >= 0 ? selRow : -1;
			if (m_sel >= 0 && m_sel < int(m_vis.size())) {
				const Entry& e = m_entries[std::size_t(m_vis[std::size_t(m_sel)])];
				s.previewTitle = e.title;
				s.previewMeta = (e.Auto() ? std::string("Auto") : CategoryName(e.cat, de));
				const std::string where = PlaceLine(e);
				if (!where.empty()) s.previewMeta += "  \xC2\xB7  " + where;
				s.previewMeta += "  \xC2\xB7  " + FormatDate(e.date, de);
				s.previewText = e.text;
				if (Future(e)) s.previewText = T("Datiert nach dem heutigen Tag.\n", "Dated after today.\n") + s.previewText;
				s.previewColor = BadgeFor(e.cat, e.source, de).color;
			} else {
				static const char* const hintDe[] = { "Titel, Kategorie und Text. Ort und Datum werden automatisch eingetragen.",
					"In Titeln, Texten und Orten.",
					"Sprache, Bildschirmtastatur, Auto-Log." };
				static const char* const hintEn[] = { "Title, category and text. Place and date are filled in automatically.",
					"In titles, texts and places.", "Language, on-screen keyboard, auto log." };
				if (m_bar >= kBarNew) {
					const int b = m_bar - kBarNew;
					s.previewTitle = b == 0 ? T("Neuer Eintrag", "New entry") : s.buttons[std::size_t(b)];
					s.previewText = de ? hintDe[b] : hintEn[b];
				} else {
					static const char* const tabDe[] = { "Alle Einträge, die neuesten oben.", "Nur deine eigenen Notizen.",
						"Nur die automatischen Einträge: Missionen, Orte, Fotos.", "Nur angeheftete Einträge." };
					static const char* const tabEn[] = { "All entries, newest first.", "Only your own notes.",
						"Only the automatic entries: missions, places, photos.", "Only pinned entries." };
					s.previewTitle = tabNames[m_tab] + "  \xC2\xB7  " + std::to_string(m_vis.size());
					s.previewText = de ? tabDe[m_tab] : tabEn[m_tab];
				}
			}
			s.empty = !m_search.text.empty() ? T("Nichts gefunden.", "Nothing found.")
			          : m_tab == 0 || (m_tab == 1 && !m_settings.autoLog) ? T("Noch keine Einträge. Mit \xE2\x86\x91 zu „Neuer Eintrag“.", "No entries yet. Press \xE2\x86\x91 for \"New entry\".")
			                                 : T("Hier ist noch nichts.", "Nothing here yet.");
			if (s.searchTyping) {
				s.prompts = { { "Enter", T("Fertig", "Done") }, { back, T("Löschen", "Delete") } };
				if (m_osk) s.prompts = { { "A", T("Tippen", "Type") }, { "X", T("Löschen", "Delete") }, { "B", T("Fertig", "Done") } };
			} else if (m_sel < 0) {
				if (m_bar < kBarNew)
					s.prompts = { { "\xE2\x86\x90\xE2\x86\x92", T("Filter", "Filter") }, { "\xE2\x86\x91", T("Knöpfe", "Buttons") },
						{ "\xE2\x86\x93", T("Liste", "List") }, { back, T("Zurück", "Back") } };
				else
					s.prompts = { { "\xE2\x86\x90\xE2\x86\x92", T("Wählen", "Select") }, { "\xE2\x86\x93", m_search.text.empty() ? T("Filter", "Filter") : T("Liste", "List") },
						{ "Enter", "OK" }, { back, T("Zurück", "Back") } };
			} else {
				s.prompts = { { "\xE2\x86\x90\xE2\x86\x92", T("Filter", "Filter") }, { "\xE2\x86\x91\xE2\x86\x93", T("Wählen", "Select") },
					{ "Enter", T("Öffnen", "Open") }, { back, !m_search.text.empty() ? T("Suche aus", "Clear search") : T("Zurück", "Back") } };
			}
			prompts(s.prompts);
			draw = [s, w, h]() { return DrawList(s, w, h); };
			break;
		}
		case View::kRead: {
			const Entry* e = Find(m_readId);
			if (!e) {
				m_view = View::kList;
				Redraw();
				return;
			}
			ReadScene s;
			s.header = e->title;
			for (int k = 0; k < int(m_vis.size()); ++k)
				if (m_entries[std::size_t(m_vis[std::size_t(k)])].id == e->id)
					s.headerRight = T("Eintrag ", "Entry ") + std::to_string(k + 1) + T(" von ", " of ") + std::to_string(m_vis.size());
			s.meta.push_back({ T("Kategorie", "Category"), e->Auto() ? "Auto-Log" : CategoryName(e->cat, de) });
			const std::string where = PlaceLine(*e);
			if (!where.empty()) s.meta.push_back({ T("Ort", "Place"), where + (e->system.empty() || e->system == where ? "" : "  \xC2\xB7  " + e->system) });
			s.meta.push_back({ T("Datum", "Date"), FormatDate(e->date, de) });
			if (e->credits >= 0) s.meta.push_back({ "Credits", Credits(e->credits) });
			if (e->gps) {
				char buf[64];
				std::snprintf(buf, sizeof(buf), "%.1f\xC2\xB0 %s  %.1f\xC2\xB0 %s", std::abs(e->lat), e->lat >= 0 ? "N" : "S", std::abs(e->lon),
					e->lon >= 0 ? (de ? "O" : "E") : "W");
				s.meta.push_back({ T("Koordinaten", "Coordinates"), buf });
			}
			s.text = e->text.empty() ? T("(kein Text)", "(no text)") : e->text;
			s.scroll = m_scroll;
			s.actions = { T("Bearbeiten", "Edit"), e->pinned ? T("Losheften", "Unpin") : T("Anheften", "Pin"), T("Löschen", "Delete") };
			s.action = m_action;
			s.color = BadgeFor(e->cat, e->source, de).color;
			if (Future(*e)) s.note = T("Datiert nach dem heutigen Tag", "Dated after today");
			{
				const ReadMetrics rm = ReadLayout(w, h);
				const Canvas      measure(1, 1);
				const bool        longText = int(WrapLines(measure, s.text, rm.px, rm.textW).size()) > rm.lines;
				s.prompts = { { "\xE2\x86\x91\xE2\x86\x93", T("Aktion", "Action") }, { "Enter", "OK" },
					{ "\xE2\x86\x90\xE2\x86\x92", longText ? T("Blättern", "Turn page") : T("Voriger / nächster", "Previous / next") }, { back, T("Liste", "List") } };
			}
			prompts(s.prompts);
			draw = [s, w, h]() { return DrawRead(s, w, h); };
			break;
		}
		case View::kEdit: {
			EditScene s;
			s.header = m_editNew ? T("Neuer Eintrag", "New entry") : T("Eintrag bearbeiten", "Edit entry");
			const std::string where = PlaceLine(m_edit);
			s.headerRight = (where.empty() ? "" : where + "  \xC2\xB7  ") + FormatDate(m_edit.date, de);
			s.titleLabel = T("Titel", "Title");
			s.catLabel = T("Kategorie", "Category");
			s.textLabel = "Text";
			s.title = m_title.text;
			s.text = m_text.text;
			for (int c = 0; c < kCategoryCount; ++c) s.cats.push_back(CategoryName(c, de));
			s.cat = m_edit.cat;
			s.field = m_field;
			s.buttons = { T("Speichern", "Save"), T("Verwerfen", "Discard") };
			s.typing = m_typing;
			s.osk = m_typing && m_osk;
			s.cursor = m_typing ? Typed_()->cursor : 0;
			s.keyboard = m_kbd;
			s.spaceLabel = T("Leertaste", "Space");
			s.doneLabel = T("Fertig", "Done");
			s.count = std::to_string(CodePoints(m_text.text)) + T(" Zeichen", " characters");
			if (s.osk) s.headerRight = "";
			s.fieldName = m_typingField == kFieldTitle ? T("Titel", "Title") : "Text";
			const std::string ctrlEnter = T("Strg+Enter", "Ctrl+Enter");
			if (m_typing && m_osk) {
				s.prompts = { { "\xE2\x86\x90\xE2\x86\x91\xE2\x86\x93\xE2\x86\x92", T("Taste", "Key") }, { "A", T("Tippen", "Type") }, { "X", T("Löschen", "Delete") },
					{ "Y", T("Groß", "Shift") }, { "LB RB", T("Kategorie", "Category") }, { "B", T("Fertig", "Done") } };
			} else if (m_typing) {
				s.status = m_captureOk ? T("Schreibmodus: Die Tastatur schreibt ins Logbuch. Andere Eingaben ruhen, bis du fertig bist.",
											 "Write mode: the keyboard types into the logbook. Other input rests until you are done.")
				                       : T("Schreibmodus: Die Gerätetasten bleiben aktiv. Rücktaste nicht lange halten.",
											 "Write mode: the device keys stay active. Do not hold Backspace.");
				s.statusWarn = !m_captureOk;
				if (m_typingField == kFieldTitle)
					s.prompts = { { "\xE2\x86\x90\xE2\x86\x92", T("Kategorie", "Category") }, { "Enter", T("Weiter", "Next") },
						{ "Esc", T("Fertig", "Done") }, { ctrlEnter, T("Speichern", "Save") } };
				else
					s.prompts = { { "Enter", T("Absatz", "Paragraph") }, { "Tab", T("Titel", "Title") }, { "Esc", T("Fertig", "Done") },
						{ ctrlEnter, T("Speichern", "Save") } };
				s.promptsLeft = m_captureOk ? T("Rücktaste halten löscht weiter", "Hold Backspace to keep deleting") : "";
			} else {
				s.status = T("Enter auf Titel oder Text: schreiben", "Enter on title or text: write");
				if (m_field == kFieldTitle)
					s.prompts = { { "\xE2\x86\x91\xE2\x86\x93", T("Feld", "Field") }, { "\xE2\x86\x90\xE2\x86\x92", T("Kategorie", "Category") },
						{ "Enter", T("Schreiben", "Write") }, { back, T("Zurück", "Back") } };
				else
					s.prompts = { { "\xE2\x86\x91\xE2\x86\x93", T("Feld", "Field") }, { "Enter", m_field <= kFieldText ? T("Schreiben", "Write") : "OK" },
						{ back, T("Zurück", "Back") } };
			}
			prompts(s.prompts);
			draw = [s, w, h]() { return DrawEdit(s, w, h); };
			break;
		}
		case View::kSettings: {
			SettingsScene s;
			s.header = T("Einstellungen", "Settings");
			const std::string on = T("An", "On"), off = T("Aus", "Off");
			const char* const langDe[] = { "Automatisch", "Deutsch", "English" };
			const char* const langEn[] = { "Automatic", "Deutsch", "English" };
			const char* const oskDe[] = { "Mit Controller", "Immer", "Nie" };
			const char* const oskEn[] = { "With controller", "Always", "Never" };
			const std::pair<std::string, std::string> all[] = {
				{ T("Sprache", "Language"), de ? langDe[m_settings.language] : langEn[m_settings.language] },
				{ T("Bildschirmtastatur", "On-screen keyboard"), de ? oskDe[m_settings.osk] : oskEn[m_settings.osk] },
				{ "    " + T("Missionen", "Missions"), m_settings.autoMission ? on : off },
				{ "    " + T("Orte", "Places"), m_settings.autoPlace ? on : off },
				{ "", "" },  // 4: was level ups (the phone shows them itself)
				{ "    " + T("Fotos", "Photos"), m_settings.autoPhoto ? on : off },
				{ T("Einträge mit späterem Datum", "Entries dated later"), m_settings.hideFuture ? T("Ausblenden", "Hide") : T("Grau zeigen", "Show grey") },
				{ T("Letzte Notiz auf dem Startbildschirm", "Last note on the home screen"), m_settings.widget ? on : off },
				{ T("Auto-Log", "Auto log"), m_settings.autoLog ? on : off },
			};
			for (int r : SettingRows()) s.rows.push_back(all[r]);
			s.sel = std::clamp(m_settingsSel, 0, int(s.rows.size()) - 1);
			s.note = std::string("StarPhone Notes ") + kVersion + T("  \xC2\xB7  Jedes Logbuch gehört seinem Besitzer", "  \xC2\xB7  Each logbook belongs to its owner");
			s.prompts = { { "\xE2\x86\x91\xE2\x86\x93", T("Wählen", "Select") }, { "\xE2\x86\x90\xE2\x86\x92", T("Ändern", "Change") }, { back, T("Zurück", "Back") } };
			prompts(s.prompts);
			draw = [s, w, h]() { return DrawSettings(s, w, h); };
			break;
		}
		}

		// drawn on the worker; a newer scene replaces one that has not started yet
		{
			std::lock_guard lk(m_drawLock);
			m_nextDraw = std::move(draw);
			if (m_drawQueued) return;
			m_drawQueued = true;
		}
		m_host.Post([this]() -> std::function<void()> {
			while (true) {
				std::function<Image()> f;
				{
					std::lock_guard lk(m_drawLock);
					f = std::move(m_nextDraw);
					m_nextDraw = nullptr;
					if (!f) {
						m_drawQueued = false;
						return nullptr;
					}
				}
				const Image img = f();
				m_host.SetImage("screen", &img);
				std::lock_guard lk(m_drawLock);
				m_targets = img.targets;
			}
		});
	}
}
