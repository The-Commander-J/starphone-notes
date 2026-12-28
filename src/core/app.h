// The notebook app: list, entry, editor with write mode (PC keyboard or the on-screen keyboard), quick notes,
// search, automatic entries (missions, places, photos) and settings. It talks to the phone and the game only
// through Host, so the tests can drive it without the game.
//
// Threads: every App function runs under the caller's lock (the plugin holds one mutex for events). Pictures are
// drawn on the worker (Host::Post); the newest picture wins.
#pragma once

#include "core/draw.h"
#include "core/entry.h"
#include "core/keyboard.h"
#include "core/text.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace Notes
{
	inline constexpr const char* kAppId = "commanderj.notes";
	inline constexpr const char* kVersion = "0.2.0";
	inline constexpr int         kMaxEntries = 950;  // the phone keeps at most 1000 values per app and character

	// the phone's event numbers and keys (StarPhoneAPI.h)
	enum EventType { kOpen = 1, kClose = 2, kLink = 3, kKeyEvent = 4, kLanguage = 5, kPhone = 6, kText = 7, kDialog = 8, kTimer = 9, kTopic = 12,
		kPointer = 100,  // ours: the mouse cursor is at x, y of the canvas
		kMouse = 101 };  // ours: value 1 the mouse was used last, 0 the keys: the prompts name what is in use
	enum KeyCode { kUp = 1, kDown = 2, kLeft = 3, kRight = 4, kEnter = 5, kBack = 6 };
	enum Scope { kGlobal = 0, kCharacter = 1 };
	// controller buttons (XInput masks)
	enum PadButton : uint32_t { kPadLB = 0x100, kPadRB = 0x200, kPadA = 0x1000, kPadB = 0x2000, kPadX = 0x4000, kPadY = 0x8000 };

	struct Event
	{
		int         type = 0;
		std::string target;
		int         key = 0;
		int         value = 0;
		std::string text;
		bool        mouse = false;  // kKey: from the mouse
		bool        click = false;  // kKey, Enter: the left mouse button at x, y
		float       x = 0, y = 0;
	};

	// a key from the PC keyboard while the app has it (write mode)
	struct Typed
	{
		enum Kind { kChar, kBackspace, kDelete, kLeft, kRight, kUp, kDown, kHome, kEnd, kEnter, kTab, kEscape };
		Kind        kind = kChar;
		std::string text;  // kChar: the character(s), UTF-8
		bool        ctrl = false, shift = false;
	};

	using Job = std::function<std::function<void()>()>;

	class Host
	{
	public:
		virtual ~Host() = default;
		virtual void    SetPage(const std::string& a_json) = 0;
		virtual void    SetImage(const std::string& a_name, const Image* a_image) = 0;  // any thread
		virtual bool    StoreGet(int a_scope, const std::string& a_key, std::string& a_value) = 0;
		virtual bool    StoreSet(int a_scope, const std::string& a_key, const std::string* a_value) = 0;  // nullptr removes
		virtual bool    Query(const std::string& a_key, std::string& a_value) = 0;
		virtual bool    GameNow(GameDate& a_date) = 0;  // the game's calendar now; false in the main menu
		virtual void    Subscribe(const std::string& a_topic, bool a_on) = 0;
		virtual void    SetTimer(const std::string& a_tag, uint32_t a_ms, bool a_repeat) = 0;  // 0 ms stops it
		virtual void    SetWidget(const std::string& a_text) = 0;
		virtual void    Dialog(const std::string& a_tag, const std::string& a_title, const std::string& a_text, const std::string& a_button0,
			   const std::string& a_button1) = 0;
		virtual void    Sound(const std::string& a_name) = 0;
		virtual bool    PreferGerman() = 0;
		virtual int64_t Now() = 0;  // real time, seconds since 1970
		virtual void    Post(Job a_job) = 0;
		virtual void    Log(const std::string& a_text) = 0;
		virtual void    PressBack() {}  // as if the right mouse button was pressed: the phone sends Back (or leaves the app)
		virtual void    CanvasSize(int& a_w, int& a_h) = 0;

		// write mode: on = the PC keyboard goes to the app (TakeTyped) and the game's controls are off. Returns true if
		// the phone's own key reading (Back held, arrows, Enter) is off too.
		virtual bool               Capture(bool a_on) = 0;
		virtual std::vector<Typed> TakeTyped() = 0;
		virtual uint32_t           PadButtons() = 0;  // controller buttons held now (PadButton), 0 without one
	};

	struct Settings
	{
		int  language = 0;  // 0 automatic, 1 German, 2 English
		int  osk = 0;       // on-screen keyboard: 0 with the controller, 1 always, 2 never
		bool autoLog = true;  // off: no automatic entries, and those there are put away
		bool autoMission = true, autoPlace = true, autoPhoto = false;
		bool hideFuture = false;  // entries written after the loaded save: hidden (else grey)
		bool widget = true;

		std::string Save() const;
		void        Load(const std::string& a_text);
	};

	class App
	{
	public:
		explicit App(Host& a_host);

		void Start();  // after registering: settings, topics

		// a phone event; the return value is the answer for a key (1 = used)
		int OnEvent(const Event& a_event);

		// the game began loading a save: leave write mode
		void OnGameLoad();

		enum class View { kList, kRead, kEdit, kSettings, kNoCharacter };
		View                      CurrentView() const { return m_view; }
		const std::vector<Entry>& Entries() const { return m_entries; }
		bool                      Typing() const { return m_typing; }
		bool                      OnScreenKeyboard() const { return m_osk; }
		const Settings&           CurrentSettings() const { return m_settings; }
		const std::string&        EditTitle() const { return m_title.text; }
		const std::string&        EditText() const { return m_text.text; }
		int                       EditCategory() const { return m_edit.cat; }
		int64_t                   ReadId() const { return m_readId; }
		int                       VisibleCount() const { return int(m_vis.size()); }
		int                       ListSelection() const { return m_sel; }  // -1: the top bar
		int                       ListBar() const { return m_bar; }  // 0..3 tabs, 4..7 buttons
		PhoneMouse::Targets       Targets();  // of the picture shown last

	private:
		bool German() const;
		std::string T(const char* a_de, const char* a_en) const { return German() ? a_de : a_en; }

		// entries
		bool  Load(bool a_force = false);  // false: no character
		void  SaveIndex();
		bool  Put(Entry& a_e);  // new (id 0) or changed; false if full
		void  Remove(int64_t a_id);
		void  Sort();
		Entry* Find(int64_t a_id);
		Entry  NewEntry();  // with the game's date and place
		bool   Future(const Entry& a_e) const;
		void   UpdateWidget();
		void   Subscribe();
		void   OnTopic(const std::string& a_topic, const std::string& a_json);

		// views
		void Go(View a_view);
		void Show();
		void Redraw();
		void Rebuild();  // m_vis from the tab and search
		int  ListKey(int a_key);
		int  ReadKey(int a_key);
		int  EditKey(int a_key);
		int  SettingsKey(int a_key);
		int  PressKey(int a_key);
		// the mouse on a target: selects it. a_click: true when Enter is still to follow
		bool PointAt(int a_id, bool a_click);
		int  Click(float a_x, float a_y);
		void ScrollList();
		void OpenEntry(int64_t a_id);
		void StartEdit(const Entry& a_e, bool a_new, int a_field);
		void SaveEdit();
		void LeaveEdit();
		void SaveDraft();
		bool LoadDraft();
		void ChangeSetting(int a_row, int a_dir);
		std::vector<int> SettingRows() const;  // the settings shown (ids for ChangeSetting)
		std::vector<int> Tabs() const;         // the filter tabs shown (0 all, 1 notes, 2 auto log, 3 pinned)
		int              TabPos(int a_tab) const;

		// write mode
		Field* Typed_();  // the field being typed in
		void   StartTyping(int a_field);  // 0 title, 2 text, 9 search
		void   StopTyping();
		void   ChangeCategory(int a_dir);
		void   OnTyped(const Typed& a_t);
		void   OnOskKey(int a_key);
		void   OnTick();
		void   Lines(std::vector<Line>& a_lines, float& a_px);  // the typed field's wrapping

		Host&    m_host;
		Settings m_settings;
		View     m_view = View::kList;

		std::vector<Entry> m_entries;  // newest first
		std::string        m_index;    // the saved index as last read or written
		std::string        m_charName;
		bool               m_loaded = false;
		int64_t            m_nextId = 1;

		// list
		int              m_tab = 0, m_sel = 0, m_bar = 0, m_top = 0;
		std::vector<int> m_vis;  // indices into m_entries shown
		Field            m_search;
		bool             m_searching = false;

		// entry
		int64_t m_readId = 0;
		int     m_scroll = 0, m_action = -1;

		// editor
		Entry    m_edit;
		bool     m_editNew = false, m_dirty = false;
		int      m_field = 0;
		Field    m_title, m_text;
		bool     m_typing = false, m_osk = false, m_captureOk = false;
		int      m_typingField = 2;
		Keyboard m_kbd;
		uint32_t m_padPrev = 0, m_shoulderPrev = 0;

		int m_settingsSel = 0;
		View m_settingsBack = View::kList;

		// drawing: the newest scene waits for the worker
		std::mutex                  m_drawLock;
		std::function<Image()>      m_nextDraw;
		bool                        m_drawQueued = false;
		bool                        m_pageSet = false;

		PhoneMouse::Targets m_targets;  // of the picture shown last (m_drawLock)
		int                 m_hover = PhoneMouse::Targets::kNone;
		bool                m_mouse = false;  // the prompts name the mouse buttons
	};
}
