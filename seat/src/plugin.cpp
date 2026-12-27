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

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <iterator>
#include <mutex>
#include <new>
#include <numbers>
#include <sstream>
#include <string>
#include <vector>

namespace
{
	using Clock = std::chrono::steady_clock;
	using namespace std::chrono_literals;
	using Pose::Node;
	using Pose::Vec;

	constexpr const char* kStoreKey = "seat5";  // in the phone's store, per character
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
		bool          bodyHidden = false;  // the game hides the 1st-person body (player +0x112A bit 4)

		bool operator==(const Situation&) const = default;

		bool Flying() const
		{
			return shipHud || (camera >= RE::CameraState::kFlight && camera <= RE::CameraState::kShipCombatOrbit);
		}
		bool Seated() const { return occupied != 0 || Flying(); }
		// neither sitting down (0x0800) nor standing up (0x1800); seen in the log of 0.2.0
		bool Settled() const { return occupied != 0 && !Flying() && (state2 & 0x1800) == 0x1000; }
	} g_now;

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
		return s;
	}

	void LogSituation(const Situation& a_s)
	{
		REX::INFO("situation: phone {} | camera {} | furniture current {:08X} occupied {:08X} | state {:08X} {:08X} | ship HUD {} | body hidden {} | flying {} seated {}",
			a_s.phoneOut ? "out" : "away", a_s.camera >= 0 ? kCameraNames[a_s.camera] : "?", a_s.current, a_s.occupied, a_s.state1,
			a_s.state2, a_s.shipHud, a_s.bodyHidden, a_s.Flying(), a_s.Seated());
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

	std::uintptr_t State_Hook(void* a_1, void* a_2, void* a_3, void* a_4)
	{
		const auto r = g_stateOrig(a_1, a_2, a_3, a_4);
		LowerCamera();
		return r;
	}

	// the player's copy pairs { source, target } of the 1st-person arms: count at +0x1038, array at +0x1040
	template <class F>
	std::uint32_t ForPairs(F a_fn)
	{
		const auto base = reinterpret_cast<std::uintptr_t>(RE::PlayerCharacter::GetSingleton());
		const auto count = base ? ReadAt<std::uint32_t>(base + 0x1038) : 0;
		const auto pairs = base ? ReadPtr(base + 0x1040) : 0;
		if (!pairs || count > 4096) return 0;
		for (std::uint32_t k = 0; k < count; ++k) {
			const auto src = ReadPtr(pairs + std::uintptr_t(k) * 16);
			const auto dst = ReadPtr(pairs + std::uintptr_t(k) * 16 + 8);
			if (src && dst) a_fn(reinterpret_cast<RE::NiAVObject*>(src), reinterpret_cast<RE::NiAVObject*>(dst));
		}
		return count;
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

	RE::NiPointer<RE::NiAVObject> g_wrist;           // the bone the hand hangs on
	const char*                   g_via = "";        // how it was found
	bool                          g_searchLogged = false;

	void SetWrist(RE::NiAVObject* a_wrist, const char* a_via)
	{
		if (!a_wrist || !a_wrist->parent || a_wrist == g_wrist.get()) return;
		g_wrist = RE::NiPointer<RE::NiAVObject>(a_wrist);
		g_via = a_via;
		REX::INFO("search: hand '{}' found through {}", NameOf(a_wrist), a_via);
	}

	// From the task, while the phone is out: only below the player's own 1st-person skeleton.
	void FindWrist()
	{
		if (const auto model = PhoneModel(); model && model->parent->parent) {
			SetWrist(model->parent->parent, "the attach hook");
			return;
		}
		static Clock::time_point next{};
		const auto               now = Clock::now();
		if ((g_wrist && g_wrist->parent) || now < next) return;
		next = now + 500ms;

		const auto root = Root();
		if (!root) return;
		if (auto* model = FindByName(root.get(), kRootName); model && model->parent && model->parent->parent) {
			SetWrist(model->parent->parent, "the phone's name");
		} else if (auto* bone = FindByName(root.get(), "L_AnimObject1"); bone && bone->parent) {
			SetWrist(bone->parent, "the bone L_AnimObject1");
		} else if (auto* wrist = FindByName(root.get(), "L_Wrist")) {
			SetWrist(wrist, "its own name");
		} else if (!g_searchLogged) {
			g_searchLogged = true;
			REX::WARN("search: no hand below the 1st-person skeleton");
			LogTree("1st-person skeleton", root.get());
		}
	}

	// ---- the arm ----
	// The bones are found from the phone up: model root < L_AnimObject1 < L_Wrist < L_Forearm < L_Biceps < L_Clavicle, so
	// the 3rd-person skeleton is never touched. The game may draw the arm from the nodes or from the skeleton's pose
	// arrays, and decides that anew every frame; the pose therefore goes into every copy of the bones.

	struct Arm
	{
		RE::NiAVObject* bone[Pose::kBones]{};    // the nodes
		RE::NiAVObject* source[Pose::kBones]{};  // the nodes the animation fills, copied into the ones above
		Pose::Track     nodeTrack[Pose::kBones];
		Pose::Track     sourceTrack[Pose::kBones];
		Pose::Track     arrayTrack[Pose::kBones];
		std::uintptr_t  component = 0;  // the skeleton's pose component
		int             index[Pose::kBones] = { -1, -1, -1, -1 };  // the bones in its arrays
		bool            indexed = false;
	};

	std::mutex              g_armLock;  // everything below; the hooks run on job threads
	Arm                     g_arm;
	Pose::ArmPose           g_pose;
	Pose::Hold              g_hold;               // how the arm holds the phone while standing
	Node                    g_target[Pose::kBones]{};  // the same for the seat as it is now
	bool                    g_haveTarget = false;
	float                   g_weight = 0;
	std::atomic_bool        g_armLive{ false };
	std::atomic_uint32_t    g_animUpdates{ 0 }, g_poseUpdates{ 0 };

	bool Indexed()
	{
		return std::ranges::all_of(g_arm.index, [](int i) { return i >= 0; });
	}

	const Node* TargetOf(int a_bone) { return g_haveTarget ? &g_target[a_bone] : nullptr; }

	void ApplyNodes()
	{
		for (int b = 0; b < Pose::kBones; ++b) {
			if (g_arm.bone[b]) {
				Pose::Apply(AsNode(g_arm.bone[b]->local), g_arm.nodeTrack[b], { &g_arm.sourceTrack[b], &g_arm.arrayTrack[b] }, g_pose[b], g_weight, TargetOf(b));
			}
		}
	}

	// World transforms below a bone. Only objects of the bone's own class are descended into; geometry has no child array.
	void UpdateWorlds(RE::NiAVObject* a_obj, const void* a_nodeVtbl, int a_depth = 0)
	{
		if (!a_obj || !a_obj->parent || a_depth > 24) return;
		Pose::ComposeWorld(AsNode(a_obj->parent->world), AsNode(a_obj->local), AsNode(a_obj->world));
		const bool phone = std::strcmp(NameOf(a_obj), kRootName) == 0;
		if (!phone && *reinterpret_cast<const void* const*>(a_obj) != a_nodeVtbl) return;
		std::uint16_t count = 0;
		auto* const*  kids = Children(a_obj, count);
		for (std::uint16_t i = 0; kids && i < count && i < 64; ++i) {
			if (!kids[i]) continue;
			if (phone) Pose::ComposeWorld(AsNode(a_obj->world), AsNode(kids[i]->local), AsNode(kids[i]->world));
			else UpdateWorlds(kids[i], a_nodeVtbl, a_depth + 1);
		}
	}

	bool Written()
	{
		return std::ranges::any_of(g_arm.nodeTrack, &Pose::Track::have) || std::ranges::any_of(g_arm.sourceTrack, &Pose::Track::have) ||
		       std::ranges::any_of(g_arm.arrayTrack, &Pose::Track::have);
	}

	// The pose component (skeleton node +0x180): +0x10 block, whose +0x08 -> +0x10 are the local and +0x10 -> +0x10 the
	// model space transforms, +0x28 the parent indices (u16); +0x78 bone count (u16); +0x18 / +0x20 count and entries
	// { u16 index, node } of the nodes it feeds.
	struct Arrays
	{
		Node*          local = nullptr;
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
		a.local = reinterpret_cast<Node*>(ReadPtr(ReadPtr(block + 0x08) + 0x10));
		return a;
	}

	void FindIndices(int a_count)
	{
		g_arm.indexed = true;
		const auto n = ReadAt<std::uint32_t>(g_arm.component + 0x18);
		const auto entries = ReadPtr(g_arm.component + 0x20);
		if (!entries || n == 0 || n > 4096) {
			REX::WARN("arm: the pose component has no node map ({} entries)", n);
			return;
		}
		for (std::uint32_t k = 0; k < n; ++k) {
			const auto entry = entries + std::uintptr_t(k) * 0x10;
			const int  i = ReadAt<std::uint16_t>(entry);
			const auto node = ReadPtr(entry + 8);
			for (int b = 0; b < Pose::kBones; ++b) {
				if (node && node == reinterpret_cast<std::uintptr_t>(g_arm.bone[b]) && i < a_count) g_arm.index[b] = i;
			}
		}
		REX::INFO("arm: bones in the pose arrays: {} {} {} {}", g_arm.index[0], g_arm.index[1], g_arm.index[2], g_arm.index[3]);
	}

	// before the component computes
	void ApplyLocals()
	{
		const auto a = ArraysOf(g_arm.component);
		if (!a.local) return;
		if (!g_arm.indexed) FindIndices(a.count);
		if (!Indexed()) return;
		for (int b = 0; b < Pose::kBones; ++b) {
			Pose::Apply(a.local[g_arm.index[b]], g_arm.arrayTrack[b], { &g_arm.sourceTrack[b], &g_arm.nodeTrack[b] }, g_pose[b], g_weight, TargetOf(b));
		}
	}

	// After it computed: it can take the pose from elsewhere without reading the locals, so the model space transforms from
	// the clavicle down are made again, parents first (the arrays are not in that order).
	void ApplyModel()
	{
		if (g_weight <= 0.0F || !Indexed()) return;
		const auto a = ArraysOf(g_arm.component);
		if (!a.local || !a.model || !a.parents) return;
		static std::uint16_t parent[1024];
		static int           depth[1024];
		if (!SafeCopy(reinterpret_cast<const void*>(a.parents), parent, std::size_t(a.count) * 2)) return;
		const int top = g_arm.index[0];
		if (top >= a.count || parent[top] >= a.count) return;
		int deepest = 0;
		for (int i = 0; i < a.count; ++i) {
			depth[i] = -1;
			for (int j = i, d = 0; j < a.count && d < 64; j = parent[j], ++d) {
				if (j == top) {
					depth[i] = d;
					deepest = std::max(deepest, d);
					break;
				}
			}
		}
		for (int d = 0; d <= deepest; ++d) {
			for (int i = 0; i < a.count; ++i) {
				if (depth[i] != d) continue;
				Node local = a.local[i];
				for (int b = 0; b < Pose::kBones; ++b) {
					if (g_arm.index[b] != i) continue;
					Pose::Track t = g_arm.arrayTrack[b];
					Pose::Apply(local, t, { &g_arm.sourceTrack[b], &g_arm.nodeTrack[b] }, g_pose[b], g_weight, TargetOf(b));
				}
				Pose::ComposeWorld(a.model[parent[i]], local, a.model[i]);
			}
		}
	}

	// the component's update, vtable +0x10
	using PoseUpdate_t = std::uintptr_t (*)(void*, void*, void*, void*);
	struct ComponentHook
	{
		void**       vtbl = nullptr;
		PoseUpdate_t orig = nullptr;
	};
	ComponentHook g_componentHooks[4];

	std::uintptr_t PoseUpdate_Hook(void* a_component, void* a_2, void* a_3, void* a_4)
	{
		void** const vtbl = *reinterpret_cast<void***>(a_component);
		PoseUpdate_t orig = nullptr;
		for (const auto& h : g_componentHooks) {
			if (h.vtbl == vtbl) orig = h.orig;
		}
		const auto ours = [&] { return g_armLive && g_arm.component == reinterpret_cast<std::uintptr_t>(a_component); };
		if (g_armLive) {
			std::lock_guard lk(g_armLock);
			if (ours()) ApplyLocals();
		}
		const auto r = orig ? orig(a_component, a_2, a_3, a_4) : 0;
		if (g_armLive) {
			std::lock_guard lk(g_armLock);
			if (ours()) {
				++g_poseUpdates;
				const bool had = Written();
				ApplyModel();
				ApplyNodes();
				if (had || g_weight > 0.0F) UpdateWorlds(g_arm.bone[0], *reinterpret_cast<const void* const*>(g_arm.bone[0]));
			}
		}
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

	void FindComponent()
	{
		int depth = 0;
		for (auto* n = g_arm.bone[0]->parent; n && depth < 16; n = n->parent, ++depth) {
			const auto comp = ReadPtr(reinterpret_cast<std::uintptr_t>(n) + 0x180);
			if (!comp || !ArraysOf(comp).local) continue;
			void** const vtbl = *reinterpret_cast<void***>(comp);
			auto*        free = std::ranges::find_if(g_componentHooks, [&](const auto& h) { return h.vtbl == vtbl || !h.vtbl; });
			if (free == std::end(g_componentHooks)) return;
			if (!free->vtbl) {
				// orig first: the hook can run on another thread as soon as the slot is patched
				free->orig = reinterpret_cast<PoseUpdate_t>(vtbl[2]);
				free->vtbl = vtbl;
				void* old = nullptr;
				if (!PatchSlot(&vtbl[2], reinterpret_cast<void*>(&PoseUpdate_Hook), old)) {
					REX::ERROR("arm: the pose component could not be hooked");
					*free = {};
					return;
				}
			}
			g_arm.component = comp;
			REX::INFO("arm: pose component on '{}'", NameOf(n));
			return;
		}
		REX::INFO("arm: no pose component above the clavicle");
	}

	void FindSources()
	{
		int found = 0;
		ForPairs([&](RE::NiAVObject* a_src, RE::NiAVObject* a_dst) {
			for (int b = 0; b < Pose::kBones; ++b) {
				if (a_src != a_dst && a_dst == g_arm.bone[b]) {
					g_arm.source[b] = a_src;
					++found;
				}
			}
		});
		REX::INFO("arm: {} source nodes", found);
	}

	// Right after the animation update (AnimationManager vtable ID 467920, slot 4): the pose goes into the nodes everything
	// else is filled from.
	using AnimUpdate_t = void (*)(void*, void*);
	AnimUpdate_t g_animUpdateOrig = nullptr;

	void AnimUpdate_Hook(void* a_manager, void* a_data)
	{
		g_animUpdateOrig(a_manager, a_data);
		if (!g_armLive) return;
		++g_animUpdates;
		std::lock_guard lk(g_armLock);
		for (int b = 0; b < Pose::kBones; ++b) {
			if (g_arm.source[b]) Pose::Apply(AsNode(g_arm.source[b]->local), g_arm.sourceTrack[b], {}, g_pose[b], g_weight, TargetOf(b));
		}
	}

	void ForgetArm()
	{
		g_armLive = false;
		std::lock_guard lk(g_armLock);
		g_arm = {};
		g_weight = 0;
		g_haveTarget = false;
	}

	// the bones from the clavicle to the wrist
	bool ChainOf(RE::NiAVObject* (&a_chain)[Pose::kBones])
	{
		auto* n = g_wrist.get();
		for (int b = Pose::kBones - 1; b >= 0; --b) {
			if (!n) return false;
			a_chain[b] = n;
			n = n->parent;
		}
		return a_chain[0]->parent != nullptr;
	}

	// The arm's bones for the seat: seen from the lowered eyes, everything is where it is while standing.
	void AimAtHold(RE::NiAVObject* a_clavicle)  // g_armLock held
	{
		auto* camera = CameraRoot();
		if (!g_hold.have || !camera || !g_now.phoneOut || !g_now.Seated()) return;
		Node eye = AsNode(camera->world), clavicle{};
		eye.trans[2] -= g_cameraDrop;
		Pose::ComposeWorld(eye, g_hold.bone[0], clavicle);
		std::ranges::copy(g_hold.bone, g_target);
		g_target[0] = Pose::LocalOf(AsNode(a_clavicle->parent->world), clavicle);
		g_haveTarget = true;
	}

	// from the task, while the phone is held standing up
	bool TakeHold()
	{
		RE::NiAVObject* chain[Pose::kBones]{};
		auto*           camera = CameraRoot();
		if (!camera || !ChainOf(chain)) return false;
		const Vec d = Pose::Sub(Pose::TransOf(AsNode(chain[3]->world)), Pose::TransOf(AsNode(camera->world)));
		if (Pose::Dot(d, d) > 1.5F) return false;
		std::lock_guard lk(g_armLock);
		g_hold.bone[0] = Pose::LocalOf(AsNode(camera->world), AsNode(chain[0]->world));
		// from the world transforms: the pose component fills those alone, the nodes' own locals can be old
		for (int b = 1; b < Pose::kBones; ++b) g_hold.bone[b] = Pose::LocalOf(AsNode(chain[b - 1]->world), AsNode(chain[b]->world));
		g_hold.have = true;
		REX::INFO("hold: taken over from standing");
		return true;
	}

	// from the game's task queue: follow the bones above the hand, then pose the nodes
	void ArmTick(float a_weight)
	{
		RE::NiAVObject* chain[Pose::kBones]{};
		if (!ChainOf(chain)) return;

		std::lock_guard lk(g_armLock);
		if (!std::ranges::equal(chain, g_arm.bone)) {
			g_arm = {};
			std::ranges::copy(chain, g_arm.bone);
			REX::INFO("arm: {} < {} < {} < {} < {}", NameOf(chain[3]), NameOf(chain[2]), NameOf(chain[1]), NameOf(chain[0]), NameOf(chain[0]->parent));
			FindComponent();
			FindSources();
		}
		AimAtHold(chain[0]);
		g_weight = a_weight;
		g_armLive = true;
		const bool had = Written();
		ApplyNodes();
		if (had || a_weight > 0.0F) UpdateWorlds(chain[0], *reinterpret_cast<const void* const*>(chain[0]));
	}

	// ---- the settings app on the phone ----
	// Left / Right on a line changes it at once, so everything works with a controller alone. The six values count steps;
	// the pose itself is changed by the difference, as seen from the eyes at that moment.

	struct Line
	{
		const char* name;
		const char* sub;
		int         limit;  // steps either way
	};
	constexpr int   kLineCount = 7;
	constexpr int   kEyes = 6;  // the eyes' height; the lines before it are the arm's
	constexpr Line  kLines[kLineCount] = { { "Höhe", "runter / hoch", 40 }, { "Seite", "links / rechts", 40 }, { "Abstand", "näher / weiter weg", 40 },
		 { "Neigung", "nach vorn / nach hinten", 45 }, { "Drehung", "seitlich", 45 }, { "Kippen", "im / gegen den Uhrzeigersinn", 45 }, { "Blickhöhe", "runter / hoch", 30 } };
	constexpr float kMoveStep = 0.01F;  // metres
	constexpr float kEyesStep = 0.02F;
	constexpr int   kTurnStep = 2;       // degrees
	int             g_steps[kLineCount]{};
	Clock::time_point g_saveAt{};  // a change is written a second after the last one
	bool              g_contact = false;  // the arm was found
	bool              g_active = false;   // the pose is on it now: only then the lines can be changed

	std::atomic_bool  g_loaded = false;   // this character's settings were read

	Eyes::Level g_level;  // the task's

	std::string EyesText()
	{
		const int cm = int(std::lround(g_level.Drop() * 100.0F));
		if (!g_active) return "unverändert";
		return cm > 0 ? "um " + std::to_string(cm) + " cm gesenkt" : cm < 0 ? "um " + std::to_string(-cm) + " cm angehoben" : "unverändert";
	}

	std::string PageJson()
	{
		std::string p = R"({"id":"seat","title":"Sitzhaltung","blocks":[)";
		p += std::string(R"({"kv":["Arm",")") + (!g_contact ? "nicht erfasst" : !g_hold.have ? "Haltung im Stehen noch unbekannt" : g_active ? "wie im Stehen" : "Haltung im Stehen gemerkt") + R"("]},)";
		p += R"({"kv":["Blick",")" + EyesText() + R"("]},)";
		p += R"({"choice":["Automatisch","Immer","Aus"],"label":"Haltung anwenden","to":"mode:{i}","tabs":true,"selected":)" +
		     std::to_string(int(g_mode)) + "},";
		for (int i : { kEyes, 0, 1, 2, 3, 4, 5 }) {
			const int   v = g_steps[i];
			std::string value;
			if (i == kEyes) value = std::to_string(std::abs(v) * 2) + " cm";
			else if (i < 3) value = std::to_string(std::abs(v)) + " cm";
			else value = std::to_string(std::abs(v) * kTurnStep) + "°";
			if (v) value = (v < 0 ? "-" : "+") + value;
			p += std::string(R"({"slider":")") + kLines[i].name + R"(","sub":")" + value + " · " + kLines[i].sub + R"(","to":"adj:)" + std::to_string(i) +
			     R"(:{n}","min":)" + std::to_string(-kLines[i].limit) + R"(,"max":)" + std::to_string(kLines[i].limit) + R"(,"start":)" +
			     std::to_string(v) + "},";
		}
		p += R"({"link":"Zurücksetzen","to":"reset","sub":"Haltung ohne Anpassung"},)";
		p += R"({"note":"Automatisch hält den Blick auf Sitzhöhe und das StarPhone wie im Stehen. Hole es dafür einmal im Stehen heraus."}]})";
		return p;
	}

	void ShowPage()
	{
		if (g_app >= 0) g_phone->SetPage(g_app, PageJson().c_str());
	}

	// kept by the phone for the character being played
	void SavePose()
	{
		std::ostringstream out;
		{
			std::lock_guard lk(g_armLock);
			Pose::Save(out, g_pose);
			Pose::Save(out, g_hold);
		}
		out << "mode " << int(g_mode) << "\nsteps";
		for (int v : g_steps) out << ' ' << v;
		out << '\n';
		std::string steps;
		for (int v : g_steps) steps += " " + std::to_string(v);
		if (g_phone->StoreSet(g_app, STARPHONE_STORE_CHARACTER, kStoreKey, out.str().c_str()) == 0) REX::INFO("pose: saved, steps{}", steps);
		else REX::ERROR("pose: the phone did not save it");
	}

	void LoadPose()
	{
		Pose::ArmPose p;
		Pose::Hold    hold;
		int           mode = 0, steps[kLineCount]{};
		char          text[8192]{};
		if (g_phone->StoreGet(g_app, STARPHONE_STORE_CHARACTER, kStoreKey, text, sizeof(text)) < 0) {
			REX::INFO("pose: none saved for this character");
		} else {
			std::istringstream in(text);
			std::string        tag;
			bool               good = Pose::Load(in, p) && Pose::Load(in, hold) && (in >> tag >> mode) && tag == "mode" && mode >= 0 && mode <= 2 && (in >> tag) && tag == "steps";
			for (int i = 0; good && i < kLineCount; ++i) {
				good = bool(in >> steps[i]);
				steps[i] = std::clamp(steps[i], -kLines[i].limit, kLines[i].limit);
			}
			if (good) {
				REX::INFO("pose: loaded, mode {}, eyes {}, hold {}", mode, steps[kEyes], hold.have);
			} else {
				REX::WARN("pose: what was saved could not be read, not used");
				p = {};
				hold = {};
				mode = 0;
				std::ranges::fill(steps, 0);
			}
		}
		g_mode = Mode(mode);
		std::ranges::copy(steps, g_steps);
		std::lock_guard lk(g_armLock);
		g_pose = p;
		g_hold = hold;
	}

	bool ViewNow(Pose::View& a_view)  // g_armLock held
	{
		auto* camera = CameraRoot();
		if (!camera || !g_arm.bone[3]) return false;
		// a skeleton far from the camera lives in a space of its own: its root's axes are the view's there
		const auto root = Root();
		const Vec  hand = Pose::TransOf(AsNode(g_arm.bone[3]->world)), eye = Pose::TransOf(AsNode(camera->world));
		const Vec  off = Pose::Sub(hand, eye);
		a_view = Pose::ViewOf(AsNode(root && Pose::Dot(off, off) > 25.0F ? root->world : camera->world));
		return true;
	}

	void SetLine(int a_line, int a_steps)
	{
		a_steps = std::clamp(a_steps, -kLines[a_line].limit, kLines[a_line].limit);
		const int by = a_steps - g_steps[a_line];
		if (by == 0) return;
		if (a_line != kEyes) {
			std::lock_guard lk(g_armLock);
			Pose::View      view;
			if (!g_armLive || !ViewNow(view)) {
				REX::INFO("app: line {} not changed: no arm posed now", a_line);
				return;
			}
			const float amount = a_line < 3 ? by * kMoveStep : by * kTurnStep * std::numbers::pi_v<float> / 180.0F;
			Pose::Adjust(g_pose, view, AsNode(g_arm.bone[0]->parent->world), AsNode(g_arm.bone[2]->world), a_line, amount);
		}
		g_steps[a_line] = a_steps;
		g_saveAt = Clock::now() + 1s;
	}

	// "adj:<line>:..." -> line, else -1
	int LineOf(const std::string& a_target)
	{
		return a_target.size() >= 5 && a_target.starts_with("adj:") && a_target[4] >= '0' && a_target[4] <= '6' ? a_target[4] - '0' : -1;
	}

	std::int32_t OnEvent(void*, const StarPhoneEvent* a_event)
	{
		const std::string target = a_event->target ? a_event->target : "";
		const int         line = LineOf(target);
		if (a_event->type == STARPHONE_EVENT_OPEN) {
			ShowPage();
		} else if (a_event->type == STARPHONE_EVENT_KEY) {
			if (line < 0 || (a_event->key != STARPHONE_KEY_LEFT && a_event->key != STARPHONE_KEY_RIGHT)) return 0;
			SetLine(line, g_steps[line] + (a_event->key == STARPHONE_KEY_RIGHT ? 1 : -1));
			ShowPage();
			return 1;
		} else if (a_event->type == STARPHONE_EVENT_LINK) {
			if (line >= 0 && target.size() > 6) {
				SetLine(line, std::atoi(target.c_str() + 6));
			} else if (target.starts_with("mode:")) {
				g_mode = Mode(std::clamp(std::atoi(target.c_str() + 5), 0, 2));
				g_saveAt = Clock::now() + 1s;
				REX::INFO("app: mode {}", int(g_mode));
			} else if (target == "reset") {
				{
					std::lock_guard lk(g_armLock);
					g_pose = {};
				}
				std::ranges::fill(g_steps, 0);
				g_saveAt = Clock::now() + 1s;
			}
			ShowPage();
		}
		return 0;
	}

	// heights of everything, and where the hand is as seen from the eyes
	void LogPlace(const char* a_when)
	{
		auto*      camera = CameraRoot();
		auto*      player = RE::PlayerCharacter::GetSingleton();
		const auto root = Root();
		if (!camera || !player) return;
		const Node& c = AsNode(camera->world);
		const auto  v = Pose::ViewOf(c);
		const float feet = player->data.location.z;
		std::string hand = "none";
		if (g_wrist) {
			const Vec d = Pose::Sub(Pose::TransOf(AsNode(g_wrist->world)), v.eye);
			hand = std::format("right {:.3f} up {:.3f} forward {:.3f}", Pose::Dot(d, v.right), Pose::Dot(d, v.up), Pose::Dot(d, v.fwd));
		}
		std::string aim = "none";  // how far the hand is from where it should be
		if (g_haveTarget && g_wrist) {
			Node w = c, n{};
			w.trans[2] -= g_cameraDrop;
			for (const auto& b : g_hold.bone) Pose::ComposeWorld(w, b, n), w = n;
			const Vec d = Pose::Sub(Pose::TransOf(AsNode(g_wrist->world)), Pose::TransOf(w));
			aim = std::format("off {:.3f} {:.3f} {:.3f}", d[0], d[1], d[2]);
		}
		Vec         drawn{};
		std::string picture = "?";
		if (RenderedEye(drawn)) picture = std::format("{:.3f} (off {:.3f} {:.3f})", drawn[2] - feet, drawn[0] - c.trans[0], drawn[1] - c.trans[1]);
		const auto* lens = DrawnCamera();
		REX::INFO("{}: eyes own {:.3f} seat {} lowered {:.3f} | camera node {} | in the picture {} | root {} | hand {} | look {:.2f} | arm weight {:.2f} aim {} | updates root {} anim {} pose {}",
			a_when, c.trans[2] - feet, g_level.HaveSeat() ? std::format("{:.3f}", g_level.Seat()) : "?", g_level.Drop(),
			lens ? std::format("{:.3f} local {:.3f} {:.3f} {:.3f}", lens->world.translate.z - feet, lens->local.translate.x, lens->local.translate.y, lens->local.translate.z) : "none",
			picture, root ? std::format("{:.3f}", root->world.translate.z - feet) : "none", hand, v.fwd[2], g_weight, aim,
			g_rootUpdates.exchange(0), g_animUpdates.exchange(0), g_poseUpdates.exchange(0));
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
		in.raise = g_steps[kEyes] * kEyesStep * own * own * (3.0F - 2.0F * own);
		in.eyes = c.trans[2] - feet;
		in.dt = a_dt;
		g_level.Update(in);
		g_cameraDrop = g_level.Drop();
		LowerCamera();
	}

	// ---- every frame ----

	void Tick()
	{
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

		// the weight eases in and out over 0.35 s; the arm is let go once the pose is out of every copy of the bones
		static float             weight = 0;
		static Clock::time_point last = now, letGo{};
		const float              dt = std::min(0.1F, std::chrono::duration<float>(now - last).count());
		last = now;
		const bool out = g_now.phoneOut;
		if (out && !g_loaded) {
			g_loaded = true;
			LoadPose();
			ShowPage();
		}
		const bool want = out && (g_mode == Mode::kOn || (g_mode == Mode::kAuto && g_now.Seated()));
		if (out) FindWrist();
		const bool contact = g_wrist && g_wrist->parent;
		if (contact != g_contact || want != g_active) {
			g_contact = contact;
			g_active = want;
			ShowPage();
		}
		if (g_saveAt != Clock::time_point{} && now >= g_saveAt) {
			g_saveAt = {};
			if (g_loaded) SavePose();  // not into another character that was loaded meanwhile
		}
		// a while after it was taken out standing, before our pose could be on the arm
		static float held = 0;
		held = out && contact && !g_now.Seated() && !g_armLive && g_now.camera == int(RE::CameraState::kFirstPerson) ? held + dt : 0.0F;
		if (held > 1.5F && held < 1.8F && TakeHold()) {
			held = 1.8F;
			g_saveAt = now + 1s;
			ShowPage();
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
		if (!contact) {
			weight = 0;
			if (g_armLive) ForgetArm();
			return;
		}
		if (weight > 0.0F || want) {
			letGo = {};
			ArmTick(weight * weight * (3.0F - 2.0F * weight));
		} else if (g_armLive) {
			if (letGo == Clock::time_point{}) letGo = now + 500ms;
			ArmTick(0.0F);
			bool written = false;
			{
				std::lock_guard lk(g_armLock);
				written = Written();
			}
			if (!written || now >= letGo) ForgetArm();
		} else if (!out) {
			g_wrist.reset();  // looked up again when the phone comes out: the skeleton may be another one by then
			g_contact = false;
		}
	}

	// The scene the bones live in goes away with a load. The model's reference is dropped without a release: a release
	// after the scene is gone crashed the phone once (its author's note).
	void OnWorldGone()
	{
		g_worldGone = true;
		ForgetArm();
		{
			std::lock_guard lk(g_captureLock);
			new (&g_captured) RE::NiPointer<RE::NiAVObject>();
		}
		new (&g_wrist) RE::NiPointer<RE::NiAVObject>();
		{
			std::lock_guard lk(g_rootLock);
			new (&g_root) RE::NiPointer<RE::NiAVObject>();
		}
		g_cameraDrop = 0.0F;
		g_levelStale = true;
		g_loaded = false;  // maybe another character next
	}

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

		auto** slot = reinterpret_cast<void**>(REL::ID(467920).address()) + 4;
		g_animUpdateOrig = reinterpret_cast<AnimUpdate_t>(*slot);
		void* old = nullptr;
		if (!PatchSlot(slot, reinterpret_cast<void*>(&AnimUpdate_Hook), old)) REX::ERROR("hooks: the animation update could not be hooked");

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
			d.id = "the-commander-j.seat";
			d.name_zh = d.name_en = "Sitzhaltung";
			d.icon = 0xE7C2;  // Move (Segoe Fluent Icons)
			d.drain = 0.05f;
			d.on_event = OnEvent;
			g_app = g_phone->RegisterApp(&d);
			if (g_app < 0) REX::ERROR("the phone did not add the app");
			ShowPage();
		} else if (a_msg->type == SFSE::MessagingInterface::kPostDataLoad && g_phone) {
			if (auto* src = RE::SaveLoadEvent::GetEventSource()) src->RegisterSink(&g_saveLoadSink);
			if (const auto* tasks = SFSE::GetTaskInterface()) tasks->AddPermanentTask([]() { Tick(); });
		}
	}
}

SFSE_PLUGIN_LOAD(const SFSE::LoadInterface* a_sfse)
{
	SFSE::Init(a_sfse, { .trampoline = true, .trampolineSize = 128 });
	if (const auto* msg = SFSE::GetMessagingInterface(); !msg || !msg->RegisterListener(OnMessage)) {
		REX::ERROR("could not register for SFSE messages");
	}
	return true;
}
