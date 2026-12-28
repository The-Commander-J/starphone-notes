// StarPhone Notes: the SFSE plugin. Gets the StarPhone Pro Max API (include/StarPhoneAPI.h), registers the app and
// connects the phone and the game to the notes core (src/core/app.h).
//
// Threads: the phone calls OnEvent on the game thread. Pictures are drawn on one worker thread; the app itself only
// runs under g_lock. Write mode: the keyboard reader (src/win/input.*) queues keys on the game window's thread; the
// app takes them on its timer.

#include "RE/Starfield.h"
#include "SFSE/SFSE.h"

#include "StarPhoneAPI.h"
#include "core/app.h"
#include "core/util.h"
#include "win/input.h"
#include "win/phonemouse.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string_view>
#include <thread>

namespace
{
	constexpr const char* kPhoneIni = "Data\\SFSE\\Plugins\\PhoneTest.ini";

	const StarPhoneAPI* g_api = nullptr;
	int32_t             g_app = -1;
	std::mutex          g_lock;  // the app's state

	bool Has(std::size_t a_offset) { return g_api && g_api->size >= a_offset + sizeof(void*); }
#define HAS(fn) Has(offsetof(StarPhoneAPI, fn))

	// ---- the game's controls while typing: an input enable layer of our own (as the phone has one) ----

	RE::BSInputEnableLayer* g_layer = nullptr;
	bool                    g_blocked = false;
	bool                    g_openedForSave = false;

	void BlockGame(bool a_block, bool a_force = false)
	{
		if (a_block == g_blocked && !a_force) return;
		auto* mgr = RE::BSInputEnableManager::GetSingleton();
		if (!mgr) return;
		if (!g_layer && !mgr->AllocateNewLayer(&g_layer, "StarPhoneNotes")) {
			REX::WARN("input: could not allocate an input enable layer");
			return;
		}
		using UF = RE::USER_EVENT_FLAG;
		using OF = RE::OTHER_EVENT_FLAG;
		// everything a key could do in the game: walking, fighting, menus, the console, the scanner ... (looking around stays on)
		const auto user = UF::Walking | UF::Activation | UF::TabMenuMaybe | UF::Console | UF::POVSwitch | UF::Fighting |
		                  UF::Sneaking | UF::Menu | UF::WheelZoom | UF::Jumping;
		const auto other = OF::Journal | OF::Activate | OF::FastTravel | OF::CamSwitch | OF::VATS | OF::Favorites | OF::PipboyLight |
		                   OF::ZKey | OF::Running | OF::Sprinting | OF::HandScanner | OF::Takeoff | OF::Inventory | OF::GravJump |
		                   OF::FarTravel;
		g_layer->EnableUserEvent(user, !a_block, RE::USER_EVENT_SENDER_ID::Script);
		g_layer->EnableOtherEvent(other, !a_block, RE::USER_EVENT_SENDER_ID::Script);
		g_blocked = a_block;
		REX::INFO("input: game controls {}", a_block ? "off (write mode)" : "on again");
	}

	// one worker thread for drawing
	class Worker
	{
	public:
		void Post(Notes::Job a_job)
		{
			{
				std::lock_guard lk(m_lock);
				m_jobs.push_back(std::move(a_job));
				if (!m_started) {
					m_started = true;
					std::thread([this]() { Run(); }).detach();
				}
			}
			m_cv.notify_one();
		}

	private:
		void Run()
		{
			while (true) {
				Notes::Job job;
				{
					std::unique_lock lk(m_lock);
					m_cv.wait(lk, [this]() { return !m_jobs.empty(); });
					job = std::move(m_jobs.front());
					m_jobs.pop_front();
				}
				try {
					auto then = job();
					if (then) {
						std::lock_guard lk(g_lock);
						then();
					}
				} catch (const std::exception& e) {
					REX::ERROR("job failed: {}", e.what());
				} catch (...) {
					REX::ERROR("job failed");
				}
			}
		}

		std::mutex               m_lock;
		std::condition_variable  m_cv;
		std::deque<Notes::Job>   m_jobs;
		bool                     m_started = false;
	};

	class PhoneHost : public Notes::Host
	{
	public:
		void SetPage(const std::string& a_json) override
		{
			if (g_api->SetPage(g_app, a_json.c_str()) != 0) REX::WARN("the phone refused a page (see PhoneTest.log)");
		}

		void SetImage(const std::string& a_name, const Notes::Image* a_image) override
		{
			if (a_image && !a_image->Empty()) g_api->SetImage(g_app, a_name.c_str(), a_image->rgba.data(), a_image->w, a_image->h);
			else g_api->SetImage(g_app, a_name.c_str(), nullptr, 0, 0);
		}

		bool StoreGet(int a_scope, const std::string& a_key, std::string& a_value) override
		{
			std::string buf(8192, '\0');
			int32_t     n = g_api->StoreGet(g_app, a_scope, a_key.c_str(), buf.data(), uint32_t(buf.size()));
			if (n < 0) return false;
			if (std::size_t(n) >= buf.size()) {
				buf.assign(std::size_t(n) + 1, '\0');
				n = g_api->StoreGet(g_app, a_scope, a_key.c_str(), buf.data(), uint32_t(buf.size()));
				if (n < 0) return false;
			}
			a_value.assign(buf.c_str());
			return true;
		}

		bool StoreSet(int a_scope, const std::string& a_key, const std::string* a_value) override
		{
			return g_api->StoreSet(g_app, a_scope, a_key.c_str(), a_value ? a_value->c_str() : nullptr) == 0;
		}

		bool Query(const std::string& a_key, std::string& a_value) override
		{
			char buf[1024];
			if (g_api->Query(a_key.c_str(), buf, sizeof(buf)) < 0) return false;
			a_value = buf;
			return true;
		}

		bool GameNow(Notes::GameDate& a_d) override
		{
			auto* cal = RE::Calendar::GetSingleton();
			auto* player = RE::PlayerCharacter::GetSingleton();
			if (!cal || !player) return false;
			const float h = cal->GetHour();
			a_d.y = int(cal->GetYear());
			if (a_d.y < 1000) a_d.y += 2000;  // as the phone shows it
			a_d.m0 = int(cal->GetMonth());
			a_d.d = int(cal->GetDay());
			a_d.h = int(h) % 24;
			a_d.min = int((h - std::floor(h)) * 60.0f) % 60;
			return true;
		}

		void Subscribe(const std::string& a_topic, bool a_on) override
		{
			if (HAS(Subscribe)) g_api->Subscribe(g_app, a_topic.c_str(), a_on ? 1 : 0);
		}

		void SetTimer(const std::string& a_tag, uint32_t a_ms, bool a_repeat) override { g_api->SetTimer(g_app, a_tag.c_str(), a_ms, a_repeat ? 1 : 0); }

		void SetWidget(const std::string& a_text) override
		{
			if (HAS(SetWidget)) g_api->SetWidget(g_app, a_text.c_str());
		}

		void Dialog(const std::string& a_tag, const std::string& a_title, const std::string& a_text, const std::string& a_b0, const std::string& a_b1) override
		{
			g_api->OpenDialog(g_app, a_tag.c_str(), a_title.c_str(), a_text.c_str(), a_b0.empty() ? nullptr : a_b0.c_str(),
				a_b1.empty() ? nullptr : a_b1.c_str());
		}

		void Sound(const std::string& a_name) override { g_api->Sound(g_app, a_name.c_str()); }

		bool PreferGerman() override
		{
			if (HAS(LanguageCode)) {
				const char* code = g_api->LanguageCode();
				if (code && std::string_view(code) == "de") return true;
			}
			return WinInput::GermanWindows();
		}

		int64_t Now() override
		{
			return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
		}

		void Post(Notes::Job a_job) override { m_worker.Post(std::move(a_job)); }

		void Log(const std::string& a_text) override { REX::INFO("{}", a_text); }

		void PressBack() override { PhoneMouse::Back(); }

		bool Capture(bool a_on) override
		{
			BlockGame(a_on);
			return WinInput::Capture(a_on);
		}

		std::vector<Notes::Typed> TakeTyped() override { return WinInput::Take(); }

		uint32_t PadButtons() override { return WinInput::PadButtons(); }

		// The canvas page fills the phone's screen under the status bar. Its size follows PhoneTest.ini the way the
		// phone works it out (Ui::Render / StatusBar of StarPhone Pro Max): the 756 x 1332 texture, screen_rotate,
		// screen_aspect (visible height / width) and screen_inset_*. The phone reads the file on every open, so do we.
		void CanvasSize(int& a_w, int& a_h) override
		{
			const auto now = std::chrono::steady_clock::now();
			if (m_sizeW > 0 && now < m_sizeUntil) {
				a_w = m_sizeW, a_h = m_sizeH;
				return;
			}
			int   rotate = 0;
			float aspect = 1.0f, inset[4] = { 0, 0, 0, 0 };  // left, top, right, bottom
			if (const auto ini = Notes::ReadFile(std::filesystem::path(kPhoneIni), 1u << 20)) {
				static constexpr const char* kInsets[4] = { "screen_inset_left=", "screen_inset_top=", "screen_inset_right=", "screen_inset_bottom=" };
				for (auto line : Notes::Split(*ini, '\n')) {
					line = Notes::Trim(line);
					if (line.rfind("screen_rotate=", 0) == 0) rotate = std::atoi(line.c_str() + 14);
					else if (line.rfind("screen_aspect=", 0) == 0) aspect = float(std::atof(line.c_str() + 14));
					for (int k = 0; k < 4; ++k) {
						const std::size_t n = std::strlen(kInsets[k]);
						if (line.rfind(kInsets[k], 0) == 0) inset[k] = std::clamp(float(std::atof(line.c_str() + n)), 0.0f, 0.45f);
					}
				}
			}
			aspect = std::clamp(aspect, 0.2f, 5.0f);
			rotate = ((rotate % 360) + 360) % 360 / 90 * 90;
			const bool sideways = rotate == 90 || rotate == 270;
			const int  cw = sideways ? 1332 : 756;
			const int  ch = std::max(16, int(std::lround(float(cw) * aspect)));
			const int  ix = std::clamp(int(float(cw) * inset[0]), 0, cw - 16), iy = std::clamp(int(float(ch) * inset[1]), 0, ch - 16);
			const int  iw = std::max(16, cw - ix - int(float(cw) * inset[2])), ih = std::max(16, ch - iy - int(float(ch) * inset[3]));
			// the status bar: y = H * 0.018, text f = max(14, H * 0.04), its rule at y + f * 1.45, content from rule + 1
			const float H = float(ih);
			const int   statusBottom = int(H * 0.018f) + int(std::max(14.0f, H * 0.04f) * 1.45f) + 1;
			a_w = iw;
			a_h = std::max(16, ih - statusBottom);
			if (a_w != m_sizeW || a_h != m_sizeH) REX::INFO("canvas {} x {} (rotate {}, aspect {:.3f})", a_w, a_h, rotate, aspect);
			m_sizeW = a_w, m_sizeH = a_h;
			m_sizeUntil = now + std::chrono::seconds(2);  // read at most every two seconds (typing redraws often)
		}

	private:
		Worker                                m_worker;
		int                                   m_sizeW = 0, m_sizeH = 0;
		std::chrono::steady_clock::time_point m_sizeUntil{};
	};

	PhoneHost*  g_host = nullptr;
	Notes::App* g_notes = nullptr;

	// whether the prompts name the mouse buttons or the keys (g_lock held)
	void TellMouse()
	{
		static bool told = false;
		const bool  mouse = PhoneMouse::Prompts();
		if (mouse == told) return;
		told = mouse;
		Notes::Event ev;
		ev.type = Notes::kMouse;
		ev.value = mouse ? 1 : 0;
		g_notes->OnEvent(ev);
	}

	int32_t OnEvent(void*, const StarPhoneEvent* a_ev)
	{
		if (!a_ev || !g_notes) return 0;
		Notes::Event ev;
		ev.type = int(a_ev->type);
		ev.target = a_ev->target ? a_ev->target : "";
		ev.key = a_ev->key;
		ev.value = a_ev->value;
		if (a_ev->size >= offsetof(StarPhoneEvent, text) + sizeof(const char*) && a_ev->text) ev.text = a_ev->text;
		if (ev.type == Notes::kPhone && ev.value == 1) PhoneMouse::PhoneOut();
		else if (ev.type == Notes::kOpen) PhoneMouse::Opened(kPhoneIni);
		else if (ev.type == Notes::kClose) PhoneMouse::Closed();
		else if (ev.type == Notes::kKeyEvent) {
			const auto cause = PhoneMouse::KeyCause(ev.key == Notes::kEnter, ev.x, ev.y);
			ev.mouse = cause != PhoneMouse::Cause::kKeys;
			ev.click = cause == PhoneMouse::Cause::kClick;
		}
		std::lock_guard lk(g_lock);
		TellMouse();
		return g_notes->OnEvent(ev);
	}

	// once a frame, on the game thread: where the phone's cursor is on the page
	void OnFrame()
	{
		PhoneMouse::Frame();
		if (!g_api->IsShown(g_app)) return;
		Notes::Event ev;
		ev.type = Notes::kPointer;
		const bool      moved = PhoneMouse::Moved(ev.x, ev.y);
		std::lock_guard lk(g_lock);
		TellMouse();
		if (moved) g_notes->OnEvent(ev);
	}

	// a save stores the input layers: ours must not be saved with the controls off; a load leaves write mode
	class SaveLoadSink : public RE::BSTEventSink<RE::SaveLoadEvent>
	{
	public:
		RE::BSEventNotifyControl ProcessEvent(const RE::SaveLoadEvent& a_event, RE::BSTEventSource<RE::SaveLoadEvent>*) override
		{
			using Op = RE::SaveLoadEvent::OpType;
			using St = RE::SaveLoadEvent::Status;
			const auto op = a_event.opType;
			const bool load = op == Op::kLoadMostRecent || op == Op::kQuickload || op == Op::kLoad || op == Op::kLoadNamedFile;
			const bool save = op == Op::kAutosave || op == Op::kQuicksave || op == Op::kManualSave || op == Op::kExitSaveToMainMenu ||
			                  op == Op::kExitSaveToDesktop;
			if (save) {
				if (a_event.status == St::kBegin && g_blocked) {
					BlockGame(false);
					g_openedForSave = true;
				} else if (a_event.status != St::kBegin && g_openedForSave) {
					g_openedForSave = false;
					if (WinInput::Capturing()) BlockGame(true);
				}
			} else if (load) {
				if (a_event.status == St::kBegin) {
					std::lock_guard lk(g_lock);
					if (g_notes) g_notes->OnGameLoad();
				} else if (a_event.status == St::kLoadSucceeded) {
					// the loaded save may hold our layer with the controls off
					BlockGame(false, true);
				}
			}
			return RE::BSEventNotifyControl::kContinue;
		}
	};
	SaveLoadSink g_saveLoadSink;

	void OnMessage(SFSE::MessagingInterface::Message* a_msg)
	{
		if (!a_msg) return;
		if (a_msg->type == SFSE::MessagingInterface::kPostDataLoad) {
			if (auto* src = RE::SaveLoadEvent::GetEventSource()) {
				src->RegisterSink(&g_saveLoadSink);
				REX::INFO("saveload: listening");
			}
			return;
		}
		if (a_msg->type != SFSE::MessagingInterface::kPostLoad) return;
		const auto phone = REX::W32::GetModuleHandleW(L"PhoneTest.dll");
		const auto get = phone ? reinterpret_cast<StarPhone_GetAPI_t>(REX::W32::GetProcAddress(phone, "StarPhone_GetAPI")) : nullptr;
		g_api = get ? get(STARPHONE_API_VERSION) : nullptr;
		if (!g_api || !HAS(Subscribe)) {
			REX::WARN("StarPhone Pro Max not found (or too old): no notes app");
			g_api = nullptr;
			return;
		}
		WinInput::SetLog([](const std::string& a) { REX::INFO("{}", a); });

		StarPhoneAppDesc d{};
		d.size = sizeof(d);
		d.id = Notes::kAppId;
		d.name_zh = "日志";
		d.name_en = "Logbook";
		d.icon = 0xE70B;  // QuickNote (Segoe Fluent Icons)
		d.drain = 0.06f;
		d.dir = nullptr;
		d.on_event = OnEvent;
		d.flags = STARPHONE_APP_HAS_SETTINGS;
		g_app = g_api->RegisterApp(&d);
		if (g_app < 0) {
			REX::ERROR("the phone did not add the app (too many apps?)");
			return;
		}
		if (HAS(SetName)) g_api->SetName(g_app, "de", "Logbuch");
		REX::INFO("registered with the phone as app {}", g_app);

		g_host = new PhoneHost();  // lives as long as the game
		{
			std::lock_guard lk(g_lock);
			g_notes = new Notes::App(*g_host);
			g_notes->Start();
		}
		PhoneMouse::Install([](const std::string& a) { REX::INFO("{}", a); });
		if (const auto* tasks = SFSE::GetTaskInterface()) tasks->AddPermanentTask(OnFrame);
	}
}

SFSE_PLUGIN_LOAD(const SFSE::LoadInterface* a_sfse)
{
	SFSE::Init(a_sfse);
	if (const auto* msg = SFSE::GetMessagingInterface(); !msg || !msg->RegisterListener(OnMessage)) {
		REX::ERROR("could not register for SFSE messages");
	}
	return true;
}
