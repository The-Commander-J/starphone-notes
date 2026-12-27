// StarPhone Seat (test build): an own arm pose for StarPhone Pro Max while the player sits, set in an app on the phone.
// The phone's own files stay as they are.
//
// The way the arm bones are found and posed comes from tuner.cpp of StarPhone Pro Max (Stevenzsc, GPL-3.0), where it
// makes the photo pose; addresses and layouts below were found by its author for Starfield 1.16.244. This plugin is
// GPL-3.0 as well.

#include "RE/Starfield.h"
#include "SFSE/SFSE.h"

#include "StarPhoneAPI.h"
#include "pose.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <fstream>
#include <mutex>
#include <new>
#include <numbers>
#include <string>
#include <vector>

namespace
{
	using Clock = std::chrono::steady_clock;
	using namespace std::chrono_literals;
	using Pose::Node;
	using Pose::Vec;

	constexpr const char* kPosePath = "Data\\SFSE\\Plugins\\StarPhoneSeat_pose.txt";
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

	// ---- the hand that holds the phone ----
	// The attach hook alone did not find it in the first test, so there are more ways, tried in this order: the model from
	// the hook; the model by name in the scene; the 1st-person bones in the player's copy pairs; the bone by name.

	RE::NiAVObject* FindByName(RE::NiAVObject* a_top, const char* a_name)
	{
		if (!a_top) return nullptr;
		// GetObjectByName is at vtable +0x1F0 for 1.16.244, not where CommonLibSF has it
		using fn_t = RE::NiAVObject* (*)(RE::NiAVObject*, const RE::BSFixedString*);
		const RE::BSFixedString name{ a_name };
		return reinterpret_cast<fn_t>((*reinterpret_cast<void***>(a_top))[0x1F0 / 8])(a_top, &name);
	}

	RE::NiAVObject* TopOf(RE::NiAVObject* a_obj)
	{
		for (int d = 0; a_obj && a_obj->parent && d < 64; ++d) a_obj = a_obj->parent;
		return a_obj;
	}

	RE::NiAVObject* CameraRoot()
	{
		auto* cam = RE::PlayerCamera::GetSingleton();
		return cam && cam->cameraRoot ? cam->cameraRoot.get() : nullptr;
	}

	RE::NiAVObject* PlayerModel()
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!player) return nullptr;
		const auto  guard = player->loadedData.LockRead();
		const auto* data = *guard;
		return data && data->data3D ? data->data3D.get() : nullptr;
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

	// from the task, while the phone is out
	void FindWrist()
	{
		if (const auto model = PhoneModel(); model && model->parent->parent) {
			SetWrist(model->parent->parent, "the attach hook");
			return;
		}
		if (g_wrist && g_wrist->parent) return;
		static Clock::time_point next{};
		const auto               now = Clock::now();
		if (now < next) return;
		next = now + 500ms;

		auto* const body = TopOf(PlayerModel());
		auto* const view = TopOf(CameraRoot());
		for (auto* top : { view, body }) {
			auto* model = FindByName(top, kRootName);
			if (model && model->parent && model->parent->parent) {
				SetWrist(model->parent->parent, "the phone's name in the scene");
				return;
			}
		}
		RE::NiAVObject* wrist = nullptr;
		const auto      pairs = ForPairs([&](RE::NiAVObject*, RE::NiAVObject* a_dst) {
            if (!wrist && std::strcmp(NameOf(a_dst), "L_Wrist") == 0) wrist = a_dst;
        });
		if (wrist) {
			SetWrist(wrist, "the player's bone pairs");
			return;
		}
		for (auto* top : { view, body }) {
			if (auto* bone = FindByName(top, "L_AnimObject1"); bone && bone->parent) {
				SetWrist(bone->parent, "the bone's name in the scene");
				return;
			}
		}
		if (!g_searchLogged) {
			g_searchLogged = true;
			REX::WARN("search: hand not found; {} bone pairs", pairs);
			LogTree("scene of the player's model", body);
			LogTree("scene of the camera", view);
			LogTree("camera", CameraRoot());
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
	float                   g_weight = 0;
	std::atomic_bool        g_armLive{ false };
	std::atomic_uint32_t    g_animUpdates{ 0 }, g_poseUpdates{ 0 };

	bool Indexed()
	{
		return std::ranges::all_of(g_arm.index, [](int i) { return i >= 0; });
	}

	void ApplyNodes()
	{
		for (int b = 0; b < Pose::kBones; ++b) {
			if (g_arm.bone[b]) {
				Pose::Apply(AsNode(g_arm.bone[b]->local), g_arm.nodeTrack[b], { &g_arm.sourceTrack[b], &g_arm.arrayTrack[b] }, g_pose[b], g_weight);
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
			Pose::Apply(a.local[g_arm.index[b]], g_arm.arrayTrack[b], { &g_arm.sourceTrack[b], &g_arm.nodeTrack[b] }, g_pose[b], g_weight);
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
					Pose::Apply(local, t, { &g_arm.sourceTrack[b], &g_arm.nodeTrack[b] }, g_pose[b], g_weight);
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
			if (g_arm.source[b]) Pose::Apply(AsNode(g_arm.source[b]->local), g_arm.sourceTrack[b], {}, g_pose[b], g_weight);
		}
	}

	void ForgetArm()
	{
		g_armLive = false;
		std::lock_guard lk(g_armLock);
		g_arm = {};
		g_weight = 0;
	}

	// from the game's task queue: follow the bones above the hand, then pose the nodes
	void ArmTick(float a_weight)
	{
		RE::NiAVObject* chain[Pose::kBones]{};
		auto*           n = g_wrist.get();
		for (int b = Pose::kBones - 1; b >= 0 && n; --b, n = n->parent) chain[b] = n;
		if (!chain[0] || !chain[0]->parent) return;

		std::lock_guard lk(g_armLock);
		if (!std::ranges::equal(chain, g_arm.bone)) {
			g_arm = {};
			std::ranges::copy(chain, g_arm.bone);
			REX::INFO("arm: {} < {} < {} < {} < {}", NameOf(chain[3]), NameOf(chain[2]), NameOf(chain[1]), NameOf(chain[0]), NameOf(chain[0]->parent));
			FindComponent();
			FindSources();
		}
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
	constexpr Line  kLines[6] = { { "Höhe", "runter / hoch", 80 }, { "Seite", "links / rechts", 80 }, { "Abstand", "näher / weiter weg", 80 },
		 { "Neigung", "nach vorn / nach hinten", 45 }, { "Drehung", "seitlich", 45 }, { "Kippen", "im / gegen den Uhrzeigersinn", 45 } };
	constexpr float kMoveStep = 0.005F;  // metres
	constexpr int   kTurnStep = 2;       // degrees
	int             g_steps[6]{};
	Clock::time_point g_saveAt{};  // a change is written a second after the last one
	bool              g_contact = false;  // the arm was found
	bool              g_active = false;   // the pose is on it now: only then the lines can be changed

	std::string PageJson()
	{
		std::string p = R"({"id":"seat","title":"Sitzhaltung","blocks":[)";
		p += std::string(R"({"kv":["Arm",")") + (!g_contact ? "nicht erfasst" : g_active ? "erfasst, Haltung aktiv" : "erfasst, Haltung ruht") + R"("]},)";
		p += R"({"choice":["Automatisch","Immer","Aus"],"label":"Haltung anwenden","to":"mode:{i}","tabs":true,"selected":)" +
		     std::to_string(int(g_mode)) + "},";
		for (int i = 0; i < 6; ++i) {
			const int   v = g_steps[i];
			std::string value;
			if (i < 3) value = std::to_string(std::abs(v) / 2) + (v % 2 ? ",5" : "") + " cm";
			else value = std::to_string(std::abs(v) * kTurnStep) + "°";
			if (v) value = (v < 0 ? "-" : "+") + value;
			p += std::string(R"({"slider":")") + kLines[i].name + R"(","sub":")" + value + " · " + kLines[i].sub + R"(","to":"adj:)" + std::to_string(i) +
			     R"(:{n}","min":)" + std::to_string(-kLines[i].limit) + R"(,"max":)" + std::to_string(kLines[i].limit) + R"(,"start":)" +
			     std::to_string(v) + "},";
		}
		p += R"({"link":"Zurücksetzen","to":"reset","sub":"Haltung ohne Anpassung"},)";
		p += R"({"note":"Automatisch wirkt nur im Sitzen. Änderungen werden übernommen."}]})";
		return p;
	}

	void ShowPage()
	{
		if (g_app >= 0) g_phone->SetPage(g_app, PageJson().c_str());
	}

	void SavePose()
	{
		std::ofstream out(kPosePath, std::ios::trunc);
		{
			std::lock_guard lk(g_armLock);
			Pose::Save(out, g_pose);
		}
		out << "mode " << int(g_mode) << "\nsteps";
		for (int v : g_steps) out << ' ' << v;
		out << '\n';
		out.flush();
		if (out) REX::INFO("pose: saved, steps {} {} {} {} {} {}", g_steps[0], g_steps[1], g_steps[2], g_steps[3], g_steps[4], g_steps[5]);
		else REX::ERROR("pose: could not write {}", kPosePath);
	}

	void LoadPose()
	{
		std::ifstream in(kPosePath);
		if (!in) {
			REX::INFO("pose: none saved yet");
			return;
		}
		Pose::ArmPose p;
		if (!Pose::Load(in, p)) {
			REX::WARN("pose: {} could not be read, not used", kPosePath);
			return;
		}
		std::string tag;
		int         mode = 0;
		if (in >> tag >> mode && tag == "mode" && mode >= 0 && mode <= 2) g_mode = Mode(mode);
		if (in >> tag && tag == "steps") {
			for (int i = 0; i < 6; ++i) {
				int v = 0;
				if (in >> v) g_steps[i] = std::clamp(v, -kLines[i].limit, kLines[i].limit);
			}
		}
		std::lock_guard lk(g_armLock);
		g_pose = p;
		REX::INFO("pose: loaded, mode {}", int(g_mode));
	}

	bool ViewNow(Pose::View& a_view)  // g_armLock held
	{
		auto* camera = CameraRoot();
		if (!camera || !g_arm.bone[3]) return false;
		a_view = Pose::ViewOf(AsNode(camera->world), Pose::TransOf(AsNode(g_arm.bone[3]->world)));
		return true;
	}

	void SetLine(int a_line, int a_steps)
	{
		a_steps = std::clamp(a_steps, -kLines[a_line].limit, kLines[a_line].limit);
		const int by = a_steps - g_steps[a_line];
		if (by == 0) return;
		{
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
		return a_target.size() >= 5 && a_target.starts_with("adj:") && a_target[4] >= '0' && a_target[4] <= '5' ? a_target[4] - '0' : -1;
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

	// where the hand is, seen from the eyes: the same numbers standing and seated show how far the pose is off
	void LogPlace()
	{
		auto* camera = CameraRoot();
		if (!camera || !g_wrist) return;
		const Node& c = AsNode(camera->world);
		const Vec   at = Pose::TransOf(AsNode(g_wrist->world));
		const auto  v = Pose::ViewOf(c, at);
		const Vec   d = Pose::Sub(at, v.eye);
		REX::INFO("place: hand right {:.3f} up {:.3f} forward {:.3f} | level {:.2f} | weight {:.2f} | updates anim {} pose {} | camera {:.2f} {:.2f} {:.2f} / {:.2f} {:.2f} {:.2f} / {:.2f} {:.2f} {:.2f}",
			Pose::Dot(d, v.right), Pose::Dot(d, v.up), Pose::Dot(d, v.fwd), v.fwd[2], g_weight, g_animUpdates.exchange(0), g_poseUpdates.exchange(0),
			c.rot[0][0], c.rot[0][1], c.rot[0][2], c.rot[1][0], c.rot[1][1], c.rot[1][2], c.rot[2][0], c.rot[2][1], c.rot[2][2]);
	}

	// ---- every frame ----

	std::atomic_bool g_worldGone{ false };  // a load, or leaving: until a load succeeded

	void Tick()
	{
		if (g_worldGone) return;
		const auto now = Clock::now();

		static Clock::time_point nextLook{}, nextPlace{};
		if (now >= nextLook) {
			nextLook = now + 100ms;
			const auto s = Look();
			if (s != g_now) {
				// the state bits change with every step: they are logged with the rest, not on their own
				auto was = g_now;
				was.state1 = s.state1, was.state2 = s.state2;
				if (was != s) LogSituation(s);
				g_now = s;
			}
		}

		// the weight eases in and out over 0.35 s; the arm is let go once the pose is out of every copy of the bones
		static float             weight = 0;
		static Clock::time_point last = now, letGo{};
		const float              dt = std::min(0.1F, std::chrono::duration<float>(now - last).count());
		last = now;
		const bool out = g_now.phoneOut;
		const bool want = out && (g_mode == Mode::kOn || (g_mode == Mode::kAuto && g_now.Seated()));
		if (out) FindWrist();
		const bool contact = g_wrist && g_wrist->parent;
		if (contact != g_contact || (contact && want) != g_active) {
			g_contact = contact;
			g_active = contact && want;
			ShowPage();
		}
		if (g_saveAt != Clock::time_point{} && now >= g_saveAt) {
			g_saveAt = {};
			SavePose();
		}
		weight = std::clamp(weight + (want ? dt : -dt) / 0.35F, 0.0F, 1.0F);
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
		if (out && now >= nextPlace) {
			nextPlace = now + 3s;
			LogPlace();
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
			LoadPose();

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
	SFSE::Init(a_sfse, { .trampoline = true, .trampolineSize = 64 });
	if (const auto* msg = SFSE::GetMessagingInterface(); !msg || !msg->RegisterListener(OnMessage)) {
		REX::ERROR("could not register for SFSE messages");
	}
	return true;
}
