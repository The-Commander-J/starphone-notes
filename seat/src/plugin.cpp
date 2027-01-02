// StarPhone Seat (test build): keeps the eyes at seat height while StarPhone Pro Max is used sitting, and gives the arm a
// pose of its own there. Both are set in an app on the phone.
// The phone's own files stay as they are.
//
// The way the arm bones are found and posed comes from tuner.cpp of StarPhone Pro Max (Stevenzsc, GPL-3.0), where it
// makes the photo pose; addresses and layouts below were found by its author for Starfield 1.16.244. This plugin is
// GPL-3.0 as well.

#include "RE/Starfield.h"
#include "SFSE/SFSE.h"

#include "StarPhoneAPI.h"
#include "eyes.h"
#include "pose.h"
#include "tile.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <iterator>
#include <mutex>
#include <new>
#include <numbers>
#include <span>
#include <sstream>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace
{
	using Clock = std::chrono::steady_clock;
	using namespace std::chrono_literals;
	using Pose::Node;
	using Pose::Vec;

	constexpr const char* kStoreKey = "seat6";  // in the phone's store, per character
	constexpr const char* kRootName = "PhoneAnimObjectRoot";  // the phone's model root

	enum class Mode
	{
		kAuto,  // the seated pose while the game says the player uses a seat
		kOn,    // always (when the seat is not recognised)
		kOff,
	};

	Mode g_mode = Mode::kAuto;

	const StarPhoneAPI* g_phone = nullptr;
	int                 g_app = -1;

	// ---- small helpers ----

	bool SafeCopy(const void* a_src, void* a_dst, std::size_t a_size)
	{
		__try {
			std::memcpy(a_dst, a_src, a_size);
			return true;
		} __except (1) {
			return false;
		}
	}

	std::uintptr_t ReadPtr(std::uintptr_t a_addr)
	{
		std::uintptr_t v = 0;
		return (a_addr > 0x10000 && SafeCopy(reinterpret_cast<const void*>(a_addr), &v, sizeof(v))) ? v : 0;
	}

	template <class T>
	T ReadAt(std::uintptr_t a_addr)
	{
		T v{};
		SafeCopy(reinterpret_cast<const void*>(a_addr), &v, sizeof(v));
		return v;
	}

	Node& AsNode(RE::NiTransform& a_x) { return reinterpret_cast<Node&>(a_x); }

	const char* NameOf(RE::NiAVObject* a_obj)
	{
		const char* n = a_obj ? a_obj->name.c_str() : nullptr;
		return n && *n ? n : "(unnamed)";
	}

	bool MenuOpen(const char* a_name)
	{
		auto* ui = RE::UI::GetSingleton();
		return ui && ui->IsMenuOpen(RE::BSFixedString{ a_name });
	}

	// ---- the player's situation ----

	constexpr const char* kCameraNames[] = { "FirstPerson", "AutoVanity", "VATS", "IronSights", "PCTransition", "Tween", "Unk06",
		"Vehicle", "Flight", "ShipFarTravel", "ShipAction", "ShipTargeting", "ShipCombatOrbit", "FreeWalk", "FreeAdvanced", "FreeFly",
		"FreeTethered", "Dialogue", "WorkshopIsometric", "PhotoMode", "ThirdPerson", "Furniture", "Horse", "Bleedout" };
	static_assert(std::size(kCameraNames) == RE::CameraState::kTotal);

	struct Situation
	{
		bool          phoneOut = false;
		int           camera = -1;     // RE::CameraState, -1 unknown
		std::uint32_t current = 0;     // handles of the furniture being used (0: none)
		std::uint32_t occupied = 0;
		std::uint32_t state1 = 0;      // the actor's state bits, for the log only
		std::uint32_t state2 = 0;
		bool          shipHud = false;
		bool          pilot = false;   // at the controls of a ship
		bool          menu = false;    // a menu that needs the controls
		bool          bodyHidden = false;  // the game hides the 1st-person body (player +0x112A bit 4)

		bool operator==(const Situation&) const = default;

		bool Flying() const
		{
			return shipHud || pilot || (camera >= RE::CameraState::kFlight && camera <= RE::CameraState::kShipCombatOrbit);
		}
		// in the pilot's seat, seen from the cockpit
		bool Cockpit() const { return (pilot || shipHud) && camera == RE::CameraState::kFirstPerson; }
		bool Seated() const { return occupied != 0 || Flying(); }
		// neither sitting down (0x0800) nor standing up (0x1800); seen in the log of 0.2.0
		bool Settled() const { return occupied != 0 && !Flying() && (state2 & 0x1800) == 0x1000; }
	} g_now;

	bool AtTheControls()
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		auto* ship = player ? player->GetSpaceship() : nullptr;
		return ship && ship->GetSpaceshipPilot() == player;
	}

	Situation Look()
	{
		Situation s;
		if (g_phone) {
			StarPhoneState st{};
			st.size = sizeof(st);
			s.phoneOut = g_phone->GetState(&st) == 0 && st.phone_out;
		}
		if (auto* cam = RE::PlayerCamera::GetSingleton()) {
			for (int i = 0; i < int(RE::CameraState::kTotal); ++i) {
				if (cam->currentState && cam->QCameraEquals(RE::CameraState(i))) {
					s.camera = i;
					break;
				}
			}
		}
		if (auto* player = RE::PlayerCharacter::GetSingleton()) {
			const auto base = reinterpret_cast<std::uintptr_t>(player);
			if (const auto* process = player->currentProcess) {
				if (const auto high = reinterpret_cast<std::uintptr_t>(process->middleHigh)) {
					s.current = ReadAt<std::uint32_t>(high + offsetof(RE::MiddleHighProcessData, currentFurniture));
					s.occupied = ReadAt<std::uint32_t>(high + offsetof(RE::MiddleHighProcessData, occupiedFurniture));
				}
			}
			s.state1 = ReadAt<std::uint32_t>(base + 0xF8);
			s.state2 = ReadAt<std::uint32_t>(base + 0xFC);
			s.bodyHidden = (ReadAt<std::uint8_t>(base + 0x112A) & 0x10) != 0;
		}
		s.shipHud = MenuOpen("SpaceshipHudMenu");
		s.pilot = AtTheControls();
		// the ones StarPhone steps back for, too
		static const RE::BSFixedString menus[] = { "PauseMenu", "Console", "MessageBoxMenu", "LoadingMenu", "DataMenu", "InventoryMenu", "MainMenu", "PhotoModeMenu",
			"DialogueMenu", "BarterMenu", "ContainerMenu", "SpaceshipEditorMenu", "SleepWaitMenu", "PickpocketMenu", "LockpickingMenu", "SecurityMenu", "FavoritesMenu",
			"GalaxyStarMapMenu", "WorkshopMenu", "SkillsMenu", "StatusMenu", "LevelUpMenu", "BookMenu", "TerminalMenu", "MonocleMenu" };
		if (auto* ui = RE::UI::GetSingleton()) s.menu = std::ranges::any_of(menus, [&](const auto& m) { return ui->IsMenuOpen(m); });
		return s;
	}

	void LogSituation(const Situation& a_s)
	{
		REX::INFO("situation: phone {} | camera {} | furniture current {:08X} occupied {:08X} | state {:08X} {:08X} | ship HUD {} pilot {} menu {} | body hidden {} | flying {} seated {}",
			a_s.phoneOut ? "out" : "away", a_s.camera >= 0 ? kCameraNames[a_s.camera] : "?", a_s.current, a_s.occupied, a_s.state1,
			a_s.state2, a_s.shipHud, a_s.pilot, a_s.menu, a_s.bodyHidden, a_s.Flying(), a_s.Seated());
	}

	// ---- the phone's model: taken when the engine attaches it to the hand ----
	// ID 37953 +0x6B0 calls the AnimObject attach function (rdx = pointer to the model root). StarPhone hooks the same
	// call; the two hooks chain in either order.

	using Attach_t = bool (*)(void*, void**);
	Attach_t                      g_attachOrig = nullptr;
	std::mutex                    g_captureLock;
	RE::NiPointer<RE::NiAVObject> g_captured;
	std::atomic_int               g_attachLogged{ 0 };

	bool Attach_Hook(void* a_ctx, void** a_model)
	{
		const bool result = g_attachOrig(a_ctx, a_model);
		if (a_model && *a_model) {
			auto*       obj = static_cast<RE::NiAVObject*>(*a_model);
			const char* n = obj->name.c_str();
			const bool  phone = n && std::strcmp(n, kRootName) == 0;
			if (phone) {
				std::lock_guard lk(g_captureLock);
				g_captured = RE::NiPointer<RE::NiAVObject>(obj);
			}
			if (g_attachLogged < 30) {
				++g_attachLogged;
				REX::INFO("attach: '{}' to '{}'{}", NameOf(obj), NameOf(obj->parent), phone ? " (the phone)" : "");
			}
		}
		return result;
	}

	RE::NiPointer<RE::NiAVObject> PhoneModel()
	{
		std::lock_guard lk(g_captureLock);
		return g_captured && g_captured->parent ? g_captured : RE::NiPointer<RE::NiAVObject>{};
	}

	// children as the engine lays them out (CommonLibSF's NiNode::children is off for 1.16.244)
	RE::NiAVObject* const* Children(RE::NiAVObject* a_obj, std::uint16_t& a_count)
	{
		const auto base = reinterpret_cast<std::uintptr_t>(a_obj);
		a_count = *reinterpret_cast<const std::uint16_t*>(base + 0x142);
		return *reinterpret_cast<RE::NiAVObject* const* const*>(base + 0x138);
	}

	std::atomic_bool g_worldGone{ false };  // a load, or leaving: until a load succeeded

	RE::NiAVObject* FindByName(RE::NiAVObject* a_top, const char* a_name)
	{
		if (!a_top) return nullptr;
		// GetObjectByName is at vtable +0x1F0 for 1.16.244, not where CommonLibSF has it
		using fn_t = RE::NiAVObject* (*)(RE::NiAVObject*, const RE::BSFixedString*);
		const RE::BSFixedString name{ a_name };
		return reinterpret_cast<fn_t>((*reinterpret_cast<void***>(a_top))[0x1F0 / 8])(a_top, &name);
	}

	RE::NiAVObject* CameraRoot()
	{
		auto* cam = RE::PlayerCamera::GetSingleton();
		return cam && cam->cameraRoot ? cam->cameraRoot.get() : nullptr;
	}

	// ---- the player's own 1st-person skeleton ----
	// The player's 3D update (ID 102725) calls ID 102618 (actor, dt, root, camera, first person, ...) at +0x161 for the
	// 1st-person skeleton; the argument is its root. 0.2.0 searched the whole scene for the bone and took somebody else's.
	// StarPhone hooks the same call; the two chain in either order.

	using Update3D_t = void (*)(void*, float, void*, void*, char, char, std::uint8_t);
	Update3D_t                    g_update3DOrig = nullptr;
	void                          LowerCamera();
	void                          PlaceHeld();
	void                          CheckOwn();  // after the camera
	void                          HoldFocus();
	std::mutex                    g_rootLock;
	RE::NiPointer<RE::NiAVObject> g_root;
	std::atomic_uint32_t          g_rootUpdates{ 0 };

	bool InGameImage(std::uintptr_t a_addr)
	{
		static const auto base = reinterpret_cast<std::uintptr_t>(REX::W32::GetModuleHandleW(nullptr));
		static const auto size = ReadAt<std::uint32_t>(base + ReadAt<std::uint32_t>(base + 0x3C) + 0x50);  // SizeOfImage
		return a_addr >= base && a_addr < base + size;
	}

	// a scene object: its functions are the game's, its transform is a sane one
	RE::NiAVObject* AsObject(std::uintptr_t a_addr)
	{
		const auto vtbl = ReadPtr(a_addr);
		if (!InGameImage(vtbl) || !InGameImage(ReadPtr(vtbl + 0x1F0))) return nullptr;
		auto* const obj = reinterpret_cast<RE::NiAVObject*>(a_addr);
		const auto  x = ReadAt<Node>(reinterpret_cast<std::uintptr_t>(&obj->local));
		const float row = Pose::Dot(Pose::RotOf(x)[0], Pose::RotOf(x)[0]);
		return row > 0.9F && row < 1.1F && x.scale > 0.01F && x.scale < 100.0F ? obj : nullptr;
	}

	// a move straight down in the world, as the object's own transform needs it
	Pose::Offset Down(const RE::NiAVObject* a_obj, float a_drop)
	{
		Pose::Offset o;
		o.trans = { 0, 0, -a_drop };
		if (const auto* parent = a_obj->parent) {
			const auto& p = reinterpret_cast<const Node&>(parent->world);
			o.trans = Pose::Scale(Pose::Mul(Pose::RotOf(p), o.trans), 1.0F / (p.scale > 1e-6F ? p.scale : 1.0F));
		}
		return o;
	}

	void Update3D_Hook(void* a_actor, float a_dt, void* a_root, void* a_camera, char a_first, char a_flag, std::uint8_t a_7)
	{
		RE::NiAVObject* root = nullptr;
		if (a_first && !g_worldGone && a_actor == RE::PlayerCharacter::GetSingleton()) {
			const auto arg = reinterpret_cast<std::uintptr_t>(a_root);
			root = AsObject(arg);
			if (!root) root = AsObject(ReadPtr(arg));  // in case it is a pointer to the pointer
			static bool warned = false;
			if (!root && a_root && !warned) {
				warned = true;
				REX::WARN("root: the 1st-person update's argument is no scene object");
			}
		}
		if (root) {
			std::lock_guard lk(g_rootLock);
			if (root != g_root.get()) {
				g_root = RE::NiPointer<RE::NiAVObject>(root);
				REX::INFO("root: '{}' below '{}'", NameOf(root), root->parent ? NameOf(root->parent) : "nothing");
			}
		}
		g_update3DOrig(a_actor, a_dt, a_root, a_camera, a_first, a_flag, a_7);
		if (root) {
			++g_rootUpdates;
			LowerCamera();
			PlaceHeld();
		}
	}

	RE::NiPointer<RE::NiAVObject> Root()
	{
		std::lock_guard lk(g_rootLock);
		return g_root;
	}

	// ---- the eyes ----
	// The picture is drawn through the NiCamera below the camera's root. Its world transform is made again from
	// local * parent after the camera's update, so only its own local transform is changed: anything written to a world
	// transform, or to the root (as 0.3.0 did), does not last until the picture. Measured by the author of
	// starfield-headtracking (itsloopyo, MIT) for this version.

	std::mutex         g_cameraLock;
	const void*        g_cameraNode = nullptr;
	Pose::Shift        g_cameraShift;
	std::atomic<float> g_cameraDrop{ 0 };  // metres, from the task

	RE::NiAVObject* DrawnCamera()
	{
		auto* root = CameraRoot();
		if (!root) return nullptr;
		static const auto vtbl = RE::VTABLE::NiCamera[0].address();
		std::uint16_t     count = 0;
		auto* const*      kids = Children(root, count);
		for (std::uint16_t i = 0; kids && i < count && i < 16; ++i) {
			if (kids[i] && *reinterpret_cast<const std::uintptr_t*>(kids[i]) == vtbl) return kids[i];
		}
		return nullptr;
	}

	void LowerCamera()
	{
		auto* cam = RE::PlayerCamera::GetSingleton();
		if (g_worldGone || !cam || !cam->currentState) return;
		std::lock_guard lk(g_cameraLock);
		auto* node = DrawnCamera();
		if (!node) return;
		if (node != g_cameraNode) {
			g_cameraNode = node;
			g_cameraShift = {};
		}
		const float drop = cam->QCameraEquals(RE::CameraState::kFirstPerson) ? g_cameraDrop.load() : 0.0F;
		g_cameraShift.Set(AsNode(node->local), Down(node, drop).trans, drop != 0.0F);
	}

	// Where the renderer's own copy of the camera is, for the log: whether a change reaches the picture is seen there.
	// Address and layout from starfield-headtracking as well, for this one build only.
	bool RenderedEye(Vec& a_eye)
	{
		static const auto base = reinterpret_cast<std::uintptr_t>(REX::W32::GetModuleHandleW(nullptr));
		static const auto header = base + ReadAt<std::uint32_t>(base + 0x3C);
		static const bool known = ReadAt<std::uint32_t>(header + 0x08) == 0x6A1E0C18 && ReadAt<std::uint32_t>(header + 0x50) == 0x089C2000;
		const auto*       camera = DrawnCamera();
		if (!known || !camera) return false;
		const auto handle = ReadAt<std::uint32_t>(reinterpret_cast<std::uintptr_t>(camera) + 0x130) & 0xFFFFFF;
		const auto manager = ReadPtr(ReadPtr(base + 0x59750D0) + 0x108);
		const auto indices = manager ? ReadPtr(manager + 0x2C8) : 0;
		const auto data = manager ? ReadPtr(manager + 0x3C8) : 0;
		if (handle == 0xFFFFFF || !indices || !data) return false;
		const auto index = ReadAt<std::uint32_t>(indices + std::uintptr_t(handle) * 4);
		return SafeCopy(reinterpret_cast<const void*>(data + std::uintptr_t(index) * 0xA0), &a_eye, sizeof(a_eye));
	}

	using ViewUpdate_t = std::uintptr_t (*)(void*, void*, void*, void*);
	ViewUpdate_t g_stateOrig = nullptr;

	void DriveLook(void* a_state);

	std::uintptr_t State_Hook(void* a_1, void* a_2, void* a_3, void* a_4)
	{
		DriveLook(a_1);
		const auto r = g_stateOrig(a_1, a_2, a_3, a_4);
		LowerCamera();
		PlaceHeld();
		CheckOwn();
		HoldFocus();
		return r;
	}

	void LogTree(const char* a_label, RE::NiAVObject* a_top)
	{
		if (!a_top) {
			REX::INFO("search: {}: none", a_label);
			return;
		}
		std::uint16_t count = 0;
		auto* const*  kids = Children(a_top, count);
		std::string   names;
		for (std::uint16_t i = 0; kids && i < count && i < 30; ++i) names += std::string(" ") + NameOf(kids[i]);
		REX::INFO("search: {}: '{}' with {} children:{}", a_label, NameOf(a_top), count, names);
	}

	// ---- the hand in the cockpit ----
	// The player's body sits there, both hands at the controls and below the picture. Its left arm is led to the phone that
	// is held before the eyes. How a hand grips the phone (where the phone is on the wrist, how wrist and fingers are bent)
	// is taken from the player's own hand while standing with it, and kept by the phone for every character.

	struct Grip
	{
		Node                                          phone{};           // on the wrist
		Pose::Mat                                     wrist{}, fore{};   // turned against the bone above
		std::vector<std::pair<std::string, Pose::Mat>> fingers;
		bool                                          have = false;
	};
	constexpr const char* kGripKey = "grip1";

	// How the phone is held in the cockpit, as seen from the eyes at rest (right, ahead, up). It is how a hand holds it,
	// turned until the screen faces the eyes squarely: by 22 and 5 degrees, measured on the screen's lines in the player's
	// picture of 0.6.2. The model's origin is at the grip, so its middle has a place of its own.
	constexpr Pose::Mat           kHoldTurn{ { { -0.14861F, 0.60523F, 0.78205F }, { -0.15768F, 0.76621F, -0.62294F }, { -0.97624F, -0.21590F, -0.01843F } } };

	// The player's settings for the hand, in steps: away (5 mm), right (5 mm), up (5 mm) as the screen is seen, and how far
	// the elbow is out (5 degrees). At 0 the hand is where it is while standing.
	std::atomic_int g_handSteps[5]{};

	std::mutex         g_gripLock;
	Grip               g_grip;
	Node               g_phoneAt{};          // where the phone is held in the cockpit, in the world
	bool               g_phoneHeld = false;  // and whether that is known
	std::atomic<float> g_shown{ 0 };         // 0 .. 1, eased
	std::atomic<float> g_reachGap{ 0 };      // how far the hand stays from where it should be, at most
	std::atomic_uint32_t g_reached{ 0 };

	std::string GripText(const Grip& a_grip)
	{
		std::ostringstream out;
		out.imbue(std::locale::classic());
		out.precision(5);
		const auto turn = [&](const Pose::Mat& m) {
			for (const auto& row : m)
				for (float v : row) out << ' ' << v;
		};
		out << 1;
		turn(Pose::RotOf(a_grip.phone));
		for (float v : a_grip.phone.trans) out << ' ' << v;
		turn(a_grip.wrist);
		turn(a_grip.fore);
		out << ' ' << a_grip.fingers.size();
		for (const auto& [name, m] : a_grip.fingers) {
			out << ' ' << name;
			turn(m);
		}
		return out.str();
	}

	bool GripFrom(const std::string& a_text, Grip& a_grip)
	{
		std::istringstream in(a_text);
		in.imbue(std::locale::classic());
		const auto turn = [&](Pose::Mat& m) {
			for (auto& row : m)
				for (float& v : row) in >> v;
			m = Pose::Orthonormal(m);
		};
		Grip        g;
		Pose::Mat   m{};
		int         version = 0;
		std::size_t n = 0;
		in >> version;
		turn(m);
		Pose::SetRot(g.phone, m);
		for (float& v : g.phone.trans) in >> v;
		g.phone.scale = 1.0F;
		turn(g.wrist);
		turn(g.fore);
		if (!(in >> n) || version != 1 || n > 64) return false;
		for (std::size_t i = 0; i < n; ++i) {
			std::string name;
			in >> name;
			turn(m);
			g.fingers.emplace_back(name, m);
		}
		if (!in) return false;
		g.have = true;
		a_grip = std::move(g);
		return true;
	}

	// ---- the arm ----
	// The player has two skeletons with the same bone names: the body, composed by a pose component (BGSModelNode, skeleton
	// node +0x180), and the 1st-person one (Get3D(true)), which goes by its nodes. In a seat the second is what is seen
	// (0.5.0 moved both and worked; 0.4.1 moved the body alone and 0.5.2 hid only the body's right arm, and neither showed).
	// Component pointers are only used inside their own update.

	constexpr float kMoveStep = 0.01F;  // metres
	constexpr int   kTurnStep = 2;      // degrees
	constexpr float kNear = 3.0F;       // a skeleton further away than this from the eyes is somebody else's

	using Bones = std::array<Node, Pose::kBones>;

	struct Arm
	{
		std::uintptr_t    component = 0;
		RE::NiAVObject*   top = nullptr;             // the skeleton's own node
		RE::NiAVObject*   bone[Pose::kBones]{};      // clavicle to wrist
		int               index[Pose::kBones]{ -1, -1, -1, -1 };  // in the pose arrays
		std::uint32_t     entry[Pose::kBones]{};     // in the component's node map
		RE::NiAVObject*   holder = nullptr;          // the bone the phone hangs on
		Node              nodeLocal[Pose::kBones]{};  // the nodes' own transforms, while ours are in them
		Bones             rest{};                    // the animation's pose
		Node              written{};                 // our clavicle in the pose array
		bool              ours = false;
		bool              usable = false;            // it has the whole arm
		bool              player = false;            // one of the player's own
		std::string       name;                      // for the log
		Clock::time_point checked{}, updated{};
		std::uint32_t     updates = 0;
		Node              wristWas{}, wristIs{};     // relative to the eyes in the picture
		Node              phoneIs{};
		struct Finger
		{
			RE::NiAVObject* node = nullptr;
			int             index = -1;
			Pose::Mat       turn{};       // as it grips the phone
			Node            nodeLocal{};  // the node's own, while ours is in it
		};
		std::vector<Finger> fingers;       // only in the cockpit
		float               grip = 0;      // how much of the grip is in them
		bool                gripped = false;  // the nodes' own transforms have it

		const Finger* FingerOf(const RE::NiAVObject* a_node) const
		{
			const auto f = grip > 0.0F ? std::ranges::find(fingers, a_node, &Finger::node) : fingers.end();
			return f == fingers.end() ? nullptr : &*f;
		}
	};

	Node Bent(const Node& a_local, const Arm::Finger* a_finger, float a_weight)
	{
		if (!a_finger) return a_local;
		Node to = a_local;
		Pose::SetRot(to, a_finger->turn);
		return Pose::Blend(a_local, to, a_weight);
	}

	std::mutex           g_armLock;  // everything below; the hooks run on job threads
	std::vector<Arm>     g_arms;
	int                  g_armSteps[6]{};
	std::atomic_bool     g_hideRight{ true };
	RE::NiAVObject*      g_players[4]{};  // the player's skeletons: the 1st-person update's, 1st-person 3D, 3D, the phone's
	constexpr const char* kPlayersNames[] = { "1st-person update", "1st-person 3D", "3D", "found through the phone" };
	std::atomic<float>   g_weight{ 0 };
	std::atomic_bool     g_armLive{ false };
	std::atomic_uint32_t g_poseUpdates{ 0 };

	// +0x10 block, whose +0x08 -> +0x10 are the local and +0x10 -> +0x10 the composed transforms, +0x28 the parent indices
	// (u16); +0x78 bone count (u16); +0x18 / +0x20 count and entries { u16 index, node } of the nodes it feeds.
	struct Arrays
	{
		Node*          model = nullptr;
		std::uintptr_t parents = 0;
		int            count = 0;
	};

	Arrays ArraysOf(std::uintptr_t a_component)
	{
		Arrays     a;
		const auto block = ReadPtr(a_component + 0x10);
		if (!block) return a;
		a.count = ReadAt<std::uint16_t>(a_component + 0x78);
		if (a.count < 8 || a.count > 1024) return a;
		a.model = reinterpret_cast<Node*>(ReadPtr(ReadPtr(block + 0x10) + 0x10));
		a.parents = ReadPtr(block + 0x28);
		return a;
	}

	std::uintptr_t ComponentOf(const RE::NiAVObject* a_node)
	{
		return ReadPtr(reinterpret_cast<std::uintptr_t>(a_node) + 0x180);
	}

	// the phone's model on a bone, the newest one: every opening attaches another
	RE::NiAVObject* PhoneOn(RE::NiAVObject* a_bone)
	{
		if (!a_bone) return nullptr;
		std::uint16_t   count = 0;
		auto* const*    kids = Children(a_bone, count);
		RE::NiAVObject* found = nullptr;
		for (std::uint16_t i = 0; kids && i < count && i < 256; ++i) {
			if (kids[i] && std::strcmp(NameOf(kids[i]), kRootName) == 0) found = kids[i];
		}
		return found;
	}

	// The arm's bones in a component's node map. Only inside the component's own update: its nodes are alive there.
	void Examine(Arm& a_arm, const Arrays& a_arrays)  // g_armLock held
	{
		constexpr const char* kNames[Pose::kBones] = { "L_Clavicle", "L_Biceps", "L_Forearm", "L_Wrist" };
		const auto n = ReadAt<std::uint32_t>(a_arm.component + 0x18);
		const auto entries = ReadPtr(a_arm.component + 0x20);
		const bool hadPhone = a_arm.holder != nullptr, wasUsable = a_arm.usable, wasPlayer = a_arm.player;
		std::ranges::fill(a_arm.bone, nullptr);
		a_arm.holder = nullptr;
		a_arm.usable = false;
		if (!entries || n == 0 || n > 4096) return;
		const auto                 before = std::exchange(a_arm.fingers, {});
		std::lock_guard            lk(g_gripLock);
		for (std::uint32_t k = 0; k < n; ++k) {
			const int   i = ReadAt<std::uint16_t>(entries + std::uintptr_t(k) * 0x10);
			auto* const node = reinterpret_cast<RE::NiAVObject*>(ReadPtr(entries + std::uintptr_t(k) * 0x10 + 8));
			if (!node || i >= a_arrays.count) continue;
			const char* name = NameOf(node);
			if (g_grip.have && name[0] == 'L' && name[1] == '_') {
				if (const auto f = std::ranges::find_if(g_grip.fingers, [&](const auto& x) { return x.first == name; }); f != g_grip.fingers.end()) {
					const auto old = std::ranges::find(before, node, &Arm::Finger::node);
					a_arm.fingers.push_back({ node, i, f->second, old != before.end() && a_arm.gripped ? old->nodeLocal : AsNode(node->local) });
				}
			}
			for (int b = 0; b < Pose::kBones; ++b) {
				if (!a_arm.bone[b] && std::strcmp(name, kNames[b]) == 0) a_arm.bone[b] = node, a_arm.index[b] = i, a_arm.entry[b] = k;
			}
			if (std::strstr(name, "AnimObject") && PhoneOn(node)) a_arm.holder = node;
		}
		if (!std::ranges::all_of(a_arm.bone, [](auto* b) { return b != nullptr; })) return;
		a_arm.usable = a_arm.bone[0]->parent != nullptr;
		for (int b = 1; b < Pose::kBones; ++b) {
			const auto parent = ReadAt<std::uint16_t>(a_arrays.parents + std::uintptr_t(a_arm.index[b]) * 2);
			if (a_arm.bone[b]->parent != a_arm.bone[b - 1] || parent != a_arm.index[b - 1]) a_arm.usable = false;
		}

		a_arm.top = nullptr;
		int depth = 0;
		for (auto* p = a_arm.bone[0]->parent; p && depth < 32; p = p->parent, ++depth) {
			if (ComponentOf(p) == a_arm.component) {
				a_arm.top = p;
				break;
			}
		}
		a_arm.player = false;
		a_arm.name = "'" + std::string(NameOf(a_arm.top)) + "'";
		for (std::size_t i = 0; i < std::size(g_players); ++i) {
			if (a_arm.top && a_arm.top == g_players[i]) a_arm.player = true, a_arm.name += std::string(" (") + kPlayersNames[i] + ")";
		}
		if (hadPhone != (a_arm.holder != nullptr) || wasUsable != a_arm.usable || wasPlayer != a_arm.player || a_arm.updates == 0) {
			REX::INFO("arm: skeleton {} of the player's: {}, phone on {}, bones {} {} {} {}{}", a_arm.name, a_arm.player, a_arm.holder ? NameOf(a_arm.holder) : "none",
				a_arm.index[0], a_arm.index[1], a_arm.index[2], a_arm.index[3], a_arm.usable ? "" : ", not in one line");
		}
	}

	// The world transforms from a bone down, moved along with it. a_old: the parent's world transform before. The skeleton's
	// nodes keep their place relative to the parent as the component left it, their own local transforms can be old; the
	// phone and what is below it goes by its local ones.
	void MoveWorlds(const Arm& a_arm, const Bones& a_bones, RE::NiAVObject* a_obj, const Node& a_old, const void* a_nodeVtbl, int a_depth = 0)
	{
		if (!a_obj || !a_obj->parent || a_depth > 24) return;
		const Node was = AsNode(a_obj->world);
		const bool phone = std::strcmp(NameOf(a_obj), kRootName) == 0;
		const auto at = std::ranges::find(a_arm.bone, a_obj) - std::begin(a_arm.bone);
		const Node local = at < Pose::kBones ? a_bones[at] : phone ? AsNode(a_obj->local) : Bent(Pose::LocalOf(a_old, was), a_arm.FingerOf(a_obj), a_arm.grip);
		Pose::ComposeWorld(AsNode(a_obj->parent->world), local, AsNode(a_obj->world));
		if (!phone && *reinterpret_cast<const void* const*>(a_obj) != a_nodeVtbl) return;  // geometry has no child array
		std::uint16_t count = 0;
		auto* const*  kids = Children(a_obj, count);
		for (std::uint16_t i = 0; kids && i < count && i < 256; ++i) {
			if (!kids[i]) continue;
			if (phone) Pose::ComposeWorld(AsNode(a_obj->world), AsNode(kids[i]->local), AsNode(kids[i]->world));
			else MoveWorlds(a_arm, a_bones, kids[i], was, a_nodeVtbl, a_depth + 1);
		}
	}

	// world transforms from a bone down, all by the nodes' own local ones
	void WorldsFromLocals(RE::NiAVObject* a_obj, const void* a_nodeVtbl, int a_depth = 0)
	{
		if (!a_obj || !a_obj->parent || a_depth > 24) return;
		Pose::ComposeWorld(AsNode(a_obj->parent->world), AsNode(a_obj->local), AsNode(a_obj->world));
		if (*reinterpret_cast<const void* const*>(a_obj) != a_nodeVtbl) return;  // geometry has no child array
		std::uint16_t count = 0;
		auto* const*  kids = Children(a_obj, count);
		for (std::uint16_t i = 0; kids && i < count && i < 256; ++i) WorldsFromLocals(kids[i], a_nodeVtbl, a_depth + 1);
	}

	// the camera as the game has it, and as it is drawn
	bool EyesNow(Node& a_own, Node& a_drawn)
	{
		auto* camera = CameraRoot();
		if (!camera) return false;
		a_own = a_drawn = AsNode(camera->world);
		a_drawn.trans[2] -= g_cameraDrop;
		return true;
	}

	// The bones for the seat, blended with the animation's. The arm comes down with the eyes, and the
	// player's settings go on top.
	Bones Aim(const Bones& a_rest, const Node& a_parent, const Node& a_own, const Node& a_drawn, float a_weight)  // g_armLock held
	{
		Node clavicle{};
		Pose::ComposeWorld(a_parent, a_rest[0], clavicle);
		Bones from = a_rest;
		from[0] = Pose::LocalOf(a_own, clavicle);
		const float turn = kTurnStep * std::numbers::pi_v<float> / 180.0F;
		const auto* s = g_armSteps;
		Bones       out = Pose::Adjusted(from, { s[1] * kMoveStep, s[2] * kMoveStep, s[0] * kMoveStep }, { s[3] * turn, s[4] * turn, s[5] * turn });
		Pose::ComposeWorld(a_drawn, out[0], clavicle);
		out[0] = Pose::LocalOf(a_parent, clavicle);
		for (int b = 0; b < Pose::kBones; ++b) out[b] = Pose::Blend(a_rest[b], out[b], a_weight);
		return out;
	}

	// the arm with its hand at the phone, in the cockpit
	Bones Reach(const Arm& a_arm, const Node& a_above, float a_weight)  // g_armLock held
	{
		std::lock_guard lk(g_gripLock);
		Node            wrist{};
		Pose::SetRot(wrist, Pose::Mul(Pose::Transpose(Pose::RotOf(g_grip.phone)), Pose::RotOf(g_phoneAt)));
		wrist.scale = 1.0F;
		const Vec at = Pose::Sub(Pose::TransOf(g_phoneAt), Pose::Mul(Pose::Transpose(Pose::RotOf(wrist)), Pose::TransOf(g_grip.phone)));
		const Vec shift = Pose::Mul(Pose::Transpose(Pose::RotOf(g_phoneAt)), Pose::Mul(kHoldTurn, Vec{ g_handSteps[1] * 0.005F, g_handSteps[0] * 0.005F, g_handSteps[2] * 0.005F }));
		std::ranges::copy(Pose::Add(at, shift), wrist.trans);
		// the elbow goes down and out
		const float outward = g_handSteps[3] * 5 * std::numbers::pi_v<float> / 180.0F;
		const auto body = Pose::RotOf(AsNode(a_arm.top->world));
		const Vec  elbow = Pose::Add(Pose::Add(Pose::Scale(body[0], -std::sin(outward)), Pose::Scale(body[1], -0.1F)), Pose::Scale(body[2], -std::cos(outward)));
		float      gap = 0;
		Bones      out = Pose::Reach(a_arm.rest, a_above, wrist, g_grip.wrist, g_grip.fore, elbow, gap, Pose::Scale(body[1], g_handSteps[4] * 0.005F));
		if (a_weight >= 1.0F) g_reachGap = std::max(g_reachGap.load(), gap);
		++g_reached;
		for (int b = 0; b < Pose::kBones; ++b) out[b] = Pose::Blend(a_arm.rest[b], out[b], a_weight);
		return out;
	}

	RE::NiPointer<RE::NiAVObject> FirstPerson3D();
	RE::NiPointer<RE::NiAVObject> Body3D();

	// The body at the controls is not drawn in the 1st-person view (0.6.16: its hand was at the phone, and nothing was to be
	// seen). What is drawn there is the player's 1st-person model, and that one is switched off in the cockpit. While the
	// phone is out it is switched on and put onto the body, bone by bone, each time the body was posed.
	struct Mirror
	{
		struct Item
		{
			RE::NiAVObject* node = nullptr;
			RE::NiAVObject* from = nullptr;  // the body's bone of the same name
			Node            local{}, world{};  // as they were
			bool            right = false;  // the right arm
		};
		RE::NiPointer<RE::NiAVObject> first, body;
		std::vector<Item>             items;
		int                           switched = 0;  // how often it had to be switched on
		std::uint32_t                 copied = 0;
	};
	Mirror g_mirror;  // g_armLock

	// The renderer draws the 1st-person model with a view and a depth of its own. What belongs to that is marked on each
	// geometry and on each fade node (0x0008 the layer and its field of view, 0x1000 its depth), not in the scene graph, so
	// hanging the phone on the model is not enough. Found in OSF Animation (ozooma10, GPL-3.0), which does it for its props.
	RE::NiAVObject* AsKind(RE::NiAVObject* a_obj, int a_slot)  // NiObject's casts: 3 a node, 7 a fade node, 9 a geometry
	{
		using fn_t = RE::NiAVObject* (*)(RE::NiAVObject*);
		return reinterpret_cast<fn_t>((*reinterpret_cast<void***>(a_obj))[a_slot])(a_obj);
	}

	void MarkFirstPerson(RE::NiAVObject* a_top, std::uint16_t a_marks, const char* a_what)
	{
		using fn_t = void (*)(RE::NiAVObject*, std::uint16_t, bool);
		static const auto markGeometry = reinterpret_cast<fn_t>(REL::ID(147296).address());
		static const auto markFade = reinterpret_cast<fn_t>(REL::ID(126965).address());
		int               geometries = 0, fades = 0;
		const auto        walk = [&](auto&& a_self, RE::NiAVObject* a_obj, int a_depth) -> void {
			if (auto* geometry = AsKind(a_obj, 9)) {
				markGeometry(geometry, 0x0008, (a_marks & 0x0008) != 0);
				markGeometry(geometry, 0x1000, (a_marks & 0x1000) != 0);
				++geometries;
				return;
			}
			if (auto* fade = AsKind(a_obj, 7)) {
				markFade(fade, 0x0008, (a_marks & 0x0008) != 0);
				markFade(fade, 0x1000, (a_marks & 0x1000) != 0);
				++fades;
			}
			if (!AsKind(a_obj, 3) || a_depth > 16) return;
			std::uint16_t count = 0;
			auto* const*  kids = Children(a_obj, count);
			for (std::uint16_t i = 0; kids && i < count && i < 256; ++i) {
				if (kids[i]) a_self(a_self, kids[i], a_depth + 1);
			}
		};
		walk(walk, a_top, 0);
		REX::INFO("cockpit: layer marks {:04X} on the {}, {} geometries and {} fade nodes", a_marks, a_what, geometries, fades);
	}

	// The 1st-person model is always drawn over the body and the cockpit. Taking its marks away while it is live ended in an
	// access violation in the renderer (0.6.21, index -1 in a pass), so they stay as they are. The player's body is to be
	// seen in the cockpit without any other mod (the player says so, and its right hand is at the stick in the pictures),
	// so its own left arm is tried first, with the 1st-person model left off.
	struct Way
	{
		bool own;    // the body's own arm alone
		bool again;  // put on once more after the camera, and its meshes updated
	};
	constexpr Way           kWay{ true, true };  // found by the player with 0.6.23; the 1st-person model is no longer switched on
	constexpr std::uint16_t kBothMarks = 0x1008;
	std::atomic_bool        g_hudGone{ true };  // the ship's displays before the eyes go while the phone is out
	std::atomic_bool        g_hudAway{ false };  // now
	std::atomic_int         g_sharp{ 0 };  // depth of field while the phone is out in the cockpit: 0 as it is, 1 off

	// every node below, parents first
	void NodesBelow(RE::NiAVObject* a_top, std::vector<RE::NiAVObject*>& a_out, int a_depth = 0)
	{
		std::uint16_t count = 0;
		auto* const*  kids = Children(a_top, count);
		for (std::uint16_t i = 0; kids && i < count && i < 256; ++i) {
			if (!kids[i] || a_depth > 40 || a_out.size() >= 1024 || !AsKind(kids[i], 3)) continue;
			a_out.push_back(kids[i]);
			NodesBelow(kids[i], a_out, a_depth + 1);
		}
	}

	// what there is to draw, for the log: (h) hidden, by itself or by what it hangs on
	void LogMeshes(const char* a_what, RE::NiAVObject* a_top)
	{
		std::string s;
		int         n = 0;
		const auto  walk = [&](auto&& a_self, RE::NiAVObject* a_obj, bool a_hidden, int a_depth) -> void {
			a_hidden = a_hidden || (a_obj != a_top && (a_obj->flags & 1));
			if (AsKind(a_obj, 9)) {
				if (++n <= 60) s += std::format(" | {}{}", NameOf(a_obj), a_hidden ? " (h)" : "");
				return;
			}
			if (!AsKind(a_obj, 3) || a_depth > 40) return;
			std::uint16_t count = 0;
			auto* const*  kids = Children(a_obj, count);
			for (std::uint16_t i = 0; kids && i < count && i < 256; ++i) {
				if (kids[i]) a_self(a_self, kids[i], a_hidden, a_depth + 1);
			}
		};
		walk(walk, a_top, false, 0);
		REX::INFO("meshes: {} has {}{}", a_what, n, s);
	}

	void UpdateWorlds(RE::NiAVObject* a_obj);

	// the body's own left arm, as it was posed in this frame
	struct Own
	{
		struct Item
		{
			RE::NiAVObject* node = nullptr;
			Node            local{}, world{};
		};
		RE::NiPointer<RE::NiAVObject> body;
		std::vector<Item>             items;
		bool                          posed = false;
		float                         moved = 0;  // how far someone else had moved it until the camera was done
		std::uint32_t                 taken = 0, put = 0;
	};
	Own g_own;  // g_armLock

	void TakeOwn()  // g_armLock held
	{
		for (auto& i : g_own.items) i.local = AsNode(i.node->local), i.world = AsNode(i.node->world);
		g_own.posed = !g_own.items.empty();
		++g_own.taken;
	}

	void CheckOwn()
	{
		if (g_worldGone) return;
		std::unique_lock lk(g_armLock);
		if (!g_own.posed || !g_own.body) return;
		for (const auto& i : g_own.items) {
			const Vec off = Pose::Sub(Pose::TransOf(AsNode(i.node->world)), Pose::TransOf(i.world));
			g_own.moved = std::max(g_own.moved, std::sqrt(Pose::Dot(off, off)));
		}
		if (!kWay.again) return;
		for (const auto& i : g_own.items) AsNode(i.node->local) = i.local, AsNode(i.node->world) = i.world;
		++g_own.put;
		const auto body = g_own.body;
		lk.unlock();
		std::uint16_t count = 0;
		auto* const*  kids = Children(body.get(), count);
		for (std::uint16_t i = 0; kids && i < count && i < 256; ++i) {
			if (kids[i] && !(kids[i]->flags & 1) && std::strcmp(NameOf(kids[i]), "ExportScene") == 0) UpdateWorlds(kids[i]);
		}
	}

	void OwnTick(bool a_on)  // from the task
	{
		const auto      first = a_on ? FirstPerson3D() : RE::NiPointer<RE::NiAVObject>{};
		const auto      body = a_on ? Body3D() : RE::NiPointer<RE::NiAVObject>{};
		std::lock_guard lk(g_armLock);
		if (g_own.body && g_own.body.get() != body.get()) {
			REX::INFO("own arm: let go, posed {} times, put on again {} times, moved by others by {:.4f} at most", g_own.taken, g_own.put, g_own.moved);
			g_own = {};
		}
		if (!body || g_own.body) return;
		auto* const arm = FindByName(body.get(), "L_Clavicle");
		if (!arm) return;
		std::vector<RE::NiAVObject*> nodes{ arm };
		NodesBelow(arm, nodes);
		g_own.body = body;
		for (auto* n : nodes) {
			if (std::strcmp(NameOf(n), kRootName) != 0) g_own.items.push_back({ n, AsNode(n->local), AsNode(n->world) });
		}
		REX::INFO("own arm: {} nodes", g_own.items.size());
		LogMeshes("the body", body.get());
		if (first) LogMeshes("the 1st-person model", first.get());
	}

	void Switch(RE::NiAVObject* a_obj, bool a_on)
	{
		using fn_t = void (*)(RE::NiAVObject*, bool);
		reinterpret_cast<fn_t>((*reinterpret_cast<void***>(a_obj))[61])(a_obj, !a_on);  // SetAppCulled
	}

	std::string PartsOf(RE::NiAVObject* a_top)
	{
		std::uint16_t count = 0;
		auto* const*  kids = Children(a_top, count);
		std::string   s = std::format("{:X}:", a_top->flags);
		for (std::uint16_t i = 0; kids && i < count && i < 40; ++i) {
			if (kids[i]) s += std::format(" {}={:X}", NameOf(kids[i]), kids[i]->flags);
		}
		return s;
	}

	// where the phone's bone and the fingertips are on the wrist: should be the same in the hand and in the cockpit
	void LogHand(const char* a_what, RE::NiAVObject* a_top)
	{
		auto* wrist = FindByName(a_top, "L_Wrist");
		if (!wrist) return;
		std::string s;
		for (const char* name : { "L_AnimObject1", "L_Thumb2", "L_Index", "L_Index2", "L_Middle2", "L_Pinky2" }) {
			auto* n = FindByName(a_top, name);
			if (!n) continue;
			const Node on = Pose::LocalOf(AsNode(wrist->world), AsNode(n->world));
			s += std::format(" | {} {:.4f} {:.4f} {:.4f} own {:.4f} {:.4f} {:.4f}", name, on.trans[0], on.trans[1], on.trans[2], n->local.translate.x, n->local.translate.y, n->local.translate.z);
		}
		REX::INFO("hand: {}{}", a_what, s);
	}

	void CopyBody()  // g_armLock held
	{
		const Mirror::Item* shoulder = nullptr;  // the right upper arm: parents come first
		for (auto& i : g_mirror.items) {
			auto* parent = static_cast<RE::NiAVObject*>(i.node->parent);
			if (!parent) continue;
			if (i.right) {  // the whole arm shrinks into the shoulder; the body has its own
				if (!shoulder) shoulder = &i;
				Node world = AsNode((shoulder->from ? shoulder->from : shoulder->node)->world);
				world.scale = 0.001F;
				AsNode(i.node->world) = world;
				AsNode(i.node->local) = Pose::LocalOf(AsNode(parent->world), world);
				continue;
			}
			if (i.from) {
				AsNode(i.node->world) = AsNode(i.from->world);
				AsNode(i.node->local) = Pose::LocalOf(AsNode(parent->world), AsNode(i.from->world));
			} else {
				if (i.right) AsNode(i.node->local) = i.local;  // it may have been shrunk
				Pose::ComposeWorld(AsNode(parent->world), AsNode(i.node->local), AsNode(i.node->world));
			}
		}
		++g_mirror.copied;
	}

	// from the task
	void MirrorTick(bool a_on)
	{
		const auto      first = a_on ? FirstPerson3D() : RE::NiPointer<RE::NiAVObject>{};
		const auto      body = a_on ? Body3D() : RE::NiPointer<RE::NiAVObject>{};
		std::lock_guard lk(g_armLock);
		const bool      on = first && body && first.get() != body.get();
		if (g_mirror.first && (!on || first.get() != g_mirror.first.get() || body.get() != g_mirror.body.get())) {
			for (auto& i : g_mirror.items) AsNode(i.node->local) = i.local, AsNode(i.node->world) = i.world;
			if (g_mirror.switched) Switch(g_mirror.first.get(), false);
			REX::INFO("mirror: off, switched on {} times, copied {} times", g_mirror.switched, g_mirror.copied);
			g_mirror = {};
		}
		if (!on) return;
		if (!g_mirror.first) {
			auto* wrist = FindByName(first.get(), "L_Wrist");
			auto* other = FindByName(body.get(), "L_Wrist");
			if (!wrist || !other) return;
			const auto kind = [](const RE::NiAVObject* a_n) { return *reinterpret_cast<const void* const*>(a_n); };
			const void* kinds[] = { kind(wrist), kind(first.get()), kind(other), kind(body.get()) };
			std::vector<RE::NiAVObject*> ours, theirs;
			const auto walk = [&](auto&& a_self, RE::NiAVObject* a_obj, std::vector<RE::NiAVObject*>& a_out, int a_depth) -> void {
				std::uint16_t count = 0;
				auto* const*  kids = Children(a_obj, count);
				for (std::uint16_t i = 0; kids && i < count && i < 256; ++i) {
					auto* k = kids[i];
					if (!k || a_depth > 40 || a_out.size() >= 1024 || std::ranges::find(kinds, kind(k)) == std::end(kinds)) continue;
					const char* name = NameOf(k);
					if (std::strcmp(name, kRootName) == 0 || std::strcmp(name, "ExportScene") == 0 || std::strcmp(name, "HumanExportRoot") == 0) continue;
					a_out.push_back(k);  // parents come first
					a_self(a_self, k, a_out, a_depth + 1);
				}
			};
			walk(walk, first.get(), ours, 0);
			walk(walk, body.get(), theirs, 0);
			std::size_t same = 0;
			for (auto* n : ours) {
				const auto f = std::ranges::find_if(theirs, [&](auto* o) { return std::strcmp(NameOf(o), NameOf(n)) == 0; });
				g_mirror.items.push_back({ n, f == theirs.end() ? nullptr : *f, AsNode(n->local), AsNode(n->world) });
				for (const RE::NiAVObject* up = n; up && up != first.get(); up = static_cast<const RE::NiAVObject*>(up->parent)) {
					if (std::strcmp(NameOf(const_cast<RE::NiAVObject*>(up)), "R_Biceps") == 0) g_mirror.items.back().right = true;
				}
				same += f != theirs.end();
			}
			g_mirror.first = first;
			g_mirror.body = body;
			REX::INFO("mirror: {} bones of the 1st-person model, {} of the body, {} the same, {} in the right arm", ours.size(), theirs.size(), same,
				std::ranges::count_if(g_mirror.items, [](const auto& i) { return i.right; }));
			REX::INFO("mirror: 1st person {}", PartsOf(first.get()));
			REX::INFO("mirror: body {}", PartsOf(body.get()));
			CopyBody();
		}
		if (first->flags & 1) {
			Switch(first.get(), true);
			if (++g_mirror.switched <= 3) REX::INFO("mirror: switched on, now {:X}", first->flags);
		}
	}

	// how much of the left arm is at the phone
	float ReachWeight(const Arm& a_arm)
	{
		if (!a_arm.top || a_arm.top != g_players[2]) return 0.0F;
		std::lock_guard lk(g_gripLock);
		return g_phoneHeld && g_grip.have ? std::min(1.0F, g_shown * 1.5F) : 0.0F;
	}

	// right after the component computed
	void PoseArm(Arm& a_arm, const Arrays& a_arrays)  // g_armLock held
	{
		static std::uint16_t parent[1024];
		static int           depth[1024];
		static Node          was[1024];
		if (!SafeCopy(reinterpret_cast<const void*>(a_arrays.parents), parent, std::size_t(a_arrays.count) * 2)) return;
		Node*     model = a_arrays.model;
		const int top = a_arm.index[0];
		if (parent[top] >= a_arrays.count) return;

		// what is in the array is still ours when the component had nothing to compute
		const bool still = a_arm.ours && std::memcmp(&model[top], &a_arm.written, sizeof(Node)) == 0;
		if (!still) {
			for (int b = 0; b < Pose::kBones; ++b) a_arm.rest[b] = Pose::LocalOf(model[parent[a_arm.index[b]]], model[a_arm.index[b]]);
		}

		Node own, drawn;
		if (!EyesNow(own, drawn)) return;
		const Node above = AsNode(a_arm.bone[0]->parent->world);
		const auto wrist = [&](const Bones& a_bones) {
			Node w = above, n{};
			for (const auto& b : a_bones) Pose::ComposeWorld(w, b, n), w = n;
			return w;
		};
		Node clavicle{};
		Pose::ComposeWorld(above, a_arm.rest[0], clavicle);
		a_arm.wristWas = a_arm.wristIs = Pose::LocalOf(drawn, wrist(a_arm.rest));

		const Vec   off = Pose::Sub(Pose::TransOf(clavicle), Pose::TransOf(own));
		const float reach = ReachWeight(a_arm);
		const float weight = reach > 0.0F ? reach : Pose::Dot(off, off) < kNear * kNear ? g_weight.load() : 0.0F;
		a_arm.grip = reach;
		if (weight > 0.0F || still) {
			const Bones bones = reach > 0.0F ? Reach(a_arm, above, reach) : weight > 0.0F ? Aim(a_arm.rest, above, own, drawn, weight) : a_arm.rest;
			int         deepest = 0;
			for (int i = 0; i < a_arrays.count; ++i) {
				depth[i] = -1;
				was[i] = model[i];
				for (int j = i, d = 0; j < a_arrays.count && d < 64; j = parent[j], ++d) {
					if (j == top) {
						depth[i] = d;
						deepest = std::max(deepest, d);
						break;
					}
				}
			}
			// parents first: the arrays are not in that order
			for (int d = 0; d <= deepest; ++d) {
				for (int i = 0; i < a_arrays.count; ++i) {
					if (depth[i] != d) continue;
					const auto at = std::ranges::find(a_arm.index, i) - std::begin(a_arm.index);
					const auto finger = reach > 0.0F ? std::ranges::find(a_arm.fingers, i, &Arm::Finger::index) : a_arm.fingers.end();
					Pose::ComposeWorld(model[parent[i]], at < Pose::kBones ? bones[at] :
						Bent(Pose::LocalOf(was[parent[i]], was[i]), finger == a_arm.fingers.end() ? nullptr : &*finger, reach), model[i]);
				}
			}
			MoveWorlds(a_arm, bones, a_arm.bone[0], above, *reinterpret_cast<const void* const*>(a_arm.bone[0]));
			// the nodes' own transforms too: in some frames the skeleton is updated from them instead
			for (int b = 0; b < Pose::kBones; ++b) {
				auto& local = AsNode(a_arm.bone[b]->local);
				if (!a_arm.ours) a_arm.nodeLocal[b] = local;
				local = weight > 0.0F ? bones[b] : a_arm.nodeLocal[b];
			}
			if (reach > 0.0F || a_arm.gripped) {
				for (auto& f : a_arm.fingers) {
					auto& local = AsNode(f.node->local);
					if (!a_arm.gripped) f.nodeLocal = local;
					local = Bent(f.nodeLocal, &f, reach);
				}
				a_arm.gripped = reach > 0.0F;
			}
			a_arm.written = model[top];
			a_arm.ours = weight > 0.0F;
			a_arm.wristIs = Pose::LocalOf(drawn, AsNode(a_arm.bone[3]->world));
		} else if (a_arm.ours) {
			for (int b = 0; b < Pose::kBones; ++b) AsNode(a_arm.bone[b]->local) = a_arm.nodeLocal[b];
			if (a_arm.gripped) {
				for (auto& f : a_arm.fingers) AsNode(f.node->local) = f.nodeLocal;
			}
			a_arm.gripped = false;
			a_arm.ours = false;
		}
		if (g_mirror.body && g_mirror.body.get() == a_arm.top) CopyBody();
		if (g_own.body && g_own.body.get() == a_arm.top) TakeOwn();
		if (auto* phone = PhoneOn(a_arm.holder)) {
			Node world{};
			Pose::ComposeWorld(AsNode(a_arm.holder->world), AsNode(phone->local), world);
			a_arm.phoneIs = Pose::LocalOf(drawn, world);
		}
	}

	// the component's update, vtable +0x10; it runs for every skeleton in the scene
	using PoseUpdate_t = std::uintptr_t (*)(void*, void*, void*, void*);
	PoseUpdate_t g_poseOrig = nullptr;

	void AfterPose(std::uintptr_t a_component)
	{
		const auto entries = ReadPtr(a_component + 0x20);
		const auto first = entries ? ReadPtr(entries + 8) : 0;
		auto*      camera = CameraRoot();
		if (!first || !camera) return;
		const Vec d = Pose::Sub(Pose::TransOf(AsNode(reinterpret_cast<RE::NiAVObject*>(first)->world)), Pose::TransOf(AsNode(camera->world)));

		std::lock_guard lk(g_armLock);
		auto            arm = std::ranges::find(g_arms, a_component, &Arm::component);
		if (arm == g_arms.end()) {
			const bool player = std::ranges::any_of(g_players, [&](const auto* p) { return p && ComponentOf(p) == a_component; });
			if (!player && (Pose::Dot(d, d) > kNear * kNear || g_arms.size() >= 256)) return;
			arm = g_arms.emplace(g_arms.end());
			arm->component = a_component;
		}
		const auto a = ArraysOf(a_component);
		if (!a.model || !a.parents) return;
		const auto now = Clock::now();
		const bool moved = arm->usable && !std::ranges::equal(arm->entry, arm->bone, [&](std::uint32_t k, const RE::NiAVObject* b) {
			return ReadPtr(entries + std::uintptr_t(k) * 0x10 + 8) == reinterpret_cast<std::uintptr_t>(b);
		});
		if (moved) arm->ours = arm->gripped = false;
		if (moved || now - arm->checked > (arm->usable ? 250ms : 1000ms)) {
			arm->checked = now;
			Examine(*arm, a);
		}
		++arm->updates;
		arm->updated = now;
		if (!arm->usable || !(arm->player || arm->holder || arm->ours)) return;
		++g_poseUpdates;
		PoseArm(*arm, a);
	}

	std::uintptr_t PoseUpdate_Hook(void* a_component, void* a_2, void* a_3, void* a_4)
	{
		const auto r = g_poseOrig(a_component, a_2, a_3, a_4);
		if (g_armLive && !g_worldGone) AfterPose(reinterpret_cast<std::uintptr_t>(a_component));
		return r;
	}

	bool PatchSlot(void** a_slot, void* a_new, void*& a_old)
	{
		std::uint32_t was = 0;
		if (!REX::W32::VirtualProtect(a_slot, sizeof(void*), REX::W32::PAGE_EXECUTE_READWRITE, &was)) return false;
		a_old = *a_slot;
		*a_slot = a_new;
		REX::W32::VirtualProtect(a_slot, sizeof(void*), was, &was);
		return true;
	}

	// ---- the player's skeletons, from the task ----

	RE::NiPointer<RE::NiAVObject> FirstPerson3D()
	{
		RE::NiPointer<RE::NiAVObject> root;
		auto*                         player = RE::PlayerCharacter::GetSingleton();
		// TESObjectREFR::Get3D(first person), slot 0xAB; found by ozooma10 (OSF Animation) for this version
		static const auto known = REL::ID(452447).address();
		if (!player || *reinterpret_cast<const std::uintptr_t*>(player) != known) return root;
		using fn_t = RE::NiPointer<RE::NiAVObject>* (*)(RE::TESObjectREFR*, RE::NiPointer<RE::NiAVObject>*, bool);
		reinterpret_cast<fn_t>((*reinterpret_cast<void***>(player))[0xAB])(player, &root, true);
		return root;
	}

	RE::NiPointer<RE::NiAVObject> Ref3D(RE::TESObjectREFR* a_ref)
	{
		if (!a_ref) return {};
		const auto guard = a_ref->loadedData.LockRead();
		const auto* data = *guard;
		return data && data->data3D ? RE::NiPointer<RE::NiAVObject>(data->data3D.get()) : RE::NiPointer<RE::NiAVObject>{};
	}

	RE::NiPointer<RE::NiAVObject> Body3D() { return Ref3D(RE::PlayerCharacter::GetSingleton()); }

	RE::NiAVObject* TopOf(RE::NiAVObject* a_obj)
	{
		for (int depth = 0; a_obj && a_obj->parent && depth < 64; ++depth) a_obj = a_obj->parent;
		return a_obj;
	}

	std::string PathOf(RE::NiAVObject* a_obj)
	{
		std::string path = NameOf(a_obj);
		int         depth = 0;
		for (auto* p = a_obj->parent; p && depth < 24; p = p->parent, ++depth) path += std::string(ComponentOf(p) ? " < *" : " < ") + NameOf(p);
		return path;
	}

	// a skeleton without a pose component, or whose component does not run: its nodes are what is drawn
	struct Plain
	{
		RE::NiPointer<RE::NiAVObject> wrist;
		Pose::Track                   track[Pose::kBones];
		Pose::Track                   right;  // the right clavicle
		bool                          rightLogged = false;
		Node                          wristIs{};  // relative to the eyes in the picture, for the log
		bool                          posed = false;
	};
	Plain g_plain[std::size(g_players)];  // the task's

	void FindSkeletons()
	{
		static Clock::time_point next{}, search{};
		static int               searches = 0;
		const auto               now = Clock::now();
		if (now < next) return;
		if (now - next > 2s) searches = 0, search = now + 1s;  // just taken out: the model needs a moment
		next = now + 200ms;

		const RE::NiPointer<RE::NiAVObject> roots[3] = { Root(), FirstPerson3D(), Body3D() };
		RE::NiAVObject*                     holder = nullptr;
		if (const auto model = PhoneModel()) {
			holder = model.get();
		} else if (now >= search && searches < 4) {
			++searches;
			search = now + 2s;
			auto* camera = CameraRoot();
			for (auto* from : { roots[0].get(), roots[1].get(), roots[2].get(), TopOf(roots[2].get()), TopOf(camera) }) {
				if (!holder) holder = FindByName(from, kRootName);
			}
			if (!holder) {
				REX::WARN("search: the phone's model is in none of the known scenes");
				if (searches == 1) {
					LogTree("1st-person 3D", roots[1].get());
					LogTree("3D", roots[2].get());
					LogTree("3D scene", TopOf(roots[2].get()));
					LogTree("camera scene", TopOf(camera));
				}
			}
		}
		if (holder) {
			static const void* logged = nullptr;
			if (logged != holder) {
				logged = holder;
				REX::INFO("search: the phone hangs on {} (* has a pose component)", PathOf(holder));
			}
			while (holder && !ComponentOf(holder)) holder = holder->parent;
		}

		std::lock_guard lk(g_armLock);
		for (int i = 0; i < 3; ++i) {
			if (g_players[i] != roots[i].get()) REX::INFO("search: {} is {}", kPlayersNames[i], roots[i] ? PathOf(roots[i].get()) : "none");
			g_players[i] = roots[i].get();
		}
		if (holder) g_players[3] = holder;
	}

	// The game holds the right arm where it belongs while standing, so the lowered eyes see it hang in the air. It shrinks
	// to a point behind the eyes. a_away: 0 puts it back.
	void HideRight(Plain& a_plain, RE::NiAVObject* a_chest, const Node& a_drawn, float a_away)
	{
		RE::NiAVObject* right = nullptr;
		std::uint16_t   count = 0;
		auto* const*    kids = Children(a_chest, count);
		for (std::uint16_t i = 0; kids && i < count && i < 256; ++i) {
			if (kids[i] && std::strcmp(NameOf(kids[i]), "R_Clavicle") == 0) right = kids[i];
		}
		if (!a_plain.rightLogged) {  // once for each skeleton and opening: 0.5.3 wrote it in every frame when there were two
			a_plain.rightLogged = true;
			REX::INFO("arm: right arm {} below '{}'", right ? "found" : "not found", NameOf(a_chest));
		}
		if (!right || (a_away <= 0.0F && !a_plain.right.have)) return;
		auto&       local = AsNode(right->local);
		const Node  rest = a_plain.right.Holds(local) ? a_plain.right.anim : local;
		Node        behind{}, world{};
		for (int i = 0; i < 3; ++i) behind.rot[i][i] = 1.0F;
		behind.scale = 1.0F;
		behind.trans[1] = -0.6F;  // right, forward, up
		behind.trans[2] = -0.3F;
		Pose::ComposeWorld(a_drawn, behind, world);
		const Node target = Pose::Shrunk(rest, Pose::LocalOf(AsNode(a_chest->world), world), a_away);
		Pose::Apply(local, a_plain.right, {}, {}, a_away > 0.0F ? 1.0F : 0.0F, &target);
		WorldsFromLocals(right, *reinterpret_cast<const void* const*>(right));
	}

	void PlainTick(bool a_out)
	{
		static Clock::time_point since{};  // taken out
		static bool              was = false;
		if (a_out && !was) since = Clock::now();
		was = a_out;
		if (!a_out && g_weight <= 0.0F && !g_armLive) return;
		const RE::NiPointer<RE::NiAVObject> roots[] = { Root(), FirstPerson3D(), Body3D() };
		const auto                          now = Clock::now();
		std::lock_guard lk(g_armLock);
		for (std::size_t i = 0; i < std::size(roots); ++i) {
			auto& plain = g_plain[i];
			auto* root = roots[i].get();
			bool  twice = false;
			for (std::size_t j = 0; j < i; ++j) twice = twice || roots[j].get() == root;
			const auto component = root ? ComponentOf(root) : 0;
			const bool runs = std::ranges::any_of(g_arms, [&](const Arm& a) { return a.component == component && a.usable && now - a.updated < 500ms; });
			// a component gets a moment to show that it runs
			const bool on = root && !twice && !runs && (!component || now - since > 1s);
			if (on && a_out && !plain.wrist) {
				auto* wrist = FindByName(root, "L_Wrist");
				if (!wrist) continue;
				plain.wrist = RE::NiPointer<RE::NiAVObject>(wrist);
				for (auto& t : plain.track) t = {};
				plain.right = {};
				plain.rightLogged = false;
			}
			if (!plain.wrist) continue;

			Arm   arm;
			auto* n = plain.wrist.get();
			for (int b = Pose::kBones - 1; b >= 0 && n; --b, n = n->parent) arm.bone[b] = n;
			Node own, drawn;
			if (!n || !EyesNow(own, drawn)) {
				plain.wrist.reset();
				continue;
			}
			Bones rest;
			for (int b = 0; b < Pose::kBones; ++b) {
				const auto& local = AsNode(arm.bone[b]->local);
				rest[b] = plain.track[b].Holds(local) ? plain.track[b].anim : local;
			}
			const Node  above = AsNode(n->world);
			const Vec   off = Pose::Sub(Pose::TransOf(above), Pose::TransOf(own));
			const float weight = on && Pose::Dot(off, off) < kNear * kNear ? g_weight.load() : 0.0F;
			const bool  had = plain.track[0].have;
			if (weight > 0.0F || had) {
				const Bones bones = weight > 0.0F ? Aim(rest, above, own, drawn, weight) : rest;
				for (int b = 0; b < Pose::kBones; ++b) Pose::Apply(AsNode(arm.bone[b]->local), plain.track[b], {}, {}, weight > 0.0F ? 1.0F : 0.0F, &bones[b]);
				if (!runs) MoveWorlds(arm, bones, arm.bone[0], above, *reinterpret_cast<const void* const*>(arm.bone[0]));
			}
			HideRight(plain, n, drawn, g_hideRight ? weight : 0.0F);
			plain.wristIs = Pose::LocalOf(drawn, AsNode(arm.bone[3]->world));
			plain.posed = weight > 0.0F;
			if (weight > 0.0F && !had) REX::INFO("arm: {} is posed through its nodes", kPlayersNames[i]);
			if (weight <= 0.0F && (!on || !a_out)) plain.wrist.reset();
		}
	}

	bool HaveArm()
	{
		std::lock_guard lk(g_armLock);
		const auto      now = Clock::now();
		return std::ranges::any_of(g_arms, [&](const Arm& a) { return a.usable && (a.player || a.holder) && now - a.updated < 1s; }) ||
		       std::ranges::any_of(g_plain, [](const Plain& p) { return bool(p.wrist); });
	}

	void ForgetArms(bool a_worldGone = false)
	{
		std::lock_guard lk(g_armLock);
		g_arms.clear();
		std::ranges::fill(g_players, nullptr);
		for (auto& p : g_plain) {
			if (a_worldGone) new (&p.wrist) RE::NiPointer<RE::NiAVObject>();
			else p.wrist.reset();
			for (auto& t : p.track) t = {};
			p.right = {};
		}
	}

	void LogArms()
	{
		std::lock_guard lk(g_armLock);
		const auto      text = [](const Node& a_n) { return std::format("{:.3f} {:.3f} {:.3f}", a_n.trans[0], a_n.trans[2], a_n.trans[1]); };
		for (auto& a : g_arms) {
			if (!a.usable || !(a.player || a.holder)) continue;
			REX::INFO("  arm {}: hand right/up/away {} -> {} | phone {} | posed {} | updates {}", a.name, text(a.wristWas), text(a.wristIs),
				a.holder ? text(a.phoneIs) : "none", a.ours, std::exchange(a.updates, 1));
		}
		for (std::size_t i = 0; i < std::size(g_plain); ++i) {
			if (g_plain[i].wrist) REX::INFO("  nodes of {}: hand right/up/away {} | posed {} | right arm hidden {}", kPlayersNames[i], text(g_plain[i].wristIs), g_plain[i].posed, g_plain[i].right.have);
		}
	}

	// ---- the settings app on the phone ----
	// Left / Right on a line changes it at once, so everything works with a controller alone. The values count steps, as
	// seen from the eyes.

	struct Line
	{
		const char* name;
		const char* sub;
		int         down, up;  // steps either way
	};
	constexpr int   kLineCount = 12;
	constexpr int   kHand = 7;  // from here on only in the cockpit
	constexpr int   kEyes = 6;  // the eyes' height; the lines before it are the arm's
	constexpr Line  kLines[kLineCount] = { { "Höhe", "runter / hoch", 120, 40 }, { "Seite", "links / rechts", 40, 40 }, { "Abstand", "näher / weiter weg", 40, 40 },
		 { "Neigung", "nach vorn / nach hinten", 45, 45 }, { "Drehung", "seitlich", 45, 45 }, { "Kippen", "im / gegen den Uhrzeigersinn", 45, 45 }, { "Blickhöhe", "runter / hoch", 30, 30 },
		 { "Hand: Abstand", "näher / weiter weg", 20, 20 }, { "Hand: Seite", "links / rechts", 20, 20 }, { "Hand: Höhe", "runter / hoch", 20, 20 }, { "Ellbogen: Seite", "nach innen / nach außen", 6, 18 },
		 { "Ellbogen: Tiefe", "zurück / nach vorn", 30, 20 } };
	constexpr float kEyesStep = 0.02F;
	constexpr int   kDefaults[kLineCount] = { -47, 0, 14, -4, 1, 0, 0 };  // found by trying in a seat
	int             g_seatSteps[kLineCount] = { -47, 0, 14, -4, 1, 0, 0 };
	constexpr int   kShipDefaults[kLineCount] = { -5, 0, 1, -3, 0, 0, 0, 0, 0, 0, 7, -12 };  // the same, in the cockpit
	int             g_shipSteps[kLineCount] = { -5, 0, 1, -3, 0, 0, 0, 0, 0, 0, 7, -12 };     // the pilot's seat has its own
	bool            g_inShip = false;  // which of the two is in use and on the page

	int*       Steps() { return g_inShip ? g_shipSteps : g_seatSteps; }
	const int* Defaults() { return g_inShip ? kShipDefaults : kDefaults; }

	Clock::time_point g_saveAt{};  // a change is written a second after the last one
	bool              g_contact = false;  // the arm was found
	bool              g_active = false;   // the pose is on it now: only then the lines can be changed

	std::atomic_bool  g_tileCheck{ false };  // Settings or our page closed: is the app still needed in the phone's list?
	std::atomic_bool  g_loaded = false;   // this character's settings were read

	Eyes::Level g_level;  // the task's

	std::string EyesText()
	{
		const int cm = int(std::lround(g_level.Drop() * 100.0F));
		if (!g_active) return "unverändert";
		return cm > 0 ? "um " + std::to_string(cm) + " cm gesenkt" : cm < 0 ? "um " + std::to_string(-cm) + " cm angehoben" : "unverändert";
	}

	// a line's value as the player reads it
	std::string ValueText(int a_line, int a_steps)
	{
		const std::string sign = a_steps < 0 ? "-" : a_steps > 0 ? "+" : "";
		const int         n = std::abs(a_steps);
		if (a_line >= kHand) return sign + (a_line == kHand + 3 ? std::to_string(n * 5) + "°" : std::to_string(n / 2) + (n % 2 ? ",5 cm" : " cm"));
		return sign + (a_line == kEyes ? std::to_string(n * 2) + " cm" : a_line < 3 ? std::to_string(n) + " cm" : std::to_string(n * kTurnStep) + "°");
	}

	std::string PageJson()
	{
		std::string p = R"({"id":"seat","title":"Sitzhaltung","blocks":[)";
		if (!g_inShip) {
			p += std::string(R"({"kv":["Arm",")") + (!g_loaded ? "Einstellungen werden gelesen" : !g_contact ? "nicht erfasst" : g_active ? "angepasst" : "unverändert") + R"("]},)";
			p += R"({"kv":["Blick",")" + EyesText() + R"("]},)";
			p += std::string(R"j({"choice":["Ausgeblendet (Standard)","Sichtbar"],"label":"Rechter Arm","to":"right:{i}","tabs":true,"selected":)j") + (g_hideRight ? "0" : "1") + "},";
			p += R"j({"choice":["Automatisch (Standard)","Immer","Aus"],"label":"Haltung anwenden","to":"mode:{i}","tabs":true,"selected":)j" +
			     std::to_string(int(g_mode)) + "},";
		}
		if (g_inShip) {
			p += std::string(R"j({"choice":["Ausgeblendet (Standard)","Sichtbar"],"label":"Cockpit-Anzeigen","to":"hud:{i}","tabs":true,"selected":)j") + (g_hudGone ? "0" : "1") + "},";
			p += R"j({"choice":["Unverändert","Aus"],"label":"Tiefenunschärfe","to":"sharp:{i}","tabs":true,"selected":)j" + std::to_string(g_sharp.load()) + "},";
		}
		int changed = g_inShip ? !g_hudGone : (g_mode != Mode::kAuto) + !g_hideRight;
		p += std::string(R"({"kv":["Werte für",")") + (g_inShip ? "Pilotensitz" : "Sitzplätze") + R"("]},)";
		for (int i : { kEyes, 0, 1, 2, 3, 4, 5, kHand, kHand + 1, kHand + 2, kHand + 3, kHand + 4 }) {
			if (!g_inShip && i >= kHand) continue;
			if (g_inShip && i == kEyes) continue;  // the pilot's eyes stay where they are
			const int  v = Steps()[i];
			const auto value = v == Defaults()[i] ? ValueText(i, v) + " (Standard)" : ValueText(i, v) + " (Standard " + ValueText(i, Defaults()[i]) + ")";
			changed += v != Defaults()[i];
			p += std::string(R"({"slider":")") + kLines[i].name + R"(","sub":")" + value + " · " + kLines[i].sub + R"(","to":"adj:)" + char('0' + i) +
			     R"(:{n}","min":)" + std::to_string(-kLines[i].down) + R"(,"max":)" + std::to_string(kLines[i].up) + R"(,"start":)" +
			     std::to_string(v) + "},";
		}
		p += R"({"link":"Auf Standard zurücksetzen","to":"reset","sub":")" +
		     (!changed ? std::string("Alles steht auf Standard") : changed == 1 ? std::string("Eine Einstellung weicht ab") : std::to_string(changed) + " Einstellungen weichen ab") + R"("},)";
		p += g_inShip ? R"({"note":"Gilt nur im Pilotensitz. Jede Änderung ist sofort zu sehen und wird behalten."}]})" :
		                R"({"note":"Automatisch hält den Blick auf Sitzhöhe und senkt das StarPhone mit."}]})";
		return p;
	}

	void ShowPage()
	{
		if (g_app >= 0) g_phone->SetPage(g_app, PageJson().c_str());
	}

	void TakeSteps()
	{
		std::lock_guard lk(g_armLock);
		for (int i = 0; i < kEyes; ++i) g_armSteps[i] = Steps()[i];
		for (int i = 0; i < 5; ++i) g_handSteps[i] = g_shipSteps[kHand + i];
	}

	// kept by the phone for the character being played
	void SavePose()
	{
		std::ostringstream out;
		Pose::Save(out, Pose::Hold{});  // no longer used; kept so that settings of 0.5.0 stay readable
		out << "mode " << int(g_mode) << "\nsteps";
		for (int i = 0; i < kHand; ++i) out << ' ' << g_seatSteps[i];
		out << "\nright " << int(g_hideRight.load()) << "\ncockpit";
		for (int i = 0; i < kHand; ++i) out << ' ' << g_shipSteps[i];
		out << "\nhand2";
		for (int i = kHand; i < kHand + 4; ++i) out << ' ' << g_shipSteps[i];
		out << "\nelbow " << g_shipSteps[kHand + 4] << "\nhud " << int(g_hudGone.load()) << '\n';
		std::string steps;
		for (int v : std::span(g_seatSteps, kHand)) steps += " " + std::to_string(v);
		std::string cockpit;
		for (int v : g_shipSteps) cockpit += " " + std::to_string(v);
		if (g_phone->StoreSet(g_app, STARPHONE_STORE_CHARACTER, kStoreKey, out.str().c_str()) == 0) REX::INFO("pose: saved, steps{}, cockpit{}", steps, cockpit);
		else REX::ERROR("pose: the phone did not save it");
	}

	void LoadPose()
	{
		Pose::Hold    hold;
		int           mode = 0, hide = 1, steps[kLineCount]{}, ship[kLineCount]{};
		std::ranges::copy(kDefaults, steps);
		std::ranges::copy(kShipDefaults, ship);
		char          text[8192]{};
		if (g_phone->StoreGet(g_app, STARPHONE_STORE_CHARACTER, kStoreKey, text, sizeof(text)) < 0) {
			REX::INFO("pose: none saved for this character, starting with the defaults");
		} else {
			std::istringstream in(text);
			std::string        tag;
			bool               good = Pose::Load(in, hold) && (in >> tag >> mode) && tag == "mode" && mode >= 0 && mode <= 2 && (in >> tag) && tag == "steps";
			for (int i = 0; good && i < kHand; ++i) {
				good = bool(in >> steps[i]);
				steps[i] = std::clamp(steps[i], -kLines[i].down, kLines[i].up);
			}
			if (!(in >> tag >> hide) || tag != "right") hide = 1;  // not there before 0.5.2
			bool cockpit = bool(in >> tag) && tag == "cockpit";   // "ship" up to 0.6.12, from another place
			for (int i = 0; cockpit && i < kHand; ++i) cockpit = bool(in >> ship[i]);
			bool hand = cockpit && (in >> tag) && tag == "hand2";  // "hand" in 0.6.18, by guess
			for (int i = kHand; hand && i < kHand + 4; ++i) hand = bool(in >> ship[i]);
			int  depth = kShipDefaults[kHand + 4], gone = 1;  // neither there before 0.6.24
			bool more = hand && (in >> tag >> depth) && tag == "elbow" && (in >> tag >> gone) && tag == "hud";
			g_hudGone = !more || gone != 0;
			ship[kHand + 4] = more ? depth : kShipDefaults[kHand + 4];
			for (int i = kHand; i < kLineCount; ++i) ship[i] = hand ? std::clamp(ship[i], -kLines[i].down, kLines[i].up) : kShipDefaults[i];
			for (int i = 0; i < kHand; ++i) ship[i] = cockpit ? std::clamp(ship[i], -kLines[i].down, kLines[i].up) : kShipDefaults[i];
			if (good) {
				REX::INFO("pose: loaded, mode {}, steps {} {} {} {} {} {} {}", mode, steps[0], steps[1], steps[2], steps[3], steps[4], steps[5], steps[6]);
			} else {
				REX::WARN("pose: what was saved could not be read, not used");
				mode = 0;
				std::ranges::copy(kDefaults, steps);
			}
		}
		g_mode = Mode(mode);
		g_hideRight = hide != 0;
		std::ranges::copy(steps, g_seatSteps);
		std::ranges::copy(ship, g_shipSteps);
		TakeSteps();
	}

	void SetLine(int a_line, int a_steps)
	{
		a_steps = std::clamp(a_steps, -kLines[a_line].down, kLines[a_line].up);
		if (a_steps == Steps()[a_line] || !g_loaded) return;
		Steps()[a_line] = a_steps;
		TakeSteps();
		g_saveAt = Clock::now() + 1s;
	}

	// "adj:<line>:..." -> line, else -1
	int LineOf(const std::string& a_target)
	{
		return a_target.size() >= 5 && a_target.starts_with("adj:") && a_target[4] >= '0' && a_target[4] < '0' + kLineCount ? a_target[4] - '0' : -1;
	}

	std::int32_t OnEvent(void*, const StarPhoneEvent* a_event)
	{
		const std::string target = a_event->target ? a_event->target : "";
		const int         line = LineOf(target);
		if (a_event->type == STARPHONE_EVENT_OPEN) {
			ShowPage();
		} else if (a_event->type == STARPHONE_EVENT_CLOSE) {
			g_tileCheck = true;
		} else if (a_event->type == STARPHONE_EVENT_KEY) {
			if (line < 0 || (a_event->key != STARPHONE_KEY_LEFT && a_event->key != STARPHONE_KEY_RIGHT)) return 0;
			// held down, a move gets faster after ten steps
			static int               run = 0, lastLine = -1;
			static Clock::time_point lastKey{};
			const int  by = a_event->key == STARPHONE_KEY_RIGHT ? 1 : -1;
			const auto now = Clock::now();
			run = line == lastLine && run * by >= 0 && now - lastKey < 300ms ? run + by : 0;
			lastLine = line;
			lastKey = now;
			SetLine(line, Steps()[line] + (line < 3 && std::abs(run) >= 10 ? 3 * by : by));
			ShowPage();
			return 1;
		} else if (a_event->type == STARPHONE_EVENT_LINK) {
			if (line >= 0 && target.size() > 6) {
				SetLine(line, std::atoi(target.c_str() + 6));
			} else if (!g_loaded) {
				// nothing can be changed before the settings were read
			} else if (target.starts_with("right:")) {
				g_hideRight = std::atoi(target.c_str() + 6) == 0;
				g_saveAt = Clock::now() + 1s;
			} else if (target.starts_with("hud:")) {
				g_hudGone = std::atoi(target.c_str() + 4) == 0;
				g_saveAt = Clock::now() + 1s;
			} else if (target.starts_with("sharp:")) {
				g_sharp = std::clamp(std::atoi(target.c_str() + 6), 0, 1);
				REX::INFO("app: depth of field way {}", g_sharp.load());
			} else if (target.starts_with("mode:")) {
				g_mode = Mode(std::clamp(std::atoi(target.c_str() + 5), 0, 2));
				g_saveAt = Clock::now() + 1s;
				REX::INFO("app: mode {}", int(g_mode));
			} else if (target == "reset") {
				std::copy_n(Defaults(), kLineCount, Steps());
				if (g_inShip) g_hudGone = true;
				if (!g_inShip) {  // the pilot's page does not show these
					g_mode = Mode::kAuto;
					g_hideRight = true;
				}
				TakeSteps();
				g_saveAt = Clock::now() + 1s;
			}
			ShowPage();
		}
		return 0;
	}

	// heights of everything, and where the hand is as seen from the eyes
	void LogCockpit();
	void DropHeld();
	void LogPlace(const char* a_when)
	{
		auto*      camera = CameraRoot();
		auto*      player = RE::PlayerCharacter::GetSingleton();
		const auto root = Root();
		if (!camera || !player) return;
		const Node& c = AsNode(camera->world);
		const auto  v = Pose::ViewOf(c);
		const float feet = player->data.location.z;
		Vec         drawn{};
		std::string picture = "?";
		if (RenderedEye(drawn)) picture = std::format("{:.3f} (off {:.3f} {:.3f})", drawn[2] - feet, drawn[0] - c.trans[0], drawn[1] - c.trans[1]);
		const auto* lens = DrawnCamera();
		REX::INFO("{}: eyes own {:.3f} seat {} lowered {:.3f} | camera node {} | in the picture {} | 1st-person root {} | look {:.2f} | arm weight {:.2f} | updates root {} pose {}",
			a_when, c.trans[2] - feet, g_level.HaveSeat() ? std::format("{:.3f}", g_level.Seat()) : "?", g_level.Drop(),
			lens ? std::format("{:.3f}", lens->world.translate.z - feet) : "none", picture,
			root ? std::format("{:.3f}", root->world.translate.z - feet) : "none", v.fwd[2], g_weight.load(), g_rootUpdates.exchange(0), g_poseUpdates.exchange(0));
		LogArms();
		if (g_now.Flying()) LogCockpit();
	}

	// ---- the height of the eyes, from the task ----

	bool g_levelStale = false;

	void EyesTick(float a_dt)
	{
		if (g_levelStale) {
			g_levelStale = false;
			g_level.Forget();
		}
		auto* camera = CameraRoot();
		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!camera || !player || g_now.camera != int(RE::CameraState::kFirstPerson)) {
			g_level.Update({ .dt = a_dt });  // no seat, no weight
			g_cameraDrop = 0.0F;
			LowerCamera();  // takes a shift out again, also in views that do not call the hooks
			return;
		}
		static float weight = 0, own = 0, away = 10;  // own: the player's setting, only while the phone is out
		away = g_now.phoneOut ? 0.0F : away + a_dt;
		// a little longer than the phone is out: the eyes come down slowly while it is put away
		const bool want = g_mode != Mode::kOff && ((g_now.phoneOut && (g_now.Settled() || g_mode == Mode::kOn)) || (g_now.Settled() && away < 2.5F));
		weight = std::clamp(weight + (want ? a_dt / 0.1F : -a_dt / 0.35F), 0.0F, 1.0F);

		own = std::clamp(own + (want && g_now.phoneOut ? a_dt : -a_dt) / 0.35F, 0.0F, 1.0F);

		const float feet = player->data.location.z;
		const Node& c = AsNode(camera->world);
		Eyes::Input in;
		in.phone = g_now.phoneOut;
		in.seated = g_now.Settled();
		in.weight = weight;
		in.raise = g_seatSteps[kEyes] * kEyesStep * own * own * (3.0F - 2.0F * own);
		in.eyes = c.trans[2] - feet;
		in.dt = a_dt;
		g_level.Update(in);
		g_cameraDrop = g_level.Drop();
		LowerCamera();
	}

	// ---- taking the phone out in the pilot's seat ----
	// The phone asks the game for ActionDataSlateOpen, and in the pilot's seat the game refuses it (log of 0.5.5); the
	// animation graph does not take the event there either (log of 0.6.0). So there is no arm to hold it. The phone is told
	// that it is out, and its model is held in front of the eyes from here, where the hand last held it.
	// How a model is made and put into the scene comes from OSF Animation (ozooma10, GPL-3.0): Clone3D of an item without a
	// requester, NiNode vtable slots 84 (attach) and 87 (detach), NiAVObject slot 73 (update).

	constexpr std::uint32_t kOpenAction = 0x0001901F, kCloseAction = 0x000222CD, kLenderItem = 0x0000000A;  // the digipick

	using Perform_t = bool (*)(void*);
	Perform_t                     g_performOrig = nullptr;
	std::atomic_bool              g_byUs{ false };  // the phone was taken out by our own means
	std::mutex                    g_heldLock;
	RE::NiPointer<RE::NiAVObject> g_held;  // the model we show
	constexpr Vec                 kHoldMiddle{ 0.036F, -0.064F, -0.122F };  // the middle, in the model
	constexpr Vec                 kHoldAt{ 0.0F, 0.22F, -0.015F };          // where the middle is held

	void AttachTo(RE::NiAVObject* a_parent, RE::NiAVObject* a_child)
	{
		using fn_t = void (*)(RE::NiAVObject*, RE::NiAVObject*, bool);
		reinterpret_cast<fn_t>((*reinterpret_cast<void***>(a_parent))[84])(a_parent, a_child, true);
	}

	void Detach(RE::NiAVObject* a_child)
	{
		auto* parent = static_cast<RE::NiAVObject*>(a_child->parent);
		using fn_t = void (*)(RE::NiAVObject*, RE::NiAVObject*);
		if (parent) reinterpret_cast<fn_t>((*reinterpret_cast<void***>(parent))[87])(parent, a_child);
	}

	void UpdateWorlds(RE::NiAVObject* a_obj)
	{
		alignas(16) std::uint8_t data[0x60]{};
		using fn_t = void* (*)(RE::NiAVObject*, void*);
		reinterpret_cast<fn_t>((*reinterpret_cast<void***>(a_obj))[73])(a_obj, data);
	}

	// A new copy of the phone's model. Only items can be copied this way and the phone has none, so one of the game's lends
	// itself: for this one call its model is the phone's.
	RE::NiPointer<RE::NiAVObject> MakeModel()
	{
		RE::NiPointer<RE::NiAVObject> model;
		auto* anio = RE::TESForm::LookupByEditorID<RE::TESObjectANIO>(RE::BSFixedString{ "AnimObjectStarPhone" });
		auto* form = RE::TESForm::LookupByID(kLenderItem);
		if (!anio || !form || !form->Is(RE::FormType::kMISC)) {
			REX::ERROR("cockpit: phone model {}, lender {}", anio ? "found" : "missing", form ? "of another kind" : "missing");
			return model;
		}
		auto*                   item = static_cast<RE::TESObjectMISC*>(form);
		const RE::BSFixedString own = item->model;
		REX::INFO("cockpit: making '{}' through {:08X} '{}'", anio->model.c_str(), kLenderItem, own.c_str());
		item->model = anio->model;
		item->Clone3D(nullptr, model);
		item->model = own;
		if (!model) {
			REX::ERROR("cockpit: no model was made");
		} else if (model->parent || !AsObject(reinterpret_cast<std::uintptr_t>(model.get()))) {
			REX::ERROR("cockpit: what was made is not a free scene object");
			model.reset();
		} else {
			std::uint16_t count = 0;
			auto* const*  kids = Children(model.get(), count);
			std::string   names;
			for (std::uint16_t i = 0; kids && i < count && i < 12; ++i) names += std::string(" ") + NameOf(kids[i]);
			REX::INFO("cockpit: made '{}' flags {:X} with{}", NameOf(model.get()), model->flags, names);
		}
		return model;
	}

	// take-off, landing, docking and grav jump: no phone then (one that is out already stays)
	std::atomic<const char*> g_busy{ nullptr };
	std::atomic<std::int64_t> g_busySince{ 0 };

	void SetBusy(const char* a_what, bool a_on)
	{
		g_busySince = Clock::now().time_since_epoch().count();
		g_busy = a_on ? a_what : nullptr;
	}

	const char* Busy()
	{
		// an end that never comes must not lock it for good
		const auto since = Clock::duration(Clock::now().time_since_epoch().count() - g_busySince.load());
		return since < 60s ? g_busy.load() : nullptr;
	}

	void ReadGrip();

	bool Perform_Hook(void* a_data)
	{
		const auto data = reinterpret_cast<std::uintptr_t>(a_data);
		auto*      player = RE::PlayerCharacter::GetSingleton();
		auto*      action = data ? *reinterpret_cast<RE::TESForm* const*>(data + 0x18) : nullptr;
		const auto id = action ? action->GetFormID() : 0;
		if ((id != kOpenAction && id != kCloseAction) || !player || *reinterpret_cast<void* const*>(data + 0x08) != player) return g_performOrig(a_data);

		const bool open = id == kOpenAction;
		if (!open && g_byUs) {
			REX::INFO("cockpit: put away");
			g_byUs = false;  // the model goes with the next frames
			return true;
		}
		const auto now = Look();
		const bool ok = g_performOrig(a_data);
		REX::INFO("action: {} -> {} (cockpit {})", open ? "open" : "close", ok, now.Cockpit());
		if (ok || !open || !now.Cockpit() || g_worldGone) return ok;
		if (const char* busy = Busy()) {
			REX::INFO("cockpit: not now, {}", busy);
			return false;
		}
		ReadGrip();
		LogCockpit();
		std::lock_guard lk(g_heldLock);
		if (!g_held) g_held = MakeModel();
		g_byUs = bool(g_held);
		return g_byUs;
	}

	// a load: the scene is gone or going, nothing in it is touched any more
	void DropHeld()
	{
		{
			std::lock_guard arms(g_armLock);
			new (&g_mirror.first) RE::NiPointer<RE::NiAVObject>();
			new (&g_mirror.body) RE::NiPointer<RE::NiAVObject>();
			g_mirror.items.clear();
			g_mirror.switched = 0;
			g_mirror.copied = 0;
			new (&g_own.body) RE::NiPointer<RE::NiAVObject>();
			g_own.items.clear();
			g_own.posed = false;
		}
		std::lock_guard lk(g_heldLock);
		new (&g_held) RE::NiPointer<RE::NiAVObject>();
		g_byUs = false;
	}

	constexpr std::uintptr_t kFreeYaw = 0xB8, kFreePitch = 0xBC, kFreeShare = 0xD0, kFreeBack = 0xDC;
	std::atomic_bool     g_looking{ false };    // the game's own free look is on
	std::atomic_uint32_t g_mouseMoves{ 0 }, g_stickMoves{ 0 }, g_kept{ 0 };  // for the log
	std::atomic<float> g_lag{ 0 };    // how far the eyes in the picture were from where the phone was held, at most
	Vec                g_placedEye{};

	// What the picture is drawn from. In the pilot's seat the camera's root turns with the stick and the camera below it
	// turns back (0.6.3 held the phone by the root: it swung away to the side with every turn of the ship).
	bool ViewNow(Node& a_view)
	{
		auto* root = CameraRoot();
		auto* camera = DrawnCamera();
		if (!root || !camera) return false;
		Node world{};
		Pose::ComposeWorld(AsNode(root->world), AsNode(camera->local), world);
		a_view = Pose::ViewNode(world);
		return true;
	}

	// The view at rest: what is drawn, without the player's looking around. The phone is held before that one, so one can
	// look past it.
	Node RestOf(const Node& a_view)
	{
		auto*      cam = RE::PlayerCamera::GetSingleton();
		const auto at = cam ? ReadPtr(reinterpret_cast<std::uintptr_t>(cam) + 0x188) : 0;
		if (!at) return a_view;
		const float share = ReadAt<float>(at + kFreeShare), yaw = ReadAt<float>(at + kFreeYaw), pitch = ReadAt<float>(at + kFreePitch);
		if (!(share > 0.0F && share <= 1.0F && std::abs(yaw) < 7.0F && std::abs(pitch) < 7.0F)) return a_view;
		return Pose::WithoutLook(a_view, yaw * share, pitch * share);
	}

	// Puts the model in front of the eyes. The view moves with every turn of the ship, so this has to happen after the
	// camera's update of the same frame; from the task it was a frame late and swam about (0.6.2).
	// It hangs on the player's body, not next to it: next to it, it drifted off whenever the ship turned, although it was
	// placed by the right camera. The player saw that in the flight of 0.6.11, with six ways to hold it in a row; this one
	// stood still.
	void PlaceHeld()
	{
		if (g_worldGone) return;
		std::lock_guard lk(g_heldLock);
		Node            drawn;
		if (!g_held || !g_held->parent || !ViewNow(drawn)) return;
		const float shown = g_shown;
		// the player's settings, then a rise from below
		Node        at{};
		const auto* s = g_shipSteps;
		const float turn = kTurnStep * std::numbers::pi_v<float> / 180.0F;
		Pose::Mat   m = kHoldTurn;
		m = Pose::Mul(m, Pose::TurnWorld({ 1, 0, 0 }, s[3] * turn));
		m = Pose::Mul(m, Pose::TurnWorld({ 0, 0, 1 }, s[4] * turn));
		m = Pose::Mul(m, Pose::TurnWorld({ 0, 1, 0 }, s[5] * turn));
		Pose::SetRot(at, Pose::Orthonormal(m));
		at.scale = 1.0F;
		const Vec middle = Pose::Mul(Pose::Transpose(Pose::RotOf(at)), kHoldMiddle);  // it turns about its middle
		at.trans[0] = kHoldAt[0] - middle[0] + s[1] * kMoveStep;
		at.trans[1] = std::max(kHoldAt[1] + s[2] * kMoveStep, 0.10F) - middle[1];
		at.trans[2] = kHoldAt[2] - middle[2] + s[0] * kMoveStep - 0.5F * (1.0F - shown);
		Node world{};
		Pose::ComposeWorld(RestOf(drawn), at, world);
		AsNode(g_held->local) = Pose::LocalOf(AsNode(static_cast<RE::NiAVObject*>(g_held->parent)->world), world);
		UpdateWorlds(g_held.get());
		g_placedEye = Pose::TransOf(drawn);
		std::lock_guard grip(g_gripLock);
		g_phoneAt = world;
		g_phoneHeld = true;
	}

	void NotHeld()
	{
		g_shown = 0.0F;
		std::lock_guard lk(g_gripLock);
		g_phoneHeld = false;
	}

	void ReadGrip()
	{
		static bool read = false;
		char        text[16384]{};
		{
			std::lock_guard lk(g_gripLock);
			if (g_grip.have || read) return;
		}
		if (g_phone->StoreGet(g_app, STARPHONE_STORE_GLOBAL, kGripKey, text, sizeof(text)) < 0) return;
		read = true;
		std::lock_guard lk(g_gripLock);
		REX::INFO("grip: {}", GripFrom(text, g_grip) ? std::format("kept, {} bones in the hand", g_grip.fingers.size()) : "what was kept could not be read");
	}

	// The player's own hand, while it holds the phone standing: what does it do?
	void GripTick(float a_dt, bool a_inHand)
	{
		static float still = 0;
		static int   tries = 0;
		still = a_inHand ? still + a_dt : 0.0F;
		if (!a_inHand) tries = 0;
		if (tries >= 8 || still < 2.0F + 0.5F * tries) return;
		++tries;
		const auto first = FirstPerson3D(), body = Body3D();
		const auto kept = PhoneModel();  // mostly none: the phone then has to be looked for (0.6.15 did not, and had no grip)
		auto*      wrist = FindByName(first.get(), "L_Wrist");
		auto*      model = kept.get();
		for (auto* from : { first.get(), body.get() }) {
			if (!model) model = FindByName(from, kRootName);
		}
		RE::NiAVObject* on = model;
		while (on && std::strcmp(NameOf(on), "L_Wrist") != 0) on = on->parent;
		if (!wrist || !on || !wrist->parent || !wrist->parent->parent) {
			REX::WARN("grip: wrist {}, the phone's wrist {}", wrist ? "found" : "not found", on ? "found" : "not found");
			return;
		}
		Grip g;
		g.phone = Pose::LocalOf(AsNode(on->world), AsNode(model->world));
		g.phone.scale = 1.0F;
		g.wrist = Pose::RotOf(Pose::LocalOf(AsNode(wrist->parent->world), AsNode(wrist->world)));
		g.fore = Pose::RotOf(Pose::LocalOf(AsNode(wrist->parent->parent->world), AsNode(wrist->parent->world)));
		const auto* vtbl = *reinterpret_cast<const void* const*>(wrist);
		const auto  walk = [&](auto&& a_self, RE::NiAVObject* a_obj, int a_depth) -> void {
			if (*reinterpret_cast<const void* const*>(a_obj) != vtbl || a_depth > 8) return;
			std::uint16_t count = 0;
			auto* const*  kids = Children(a_obj, count);
			for (std::uint16_t i = 0; kids && i < count && i < 64; ++i) {
				if (!kids[i] || *reinterpret_cast<const void* const*>(kids[i]) != vtbl) continue;
				const std::string name = NameOf(kids[i]);
				if (!name.starts_with("L_") || name.contains("AnimObject") || name.contains(' ') || g.fingers.size() >= 64) continue;
				g.fingers.emplace_back(name, Pose::RotOf(Pose::LocalOf(AsNode(a_obj->world), AsNode(kids[i]->world))));
				a_self(a_self, kids[i], a_depth + 1);
			}
		};
		walk(walk, wrist, 0);
		const Vec at = Pose::TransOf(g.phone);
		if (Pose::Dot(at, at) > 0.16F) {
			REX::WARN("grip: the phone is {:.2f} m from the wrist, not taken", std::sqrt(Pose::Dot(at, at)));
			return;
		}
		tries = 8;
		g.have = true;
		REX::INFO("grip: the phone in the hand {}", PartsOf(model));
		LogHand("1st person, standing", first.get());
		LogHand("body, standing", body.get());
		REX::INFO("grip: 1st person {}", PartsOf(first.get()));  // what is drawn of it while standing
		const auto text = GripText(g);
		REX::INFO("grip: taken from the {} hand: {}", on == wrist ? "drawn" : "other", text);
		if (g_phone->StoreSet(g_app, STARPHONE_STORE_GLOBAL, kGripKey, text.c_str()) != 0) REX::WARN("grip: the phone did not keep that");
		std::lock_guard lk(g_gripLock);
		g_grip = std::move(g);
	}

	// What was hung on a model later is made known to its renderer side.
	void RegisterParts(RE::NiAVObject* a_scene)
	{
		static const auto registerModel = reinterpret_cast<void (*)(RE::NiAVObject*)>(REL::ID(126963).address());
		for (auto* n = a_scene; n; n = static_cast<RE::NiAVObject*>(n->parent)) {
			if (auto* fade = AsKind(n, 7)) {
				registerModel(fade);
				REX::INFO("cockpit: registered with '{}'", NameOf(n));
				return;
			}
		}
		REX::INFO("cockpit: nothing to register with");
	}

	// No depth of field while the phone is out. fFirstPersonDOFStrength, bDepthOfFieldEnable (0.6.22) and the data
	// handler's image spaces (0.6.23: it lists none) led nowhere. What the sky has blended for this picture is next.
	std::atomic_bool g_blur{ false };  // it is to be off

	struct Focus
	{
		RE::TESImageSpace::ImageSpaceSettings::DepthOfFieldSettings* at = nullptr;
		float         was = 0;
		std::uint32_t again = 0;  // how often it had come back
	};
	Focus      g_focus[3];
	std::mutex g_focusLock;

	void HoldFocus()  // from the task and after the camera
	{
		if (!g_blur || g_worldGone) return;
		std::lock_guard lk(g_focusLock);
		for (auto& f : g_focus) {
			if (!f.at || !(f.at->StrengthValue.value > 0.0F)) continue;
			f.at->StrengthValue.value = 0.0F;
			++f.again;
		}
	}

	void SharpTick(int a_way)
	{
		const bool on = a_way != 0;
		if (on != g_blur) {
			std::lock_guard lk(g_focusLock);
			auto* const tes = RE::TES::GetSingleton();
			auto* const sky = tes ? tes->sky : nullptr;
			if (on) {
				for (auto& f : g_focus) f = {};
				if (!sky || !InGameImage(ReadPtr(reinterpret_cast<std::uintptr_t>(sky)))) {
					REX::INFO("focus: no sky");
				} else {
					g_focus[0].at = &sky->imageSpaceSettings1.DepthOfField;
					g_focus[1].at = &sky->imageSpaceSettings2.DepthOfField;
					auto* const weather = sky->currentWeather;
					auto* const space = weather && weather->Is(RE::FormType::kWTHS) ? weather->imageSpace : nullptr;
					if (space && space->Is(RE::FormType::kIMGS)) g_focus[2].at = &space->settings.DepthOfField;
					for (auto& f : g_focus) {
						if (!f.at) {
							REX::INFO("focus: none from the weather ({})", weather ? std::format("{:08X}", weather->GetFormID()) : "no weather");
							continue;
						}
						const auto& d = *f.at;
						f.was = d.StrengthValue.value;
						REX::INFO("focus: mode {} strength {} near {} to {} opacity {}, far {} to {} opacity {}", d.Mode, f.was, d.NearStartValue.value, d.NearPlaneValue.value, d.NearOpacityValue.value,
							d.FarStartValue.value, d.FarPlaneValue.value, d.FarOpacityValue.value);
						if (d.Mode > 16 || !(f.was >= 0.0F && f.was <= 100.0F)) f.at = nullptr;  // not what it is thought to be
					}
				}
			} else {
				for (auto& f : g_focus) {
					if (!f.at) continue;
					REX::INFO("focus: back to {}, had come back {} times", f.was, f.again);
					if (sky && f.at->StrengthValue.value == 0.0F) f.at->StrengthValue.value = f.was;
					f = {};
				}
			}
			g_blur = on;
		}
		HoldFocus();
	}

	// ---- the ship's displays before the eyes ----
	// Their movie may only be touched from the UI's own update; the calls and offsets are StarPhone's (hudcard.cpp, 1.16.244).

	using Advance_t = void (*)(void*, void*, void*);
	Advance_t g_advanceOrig = nullptr;

	void Advance_Hook(void* a_ui, void* a_2, void* a_3)
	{
		g_advanceOrig(a_ui, a_2, a_3);
		static RE::IMenu*        gone = nullptr;  // the one that was hidden
		static Clock::time_point next{};
		const bool               want = g_hudAway;
		if (!a_ui || (!want && !gone)) return;
		if (want && gone && Clock::now() < next) return;
		next = Clock::now() + 250ms;  // it may have been made anew
		const auto  base = reinterpret_cast<std::uintptr_t>(a_ui);
		const auto  count = *reinterpret_cast<const std::uint32_t*>(base + 0x430);
		auto* const menus = *reinterpret_cast<RE::IMenu***>(base + 0x438);
		RE::IMenu*  hud = nullptr;
		for (std::uint32_t i = 0; menus && count <= 512 && i < count; ++i) {
			if (menus[i] && menus[i]->menuName.c_str() && std::strcmp(menus[i]->menuName.c_str(), "SpaceshipHudMenu") == 0) hud = menus[i];
		}
		if (!hud || !(hud->menuObj.IsObject() || hud->menuObj.IsDisplayObject())) {
			gone = nullptr;
			return;
		}
		if (want) {
			RE::Scaleform::GFx::Value now;
			const bool seen = hud->menuObj.GetMember("visible", &now) && now.IsBoolean() && now.GetBoolean();
			if (!seen) return;  // already so, by us or by another
			const bool ok = hud->menuObj.SetMember("visible", RE::Scaleform::GFx::Value(false));
			if (gone != hud) REX::INFO("hud: hidden, {}", ok);
			gone = hud;
		} else {
			const bool ok = gone != hud || hud->menuObj.SetMember("visible", RE::Scaleform::GFx::Value(true));
			REX::INFO("hud: back, {}", ok);
			gone = nullptr;
		}
	}

	void HookDisplays()
	{
		const auto               base = REL::ID(99438).address();
		constexpr std::ptrdiff_t calls[] = { 0x228, 0x2A1 };
		for (const auto at : calls) {
			if (*reinterpret_cast<const std::uint8_t*>(base + at) != 0xE8) {
				REX::ERROR("hooks: the UI's update is not where it was; the displays stay");
				return;
			}
		}
		for (const auto at : calls) {
			const auto orig = reinterpret_cast<Advance_t>(REL::GetTrampoline().write_call<5>(base + at, Advance_Hook));
			if (!g_advanceOrig) g_advanceOrig = orig;
		}
	}

	void HoldTick(float a_dt)
	{
		static float shown = 0, next = 0;
		Node         own, drawn;
		const bool   first = g_now.camera == int(RE::CameraState::kFirstPerson) && EyesNow(own, drawn);

		std::unique_lock lk(g_heldLock);
		if (!g_held) {
			shown = 0;
			NotHeld();
			return;
		}
		shown = std::clamp(shown + (g_byUs && first ? a_dt : -a_dt) / 0.35F, 0.0F, 1.0F);
		const auto body = Body3D();
		auto*      scene = body.get();
		// The 1st-person model is drawn in a layer of its own, before everything else, however far away it is: a phone that
		// hangs on the body is always covered by the hand (the player found that out with 0.6.18). So it goes to the same model.
		RE::NiPointer<RE::NiAVObject> drawn1st;
		{
			std::lock_guard arms(g_armLock);
			g_players[2] = scene;
			if (scene && g_mirror.first && g_mirror.body.get() == scene) drawn1st = g_mirror.first;
		}
		if (drawn1st) scene = drawn1st.get();
		if (shown <= 0.0F || !first || !scene) {
			NotHeld();
			if (g_held->parent) Detach(g_held.get());
			if (!g_byUs) {
				g_held.reset();
				REX::INFO("cockpit: the model is gone again");
			}
			return;
		}
		g_shown = shown * shown * (3.0F - 2.0F * shown);
		const bool          fresh = g_held->parent != scene;
		const std::uint16_t marks = drawn1st ? kBothMarks : std::uint16_t(0);
		static std::uint16_t has = 0;
		if (fresh && g_held->parent) Detach(g_held.get());
		if (fresh) {
			AttachTo(scene, g_held.get());
			REX::INFO("cockpit: the phone hangs on the {}: {}", drawn1st ? "1st-person model" : "body", PartsOf(g_held.get()));
		}
		const bool marked = fresh || marks != has;
		if (marked) {
			MarkFirstPerson(g_held.get(), marks, "phone");
			has = marks;
		}
		Vec picture{};
		if (!fresh && RenderedEye(picture)) {
			const Vec off = Pose::Sub(picture, g_placedEye);
			g_lag = std::max(g_lag.load(), std::sqrt(Pose::Dot(off, off)));
		}
		lk.unlock();
		if (fresh) PlaceHeld();
		if (marked && drawn1st) RegisterParts(scene);
		next -= a_dt;
		if (fresh || next <= 0.0F) {
			next = 3.0F;
			if (auto* root = CameraRoot(); root && DrawnCamera()) {
				Node       view{};
				ViewNow(view);
				const auto was = Pose::ViewNode(AsNode(DrawnCamera()->world));
				const auto row = [](const Node& a_n) { return std::format("{:.2f} {:.2f} {:.2f}", a_n.rot[1][0], a_n.rot[1][1], a_n.rot[1][2]); };
				const auto& bound = g_held->worldBound;
				const auto  model = AsNode(g_held->world);
				const Vec   mid = Pose::Mul(Pose::RotOf(model), Pose::Sub({ bound.center.x, bound.center.y, bound.center.z }, Pose::TransOf(model)));
				REX::INFO("cockpit: ahead is {} by the root, {} by the camera, {} in the last picture, {} at rest, {} for the body", row(AsNode(root->world)),
					row(view), row(was), row(RestOf(view)), row(AsNode(body->world)));
				REX::INFO("cockpit: the model's middle is {:.3f} {:.3f} {:.3f}, radius {:.3f}", mid[0], mid[1], mid[2], bound.radius);
			}
			REX::INFO("cockpit: phone held, eyes off by {:.4f} at most, looking around {}, hand led {} times, short by {:.3f} at most, input {} {} {}", g_lag.exchange(0), g_looking.load(), g_reached.exchange(0), g_reachGap.exchange(0),
				g_mouseMoves.exchange(0), g_stickMoves.exchange(0), g_kept.exchange(0));
		}
	}

	// ---- the controls while the phone is held in the pilot's seat ----
	// Looking around is the game's own free look, with its limits and its way back. 0.6.4 turned the camera itself, on top of what CameraNoiseSF writes there in every frame; each
	// took the other's turn for its own start, so it added up without end and stayed after the phone was away.
	// The user interface is the first to get a frame's input events. What is not for the ship is marked as handled there;
	// the phone reads keys and buttons by other ways or without looking at that mark. The order and the layout of the
	// events come from OSF Animation (ozooma10, GPL-3.0) and from StarPhone's padhook.cpp.

	using Input_t = void (*)(void*, const std::uint8_t*);
	Input_t g_inputOrig = nullptr;

	bool ShipKeepsKey(std::uint32_t a_code)
	{
		return a_code == 'W' || a_code == 'A' || a_code == 'S' || a_code == 'D' || a_code == 0x1B || (a_code >= 0x70 && a_code <= 0x7B) || a_code == 0x2C || a_code == 0xC0 || a_code == 0xDC;
	}

	// Looking around in the cockpit is the first-person view's own free look; the flight of 0.6.8 showed where it keeps it:
	// +0xB8 how far to the right and +0xBC down (it stops at 0.70 and 0.35 there), +0xD0 is 1 while the player's own is on,
	// +0xDC is 0 while free look is on and 1 while the view goes back. Whatever key it is on, the player's own ends up there. The mark that the
	// key sets in PlayerControls (0.6.6 to 0.6.8) is not enough while the phone is out.
	// PlayerControls: where the mouse has put the ship's steering, +0x14 to +0x20
	constexpr std::uintptr_t kSteer = 0x14;

	std::atomic<float>  g_lookAngle{ 0 };  // between ahead in the picture and at rest, in the ship
	std::atomic<void*>  g_lookHandler{ nullptr };
	std::atomic<float>  g_ownYaw{ 0 }, g_ownPitch{ 0 };  // what the mouse and the stick gave
	std::atomic<float>  g_given{ 0 };                    // and how much that was in all
	std::atomic_bool    g_stickLook{ false };            // the right stick has turned the view and was not let go yet
	std::atomic<std::int64_t> g_stickAt{ 0 };            // when it last did
	std::atomic_bool    g_ownLook{ false };              // the view does not turn by itself: we turn it

	bool IsLook(const std::uint8_t* a_event)
	{
		const auto type = *reinterpret_cast<const std::uint32_t*>(a_event + 0x10);
		return type == 1 || type == 2 || (type == 4 && a_event[0x08] == 2 && *reinterpret_cast<const std::uint32_t*>(a_event + 0x30) == 12);
	}

	// what the ship may not get while the phone is held
	bool ForPhone(const std::uint8_t* a_event)
	{
		const auto type = *reinterpret_cast<const std::uint32_t*>(a_event + 0x10);
		const auto code = *reinterpret_cast<const std::uint32_t*>(a_event + 0x30);
		if (type != 0 || *reinterpret_cast<const float*>(a_event + 0x48) == 0.0F) return false;  // a release always goes through
		return !(a_event[0x08] == 0 ? ShipKeepsKey(code) : a_event[0x08] == 2 && code == 0x10);  // Start
	}

	// ---- the handlers of PlayerControls ----
	// What was taken from the frame's events for the user interface never reached the ship (0.6.3 to 0.6.7): these get
	// events of their own. So they are asked themselves.

	using Should_t = bool (*)(void*, const std::uint8_t*);
	using Event_t = void (*)(void*, const std::uint8_t*);

	struct Handler
	{
		std::uint64_t id;
		const char*   name;
	};
	constexpr Handler kHandlers[] = { { 433589, "Look" }, { 433638, "TogglePOV" }, { 433534, "FlightMovement" }, { 433616, "ShipEquipment" },
		{ 433573, "GravJump" }, { 433601, "PlayerCamera" }, { 433666, "WeaponAttack" }, { 433576, "AlternateAttack" }, { 433594, "Monocle" },
		{ 433596, "Movement" }, { 433837, "Vehicle" }, { 433587, "Jump" }, { 433570, "GrabRotation" }, { 433611, "Shield" } };
	Should_t g_shouldOrig[std::size(kHandlers)]{};
	Event_t  g_lookOrig[3]{};  // stick, cursor, mouse

	void LogTaken(std::size_t a_which, const std::uint8_t* a_event, bool a_kept)
	{
		static std::mutex                 lock;
		static std::vector<std::uint64_t> seen;
		const auto type = *reinterpret_cast<const std::uint32_t*>(a_event + 0x10);
		const auto code = type == 1 || type == 2 ? 0 : *reinterpret_cast<const std::uint32_t*>(a_event + 0x30);
		const auto key = std::uint64_t(a_which) << 48 | std::uint64_t(a_event[0x08]) << 44 | std::uint64_t(type) << 40 | std::uint64_t(g_byUs) << 39 | std::uint64_t(a_kept) << 38 | code;
		std::lock_guard lk(lock);
		if (seen.size() >= 160 || std::ranges::find(seen, key) != seen.end()) return;
		seen.push_back(key);
		const auto* name = reinterpret_cast<const RE::BSFixedString*>(a_event + 0x28)->c_str();
		REX::INFO("handler: {} takes '{}' (device {} type {} code {:X}), phone {}{}", kHandlers[a_which].name, name ? name : "", a_event[0x08], type, code, g_byUs.load(), a_kept ? ", kept from it" : "");
	}

	template <std::size_t N>
	bool Should_Hook(void* a_handler, const std::uint8_t* a_event)
	{
		const bool r = g_shouldOrig[N](a_handler, a_event);
		if constexpr (N == 0) g_lookHandler = a_handler;
		if (!r || g_worldGone || !g_now.Cockpit() || g_now.menu) return r;
		const bool keep = g_byUs && (IsLook(a_event) ? !g_looking : ForPhone(a_event));
		LogTaken(N, a_event, keep);
		return !keep;
	}

	// The player looks around with it, and the ship keeps its course.
	template <std::size_t N>
	void Look_Hook(void* a_handler, const std::uint8_t* a_event)
	{
		g_lookOrig[N](a_handler, a_event);
		if (!g_byUs || g_worldGone || !g_now.Cockpit()) return;
		const auto data = ReadPtr(reinterpret_cast<std::uintptr_t>(a_handler) + 0x40);
		if (!data) return;
		if constexpr (N == 2) {
			const auto* by = reinterpret_cast<const std::int32_t*>(a_event + 0x38);
			g_ownYaw = g_ownYaw + by[0] * 0.0016F;
			g_ownPitch = g_ownPitch + by[1] * 0.0016F;
			g_given = g_given + (std::abs(by[0]) + std::abs(by[1])) * 0.0016F;
		} else if constexpr (N == 0) {
			if (!IsLook(a_event)) return;
			const auto* by = reinterpret_cast<const float*>(a_event + 0x38);
			const auto  give = [](float a_v) { return std::isfinite(a_v) && std::abs(a_v) > 0.12F ? a_v * std::abs(a_v) * 0.03F : 0.0F; };
			g_ownYaw = g_ownYaw + give(by[0]);
			g_ownPitch = g_ownPitch - give(by[1]);
			const float much = std::abs(give(by[0])) + std::abs(give(by[1]));
			g_given = g_given + much;
			if (much > 0.0F) {
				g_stickAt = Clock::now().time_since_epoch().count();
				g_stickLook = true;
			}
		}
		g_ownYaw = std::clamp(g_ownYaw.load(), -0.70F, 0.70F);
		g_ownPitch = std::clamp(g_ownPitch.load(), -0.35F, 0.35F);
		std::memset(reinterpret_cast<void*>(data + kSteer), 0, 16);
	}

	template <std::size_t... N>
	void PatchHandlers(std::index_sequence<N...>)
	{
		const auto one = [](std::size_t a_n, void* a_hook) {
			auto** at = reinterpret_cast<void**>(REL::ID(kHandlers[a_n].id).address()) + 1;
			if (!InGameImage(ReadPtr(reinterpret_cast<std::uintptr_t>(at)))) {
				REX::WARN("look: the handler {} is not where it was", kHandlers[a_n].name);
				return;
			}
			g_shouldOrig[a_n] = reinterpret_cast<Should_t>(*at);
			void* old = nullptr;
			if (!PatchSlot(at, a_hook, old)) REX::ERROR("look: the handler {} could not be hooked", kHandlers[a_n].name);
		};
		(one(N, reinterpret_cast<void*>(&Should_Hook<N>)), ...);
	}

	void InstallLook()
	{
		PatchHandlers(std::make_index_sequence<std::size(kHandlers)>{});
		void* const hooks[] = { reinterpret_cast<void*>(&Look_Hook<0>), reinterpret_cast<void*>(&Look_Hook<1>), reinterpret_cast<void*>(&Look_Hook<2>) };
		for (std::size_t i = 0; i < std::size(hooks); ++i) {
			auto** at = reinterpret_cast<void**>(REL::ID(kHandlers[0].id).address()) + 4 + i;  // OnThumbstickEvent, OnCursorMoveEvent, OnMouseMoveEvent
			if (!InGameImage(ReadPtr(reinterpret_cast<std::uintptr_t>(at)))) {
				REX::WARN("look: the handler's function {} is not where it was", 4 + i);
				continue;
			}
			g_lookOrig[i] = reinterpret_cast<Event_t>(*at);
			void* old = nullptr;
			if (!PatchSlot(at, hooks[i], old)) REX::ERROR("look: the handler's function {} could not be hooked", 4 + i);
		}
	}

	// Before the first-person view works out its frame: free look on while the phone is held in the cockpit.
	// The phone takes the mouse's motion back with the middle button (its own rule, whatever the game has on that button).
	bool MiddlePressed()
	{
		using fn_t = short (*)(int);
		static const auto user = REX::W32::GetModuleHandleW(L"user32.dll");
		static const auto get = user ? reinterpret_cast<fn_t>(REX::W32::GetProcAddress(user, "GetAsyncKeyState")) : nullptr;
		static bool       was = false;
		if (!get) return false;
		const auto now = get(0x04);
		const bool down = (now & 0x8000) != 0, tapped = (now & 1) != 0;
		return !std::exchange(was, down) && (down || tapped);
	}

	void DriveLook(void* a_state)
	{
		static bool              on = false, odd = false, turns = false, home = false;
		static Clock::time_point since{};
		static float             yaw0 = 0, pitch0 = 0, givenAt = 0;
		static Clock::time_point last{};
		const auto               at = reinterpret_cast<std::uintptr_t>(a_state);
		auto*                    cam = RE::PlayerCamera::GetSingleton();
		if (g_worldGone || !cam || ReadPtr(reinterpret_cast<std::uintptr_t>(cam) + 0x188) != at) return;
		auto&      back = *reinterpret_cast<std::uint8_t*>(at + kFreeBack);
		auto&      share = *reinterpret_cast<float*>(at + kFreeShare);
		auto&      yaw = *reinterpret_cast<float*>(at + kFreeYaw);
		auto&      pitch = *reinterpret_cast<float*>(at + kFreePitch);
		const auto now = Clock::now();
		const bool want = g_byUs && g_now.Cockpit();
		if (!want) {
			if (on) {
				on = false;
				back = 1;
				REX::INFO("look: free look off, share {:.2f} yaw {:.2f} pitch {:.2f}", share, yaw, pitch);
			}
			g_looking = false;
			g_ownLook = false;
			return;
		}
		if (odd) return;
		if (!on) {
			if (back > 1 || !(share >= 0.0F && share <= 1.0F) || std::abs(yaw) > 7.0F || std::abs(pitch) > 7.0F) {
				odd = true;
				REX::WARN("look: the view is not as expected: {} {} {} {}", back, share, yaw, pitch);
				return;
			}
			on = true;
			since = now;
			yaw0 = yaw, pitch0 = pitch;
			turns = false;
			home = std::abs(yaw) + std::abs(pitch) > 0.01F;  // taken out while looking aside: back to the phone
			givenAt = 0.0F;
			g_stickLook = false;
			MiddlePressed();
			g_ownYaw = 0.0F, g_ownPitch = 0.0F, g_given = 0.0F;
			REX::INFO("look: free look on, was back {} share {:.2f} yaw {:.2f} pitch {:.2f}", back, share, yaw, pitch);
		}
		back = 0;
		share = 1.0F;
		g_looking = true;
		// the ship flies straight on: nothing is left of what the mouse had steered before
		if (const auto data = g_lookHandler.load() ? ReadPtr(reinterpret_cast<std::uintptr_t>(g_lookHandler.load()) + 0x40) : 0) std::memset(reinterpret_cast<void*>(data + kSteer), 0, 16);
		// the player has moved the mouse by some 15 degrees and nothing has turned: then by our own hand (0.6.9 took over although it did turn)
		turns = turns || std::abs(yaw - yaw0) + std::abs(pitch - pitch0) > 0.005F;
		if (!g_ownLook && !turns && now - since > 1s && g_given > 0.27F) {
			REX::INFO("look: it does not turn by itself: share {:.2f} yaw {:.2f} pitch {:.2f}", share, yaw, pitch);
			g_ownLook = true;
			g_ownYaw = 0.0F, g_ownPitch = 0.0F;
		}
		// Back to the phone: when the mouse goes back to its cursor, and when the right stick is let go. Looking on stops it.
		const float dt = std::min(0.1F, std::chrono::duration<float>(now - last).count());
		last = now;
		const auto  sinceStick = Clock::duration(now.time_since_epoch().count() - g_stickAt.load());
		const bool  released = g_stickLook && sinceStick > 400ms;
		if (released) g_stickLook = false;
		if (MiddlePressed() || released) {
			home = true;
			givenAt = g_given;
			REX::INFO("look: back to the phone from yaw {:.2f} pitch {:.2f}, {}", yaw, pitch, released ? "stick" : "middle button");
		}
		if (home && g_given - givenAt > 0.03F) home = false;
		if (g_ownLook) {
			yaw = g_ownYaw;
			pitch = g_ownPitch;
		}
		if (home) {
			const float keep = std::exp(-dt / 0.12F);
			yaw *= keep;
			pitch *= keep;
			if (std::abs(yaw) + std::abs(pitch) < 0.002F) yaw = 0.0F, pitch = 0.0F, home = false;
			g_ownYaw = yaw, g_ownPitch = pitch;
		}
	}

	// for the log, once a second while the phone is held in the cockpit and a while after
	void LogLook()
	{
		static Clock::time_point next{}, until{};
		const auto               now = Clock::now();
		if (g_byUs) until = now + 3s;
		if (now < next || now > until) return;
		next = now + 1s;
		auto*      cam = RE::PlayerCamera::GetSingleton();
		const auto at = cam ? ReadPtr(reinterpret_cast<std::uintptr_t>(cam) + 0x188) : 0;
		const auto data = g_lookHandler.load() ? ReadPtr(reinterpret_cast<std::uintptr_t>(g_lookHandler.load()) + 0x40) : 0;
		const auto f = [](std::uintptr_t a_at) { return ReadAt<float>(a_at); };
		if (at) REX::INFO("look: {:.2f} off, share {:.2f} yaw {:.2f} pitch {:.2f} back {}, given {:.2f}, by us {}", g_lookAngle.load(), f(at + kFreeShare), f(at + kFreeYaw), f(at + kFreePitch), ReadAt<std::uint8_t>(at + kFreeBack), g_given.load(), g_ownLook.load());
		if (data) REX::INFO("look: controls {:.2f} {:.2f} | {:.2f} {:.2f} {:.2f} {:.2f} | {:.2f} {:.2f}", f(data + 0xC), f(data + 0x10), f(data + 0x14), f(data + 0x18), f(data + 0x1C), f(data + 0x20), f(data + 0x30), f(data + 0x34));
	}

	// how far the view is turned away from the ship
	void LookTick(float a_dt)
	{
		static float seated = 0;
		static bool  known = false;
		static Vec   rest{};
		if (!g_now.Cockpit()) {
			seated = 0;
			known = false;
			g_lookAngle = 0.0F;
			return;
		}
		seated += a_dt;
		const auto body = Body3D();
		auto*      root = CameraRoot();
		if (!body || !root) return;
		const auto ship = Pose::RotOf(AsNode(body->world)), view = Pose::RotOf(AsNode(root->world));
		const Vec  ahead{ Pose::Dot(ship[0], view[1]), Pose::Dot(ship[1], view[1]), Pose::Dot(ship[2], view[1]) };
		if (!known && (seated > 1.0F || g_byUs)) {
			known = true;
			rest = ahead;
			REX::INFO("look: ahead at rest is {:.2f} {:.2f} {:.2f} in the ship", rest[0], rest[1], rest[2]);
		}
		if (!known) return;
		g_lookAngle = std::acos(std::clamp(Pose::Dot(ahead, rest), -1.0F, 1.0F));
	}

	// for the log: what the game calls the controls in flight
	void LogControl(std::uint32_t a_device, std::uint32_t a_type, std::uint32_t a_code, const char* a_name, bool a_disabled)
	{
		static std::vector<std::uint64_t> seen;
		const auto key = std::uint64_t(a_device) << 40 | std::uint64_t(a_type) << 36 | std::uint64_t(a_disabled) << 32 | a_code;
		if (seen.size() >= 80 || std::ranges::find(seen, key) != seen.end()) return;
		seen.push_back(key);
		REX::INFO("control: device {} type {} code {:X} is '{}'{}, phone {}", a_device, a_type, a_code, a_name ? a_name : "", a_disabled ? " (disabled)" : "", g_byUs.load());
	}

	void Input_Hook(void* a_receiver, const std::uint8_t* a_head)
	{
		if (!g_worldGone && g_now.Cockpit() && !g_now.menu) {
			auto at = reinterpret_cast<std::uintptr_t>(a_head);
			for (int i = 0; i < 256 && InGameImage(ReadPtr(at)); ++i, at = ReadPtr(at + 0x18)) {
				auto*      event = reinterpret_cast<std::uint8_t*>(at);
				const auto device = event[0x08];  // 0 keyboard, 1 mouse, 2 gamepad
				const auto type = *reinterpret_cast<std::uint32_t*>(event + 0x10);  // 0 button, 1 mouse move, 4 thumbstick
				if (type != 0 && type != 1 && type != 4) continue;
				auto&      status = *reinterpret_cast<std::uint32_t*>(event + 0x24);
				const auto& name = *reinterpret_cast<RE::BSFixedString*>(event + 0x28);
				const auto code = *reinterpret_cast<std::uint32_t*>(event + 0x30);
				const bool disabled = *reinterpret_cast<bool*>(event + 0x34);
				LogControl(device, type, type == 1 ? 0 : code, name.c_str(), disabled);
				if (!g_byUs) continue;
				if (type == 1 || (type == 4 && device == 2 && code == 12)) {
					auto*      ints = reinterpret_cast<std::int32_t*>(event + 0x38);
					auto*      floats = reinterpret_cast<float*>(event + 0x38);
					const bool moved = type == 1 ? ints[0] || ints[1] : std::abs(floats[0]) > 0.15F || std::abs(floats[1]) > 0.15F;
					if (moved) {
						++(type == 1 ? g_mouseMoves : g_stickMoves);
					}
					if (!g_looking) {  // it would steer the ship
						ints[0] = ints[1] = 0;
					}
				} else if (type == 0 && *reinterpret_cast<float*>(event + 0x48) != 0.0F) {
					// a release always goes through, so nothing that was held before stays on
					const bool ship = device == 0 ? ShipKeepsKey(code) : device == 2 && code == 0x10;  // Start
					if (!ship && status != 2) {
						status = 2;
						++g_kept;
					}
				}
			}
		}
		g_inputOrig(a_receiver, a_head);
	}

	void InstallInput()
	{
		auto** at = reinterpret_cast<void**>(REL::ID(475439).address()) + 1;  // the receiver's PerformInputProcessing
		const auto now = ReadPtr(reinterpret_cast<std::uintptr_t>(at));  // may be another plugin's: 0.6.3 stopped at that
		if (!InGameImage(reinterpret_cast<std::uintptr_t>(at)) || !now) {
			REX::WARN("cockpit: the input receiver is not where it was; the ship keeps all its controls");
			return;
		}
		g_inputOrig = reinterpret_cast<Input_t>(*at);
		void* old = nullptr;
		if (!PatchSlot(at, reinterpret_cast<void*>(&Input_Hook), old)) REX::ERROR("cockpit: the input receiver could not be hooked");
		else REX::INFO("cockpit: input hooked{}", InGameImage(now) ? "" : ", on top of another plugin");
	}

	// Is there an arm that could hold the phone? What hangs on the player's two bodies, what of it is hidden (bit 0), and
	// where their left hands are, seen from the eyes at rest.
	void LogBodies(RE::NiAVObject* a_first, RE::NiAVObject* a_body)
	{
		static Clock::time_point next{};
		Node                     view{};
		if (!g_byUs || Clock::now() < next || !ViewNow(view)) return;
		next = Clock::now() + 20s;
		view = RestOf(view);
		for (auto* top : { a_first, a_body }) {
			if (!top) continue;
			std::uint16_t count = 0;
			auto* const*  kids = Children(top, count);
			std::string   names;
			for (std::uint16_t i = 0; kids && i < count && i < 40; ++i) {
				if (kids[i]) names += std::format(" {}{}", NameOf(kids[i]), kids[i]->flags & 1 ? "(hidden)" : "");
			}
			REX::INFO("bodies: {} {} with {}:{}", top == a_first ? "1st person" : "3rd person", top->flags & 1 ? "hidden" : "shown", count, names);
			for (const char* bone : { "L_Clavicle", "L_Arm", "L_Biceps", "L_Forearm", "L_Wrist", "R_Wrist", "C_Head" }) {
				auto* n = FindByName(top, bone);
				if (!n) continue;
				const Node seen = Pose::LocalOf(view, AsNode(n->world));
				REX::INFO("bodies:   {} right/up/away {:.3f} {:.3f} {:.3f} scale {:.3f}{}", bone, seen.trans[0], seen.trans[2], seen.trans[1], n->world.scale, n->flags & 1 ? " hidden" : "");
			}
		}
	}

	// what there is to see of the player in the cockpit
	void LogCockpit()
	{
		const auto first = FirstPerson3D();
		const auto body = Body3D();
		const auto model = PhoneModel();
		const auto text = [](RE::NiAVObject* a_obj) {
			if (!a_obj) return std::string("none");
			const auto& w = AsNode(a_obj->world);
			return std::format("'{}' flags {:X} at {:.2f} {:.2f} {:.2f} scale {:.2f}, top '{}'", NameOf(a_obj), a_obj->flags, w.trans[0], w.trans[1], w.trans[2], w.scale, NameOf(TopOf(a_obj)));
		};
		REX::INFO("cockpit: 1st person {} | body {} | phone {} | camera {}", text(first.get()), text(body.get()), text(model.get()), text(CameraRoot()));
		LogBodies(first.get(), body.get());
		static Clock::time_point nextHand{};
		if (g_shown >= 1.0F && Clock::now() > nextHand) {
			nextHand = Clock::now() + 20s;
			LogHand("1st person, cockpit", first.get());
			LogHand("body, cockpit", body.get());
		}
	}

	void InstallAction()
	{
		auto** at = reinterpret_cast<void**>(REL::ID(936442).address());  // the game's own pointer to PerformAction
		if (!ReadPtr(reinterpret_cast<std::uintptr_t>(at)) || !InGameImage(ReadPtr(reinterpret_cast<std::uintptr_t>(at)))) {
			REX::WARN("cockpit: the game's action function is not where it was; no phone in the pilot's seat");
			return;
		}
		g_performOrig = reinterpret_cast<Perform_t>(*at);  // first: the hook can run at once on another thread
		void* old = nullptr;
		if (!PatchSlot(at, reinterpret_cast<void*>(&Perform_Hook), old)) REX::ERROR("cockpit: the action function could not be hooked");
	}

	// ---- no tile on the phone's home screen ----
	// The app is listed in the phone's Settings > App settings. The phone has no way to leave out the tile, and only opens
	// apps that are in its list, which is also what the home screen shows. So ours is in that list only while Settings or
	// its own page are open, when the home screen is not to be seen. If anything looks different in another version of the
	// phone, the tile simply stays.

	constexpr const char* kAppId = "the-commander-j.seat";

	Tile::List*      g_apps = nullptr;      // the phone's own
	void*            g_ownApp = nullptr;
	void*            g_standIn = nullptr;   // Calendar: neither settings nor a card, so nobody misses it in Settings
	Tile::Place      g_tilePlace;
	std::atomic_bool g_settingsOpen{ false };

	// an app of the phone: vtable, then its id
	std::string IdOf(std::uintptr_t a_app)
	{
		char       id[32]{};
		const auto at = ReadPtr(a_app + 8);
		if (!at) return {};
		for (std::size_t i = 0; i + 1 < sizeof(id); ++i) {
			if (!SafeCopy(reinterpret_cast<const void*>(at + i), &id[i], 1)) return {};
			if (!id[i]) break;
		}
		return id;
	}

	using AppCall_t = std::uintptr_t (*)(void*, void*, void*, void*);
	AppCall_t g_settingsOpenOrig = nullptr, g_settingsCloseOrig = nullptr;

	// both run on the game's thread with the phone's lock held
	std::uintptr_t SettingsOpen_Hook(void* a_1, void* a_2, void* a_3, void* a_4)
	{
		const auto r = g_settingsOpenOrig(a_1, a_2, a_3, a_4);
		g_settingsOpen = true;
		if (!Tile::Put(*g_apps, g_ownApp, g_standIn, g_tilePlace)) REX::WARN("tile: no room in the phone's list, the settings cannot be opened");
		return r;
	}

	std::uintptr_t SettingsClose_Hook(void* a_1, void* a_2, void* a_3, void* a_4)
	{
		const auto r = g_settingsCloseOrig(a_1, a_2, a_3, a_4);
		g_settingsOpen = false;
		g_tileCheck = true;
		return r;
	}

	// from the task
	void TileTick()
	{
		if (!g_apps || g_settingsOpen || !g_tileCheck.exchange(false)) return;
		StarPhoneState st{};
		st.size = sizeof(st);
		if (g_phone->GetState(&st) == 0 && st.shown_app == g_app) return;  // its closing asks again
		Tile::Take(*g_apps, g_ownApp, g_tilePlace);
	}

	// right after the app was registered, before the phone draws anything
	void HideTile(std::uintptr_t a_phone)
	{
		const auto header = a_phone + ReadAt<std::uint32_t>(a_phone + 0x3C);
		const auto size = ReadAt<std::uint32_t>(header + 0x50);
		const auto count = ReadAt<std::uint16_t>(header + 0x06);
		const auto sections = header + 0x18 + ReadAt<std::uint16_t>(header + 0x14);
		const auto inside = [&](std::uintptr_t a) { return a >= a_phone && a < a_phone + size; };
		void*      settings = nullptr;
		for (int i = 0; i < count && i < 32 && !g_apps; ++i) {
			const auto section = sections + std::uintptr_t(i) * 0x28;
			if (!(ReadAt<std::uint32_t>(section + 0x24) & 0x80000000)) continue;  // only what can be written
			const auto from = a_phone + ReadAt<std::uint32_t>(section + 0x0C), to = from + ReadAt<std::uint32_t>(section + 0x08);
			for (auto at = from; at + sizeof(Tile::List) <= to && !g_apps; at += 8) {
				const auto list = ReadAt<Tile::List>(at);
				const auto begin = reinterpret_cast<std::uintptr_t>(list.begin), end = reinterpret_cast<std::uintptr_t>(list.end),
				           cap = reinterpret_cast<std::uintptr_t>(list.cap);
				if (begin < 0x10000 || (begin & 7) || end <= begin || cap < end || (end - begin) % 8 || (cap - begin) % 8 || (cap - begin) / 8 > 512) continue;
				if ((end - begin) / 8 < 5) continue;
				void *own = nullptr, *set = nullptr, *calendar = nullptr;
				bool  apps = true;
				for (auto e = begin; e < end && apps; e += 8) {
					const auto app = ReadPtr(e);
					apps = app && inside(ReadPtr(app));
					if (!apps) break;
					const auto id = IdOf(app);
					if (id == kAppId) own = reinterpret_cast<void*>(app);
					else if (id == "settings") set = reinterpret_cast<void*>(app);
					else if (id == "calendar") calendar = reinterpret_cast<void*>(app);
				}
				if (!apps || !own || !set) continue;
				g_apps = reinterpret_cast<Tile::List*>(at);
				g_ownApp = own;
				g_standIn = calendar;
				settings = set;
			}
		}
		if (!g_apps) {
			REX::WARN("tile: the phone's list of apps was not found, the tile stays");
			return;
		}
		// the app's functions: 0 destructor, 1 opened, 2 closed
		auto** vtbl = *reinterpret_cast<void***>(settings);
		if (!inside(ReadPtr(reinterpret_cast<std::uintptr_t>(&vtbl[1]))) || !inside(ReadPtr(reinterpret_cast<std::uintptr_t>(&vtbl[2])))) {
			REX::WARN("tile: the phone's Settings look different, the tile stays");
			g_apps = nullptr;
			return;
		}
		void* old = nullptr;
		g_settingsOpenOrig = reinterpret_cast<AppCall_t>(vtbl[1]);
		g_settingsCloseOrig = reinterpret_cast<AppCall_t>(vtbl[2]);
		if (!PatchSlot(&vtbl[1], reinterpret_cast<void*>(&SettingsOpen_Hook), old) || !PatchSlot(&vtbl[2], reinterpret_cast<void*>(&SettingsClose_Hook), old)) {
			REX::WARN("tile: the phone's Settings could not be followed, the tile stays");
			return;
		}
		Tile::Take(*g_apps, g_ownApp, g_tilePlace);
		REX::INFO("tile: hidden, {} apps stay on the home screen", g_apps->end - g_apps->begin);
	}

	// ---- every frame ----

	void Tick()
	{
		TileTick();
		if (g_worldGone) return;
		const auto now = Clock::now();

		static Clock::time_point nextLook{}, nextPlace{}, closeUntil{};
		if (now >= nextLook) {
			nextLook = now + 50ms;
			const auto s = Look();
			if (s != g_now) {
				// the state bits change with every step: they are logged with the rest, not on their own
				auto was = g_now;
				was.state1 = s.state1, was.state2 = s.state2;
				if (was != s) LogSituation(s);
				if (was.phoneOut != s.phoneOut || was.occupied != s.occupied) {
					closeUntil = now + 3s;  // a closer look at how the heights change
					nextPlace = now;
				}
				g_now = s;
			}
		}

		// the weight eases in and out over 0.35 s; the arms are let go a second later
		static float             weight = 0;
		static Clock::time_point last = now;
		const float              dt = std::min(0.1F, std::chrono::duration<float>(now - last).count());
		last = now;
		const bool out = g_now.phoneOut;
		// The phone learns whose settings to read up to ten seconds after a load, or a second after it is taken out; until
		// then there seem to be none (0.5.2 took that for an answer). So they are read when it can store something, and
		// once more a little later, in case it still had the character before.
		static float ready = 0;
		static Clock::time_point nextRead{};
		if (g_loaded || !out) {
			ready = 0;
		} else if (ready > 0.0F) {
			ready += dt;
			if (ready > 2.5F) {
				LoadPose();
				g_loaded = true;
				ShowPage();
			}
		} else if (now >= nextRead) {
			nextRead = now + 250ms;
			if (g_phone->StoreSet(g_app, STARPHONE_STORE_CHARACTER, "ready", "1") == 0) {
				ready = 0.001F;
				LoadPose();
				ShowPage();
			}
		}
		const bool held = g_byUs;  // no arm then
		HoldTick(dt);
		{
			bool led = false;
			{
				std::lock_guard lk(g_gripLock);
				led = g_phoneHeld && g_grip.have;
			}
			const bool arm = led && g_now.Cockpit();
			OwnTick(arm);
			MirrorTick(arm && !kWay.own);
			g_hudAway = g_hudGone && g_byUs && g_now.Cockpit();
			SharpTick(g_byUs && g_now.Cockpit() ? g_sharp.load() : 0);
		}
		const bool hand = out && !held && !g_now.Cockpit();  // for a moment after it was put away in the cockpit it still counts as out
		GripTick(dt, hand && g_now.camera == int(RE::CameraState::kFirstPerson) && !g_now.Seated() && !g_now.menu);
		LookTick(dt);
		LogLook();
		const bool want = hand && g_now.camera == int(RE::CameraState::kFirstPerson) && (g_mode == Mode::kOn || (g_mode == Mode::kAuto && g_now.Seated()));
		if (const bool ship = held; ship != g_inShip && (ship || weight <= 0.0F)) {
			g_inShip = ship;
			TakeSteps();
			ShowPage();
		}
		if (hand) FindSkeletons();
		const bool contact = held || HaveArm();
		if (contact != g_contact || (want || held) != g_active) {
			g_contact = contact;
			g_active = want || held;
			ShowPage();
		}
		if (g_saveAt != Clock::time_point{} && now >= g_saveAt) {
			g_saveAt = {};
			if (g_loaded) SavePose();  // not into another character that was loaded meanwhile
		}
		weight = std::clamp(weight + (want ? dt : -dt) / 0.35F, 0.0F, 1.0F);
		EyesTick(dt);
		if ((out || now < closeUntil) && now >= nextPlace) {
			nextPlace = now + (now < closeUntil ? 250ms : 3000ms);
			LogPlace(out ? "phone out" : g_now.Settled() ? "seated" : "standing");
		}
		if (out) {
			static std::string       shown;
			static Clock::time_point nextShow{};
			if (now >= nextShow) {
				nextShow = now + 1s;
				if (auto text = EyesText(); text != shown) {
					shown = text;
					ShowPage();
				}
			}
		}
		g_weight = weight * weight * (3.0F - 2.0F * weight);
		PlainTick(hand);
		// the hooks keep looking until our pose is out of every arm
		static float rest = 10;
		rest = out || weight > 0.0F ? 0.0F : rest + dt;
		g_armLive = rest < 1.0F;
		if (!g_armLive) ForgetArms();
	}

	// The scene the bones live in goes away with a load. The model's reference is dropped without a release: a release
	// after the scene is gone crashed the phone once (its author's note).
	void OnWorldGone()
	{
		g_worldGone = true;
		g_busy = nullptr;
		g_armLive = false;
		g_weight = 0.0F;
		ForgetArms(true);
		{
			std::lock_guard lk(g_captureLock);
			new (&g_captured) RE::NiPointer<RE::NiAVObject>();
		}
		{
			std::lock_guard lk(g_rootLock);
			new (&g_root) RE::NiPointer<RE::NiAVObject>();
		}
		g_cameraDrop = 0.0F;
		g_levelStale = true;
		DropHeld();
		g_loaded = false;  // maybe another character next
	}

	// what the ship is doing: the phone cannot be taken out while it is busy with it
	template <class T>
	class ShipSink : public RE::BSTEventSink<T>
	{
	public:
		explicit ShipSink(const char* a_name) : name(a_name) {}

		RE::BSEventNotifyControl ProcessEvent(const T& a_event, RE::BSTEventSource<T>*) override
		{
			const auto  at = reinterpret_cast<std::uintptr_t>(&a_event);
			auto*       player = g_worldGone ? nullptr : RE::PlayerCharacter::GetSingleton();
			const auto  own = reinterpret_cast<std::uintptr_t>(player ? player->GetSpaceship() : nullptr);
			const auto  who = ReadPtr(at);
			const auto  more = ReadPtr(at + 8);
			const auto  state = std::uint32_t(more);
			const bool  ours = own && (who == own || (std::is_same_v<T, RE::Spaceship::DockEvent> && more == own));
			REX::INFO("ship: {} of {} | {:X} {:X} {:X}", name, ours ? "ours" : "another", who, more, ReadPtr(at + 16));
			if (!ours) return RE::BSEventNotifyControl::kContinue;
			// The states are those of the script events (Creation Kit wiki: OnShipTakeOff, OnShipLanding, OnShipGravJump,
			// OnShipDock); a docking names the other ship only when it starts.
			if constexpr (std::is_same_v<T, RE::Spaceship::DockEvent>) SetBusy(name, more != 0);
			else if constexpr (std::is_same_v<T, RE::Spaceship::GravJumpEvent>) SetBusy(name, state < 2);
			else if constexpr (!std::is_same_v<T, RE::Spaceship::FarTravelEvent>) SetBusy(name, state == 0);
			return RE::BSEventNotifyControl::kContinue;
		}

	private:
		const char* name;
	};
	ShipSink<RE::Spaceship::TakeOffEvent>   g_takeOffSink{ "take-off" };
	ShipSink<RE::Spaceship::LandingEvent>   g_landingSink{ "landing" };
	ShipSink<RE::Spaceship::DockEvent>      g_dockSink{ "docking" };
	ShipSink<RE::Spaceship::GravJumpEvent>  g_gravSink{ "grav jump" };
	ShipSink<RE::Spaceship::FarTravelEvent> g_farSink{ "far travel" };

	class SaveLoadSink : public RE::BSTEventSink<RE::SaveLoadEvent>
	{
	public:
		RE::BSEventNotifyControl ProcessEvent(const RE::SaveLoadEvent& a_event, RE::BSTEventSource<RE::SaveLoadEvent>*) override
		{
			using Op = RE::SaveLoadEvent::OpType;
			using St = RE::SaveLoadEvent::Status;
			const auto op = a_event.opType;
			const bool load = op == Op::kLoadMostRecent || op == Op::kQuickload || op == Op::kLoad || op == Op::kLoadNamedFile;
			const bool quit = op == Op::kExitSaveToMainMenu || op == Op::kExitSaveToDesktop;
			if ((load || quit) && a_event.status == St::kBegin) OnWorldGone();
			else if ((load && a_event.status != St::kBegin) || (quit && a_event.status == St::kFailed)) g_worldGone = false;
			return RE::BSEventNotifyControl::kContinue;
		}
	};
	SaveLoadSink g_saveLoadSink;

	void InstallHooks()
	{
		const auto site = REL::ID(37953).address() + 0x6B0;
		if (*reinterpret_cast<const std::uint8_t*>(site) != 0xE8) {
			REX::ERROR("hooks: the attach call is not where it was; the seated pose is off (another version of the game?)");
			return;
		}
		g_attachOrig = reinterpret_cast<Attach_t>(REL::GetTrampoline().write_call<5>(site, Attach_Hook));

		void*  old = nullptr;
		auto** pose = reinterpret_cast<void**>(RE::VTABLE::BGSModelNode[0].address()) + 2;
		g_poseOrig = reinterpret_cast<PoseUpdate_t>(*pose);  // first: the hook can run at once on another thread
		if (!PatchSlot(pose, reinterpret_cast<void*>(&PoseUpdate_Hook), old)) REX::ERROR("hooks: the skeletons' pose could not be hooked");

		const auto update = REL::ID(102725).address() + 0x161;
		if (*reinterpret_cast<const std::uint8_t*>(update) == 0xE8) {
			g_update3DOrig = reinterpret_cast<Update3D_t>(REL::GetTrampoline().write_call<5>(update, Update3D_Hook));
		} else {
			REX::ERROR("hooks: the 1st-person update is not where it was; the arm stays as it is");
		}

		// the slot was read off SomaticCameraSF, which hooks the same function
		const auto hook = [&](REL::ID a_vtbl, int a_slot, ViewUpdate_t a_new, ViewUpdate_t& a_orig, const char* a_name) {
			auto** at = reinterpret_cast<void**>(a_vtbl.address()) + a_slot;
			a_orig = reinterpret_cast<ViewUpdate_t>(*at);
			if (!PatchSlot(at, reinterpret_cast<void*>(a_new), old)) REX::ERROR("hooks: {} could not be hooked", a_name);
		};
		hook(RE::VTABLE::FirstPersonState[0], 12, &State_Hook, g_stateOrig, "the 1st-person view");
		HookDisplays();
		REX::INFO("hooks: installed");
	}

	void OnMessage(SFSE::MessagingInterface::Message* a_msg)
	{
		if (!a_msg) return;
		if (a_msg->type == SFSE::MessagingInterface::kPostLoad) {
			const auto phone = REX::W32::GetModuleHandleW(L"PhoneTest.dll");
			const auto get = phone ? reinterpret_cast<StarPhone_GetAPI_t>(REX::W32::GetProcAddress(phone, "StarPhone_GetAPI")) : nullptr;
			g_phone = get ? get(STARPHONE_API_VERSION) : nullptr;
			if (!g_phone) {
				REX::WARN("StarPhone Pro Max not found (or too old): nothing to do");
				return;
			}
			InstallHooks();

			StarPhoneAppDesc d{};
			d.size = sizeof(d);
			d.id = kAppId;
			d.name_zh = d.name_en = "Sitzhaltung";
			d.icon = 0xE7C2;  // Move (Segoe Fluent Icons)
			d.drain = 0.05f;
			d.on_event = OnEvent;
			d.flags = STARPHONE_APP_HAS_SETTINGS;
			g_app = g_phone->RegisterApp(&d);
			if (g_app < 0) REX::ERROR("the phone did not add the app");
			else HideTile(reinterpret_cast<std::uintptr_t>(phone));
			ShowPage();
		} else if (a_msg->type == SFSE::MessagingInterface::kPostDataLoad && g_phone) {
			InstallAction();
			InstallInput();
			InstallLook();
			if (auto* src = RE::SaveLoadEvent::GetEventSource()) src->RegisterSink(&g_saveLoadSink);
			if (auto* src = RE::Spaceship::TakeOffEvent::GetEventSource()) src->RegisterSink(&g_takeOffSink);
			if (auto* src = RE::Spaceship::LandingEvent::GetEventSource()) src->RegisterSink(&g_landingSink);
			if (auto* src = RE::Spaceship::DockEvent::GetEventSource()) src->RegisterSink(&g_dockSink);
			if (auto* src = RE::Spaceship::GravJumpEvent::GetEventSource()) src->RegisterSink(&g_gravSink);
			if (auto* src = RE::Spaceship::FarTravelEvent::GetEventSource()) src->RegisterSink(&g_farSink);
			if (const auto* tasks = SFSE::GetTaskInterface()) tasks->AddPermanentTask([]() { Tick(); });
		}
	}
}

SFSE_PLUGIN_LOAD(const SFSE::LoadInterface* a_sfse)
{
	SFSE::Init(a_sfse, { .trampoline = true, .trampolineSize = 256 });
	if (const auto* msg = SFSE::GetMessagingInterface(); !msg || !msg->RegisterListener(OnMessage)) {
		REX::ERROR("could not register for SFSE messages");
	}
	return true;
}
