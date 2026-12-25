// StarPhone Seat (test build): an own arm pose for StarPhone Pro Max while the player sits, tuned with the numpad, and a
// log of what the game allows in the pilot seat. The phone's own files stay as they are.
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

extern "C" __declspec(dllimport) short __stdcall GetAsyncKeyState(int a_vkey);

namespace
{
	using Clock = std::chrono::steady_clock;
	using namespace std::chrono_literals;
	using Pose::Node;
	using Pose::Vec;

	constexpr const char* kIniPath = "Data\\SFSE\\Plugins\\StarPhoneSeat.ini";
	constexpr const char* kPosePath = "Data\\SFSE\\Plugins\\StarPhoneSeat_pose.txt";
	constexpr const char* kRootName = "PhoneAnimObjectRoot";  // the phone's model root

	enum class Mode
	{
		kAuto,  // the seated pose while the game says the player uses a seat
		kOn,    // always (when the seat is not recognised)
		kOff,
	};

	struct Options
	{
		int  modeKey = 0x79;   // F10
		int  probeKey = 0x2D;  // Insert
		bool tune = true;
		Mode mode = Mode::kAuto;
	} g_opt;

	const StarPhoneAPI* g_phone = nullptr;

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

	// Debug.Notification (ID 117311)
	void Notify(const char* a_utf8)
	{
		RE::BSFixedString text{ a_utf8 };
		using fn_t = void (*)(void*, std::uint32_t, void*, const RE::BSFixedString*);
		static REL::Relocation<fn_t> fn{ REL::ID(117311) };
		fn(nullptr, 0, nullptr, &text);
	}

	bool MenuOpen(const char* a_name)
	{
		auto* ui = RE::UI::GetSingleton();
		return ui && ui->IsMenuOpen(RE::BSFixedString{ a_name });
	}

	bool Pressed(int a_vk, bool& a_was)
	{
		const bool down = (GetAsyncKeyState(a_vk) & 0x8000) != 0;
		const bool edge = down && !a_was;
		a_was = down;
		return edge;
	}

	void LoadOptions()
	{
		std::ifstream in(kIniPath);
		std::string   line;
		while (std::getline(in, line)) {
			const auto eq = line.find('=');
			if (eq == std::string::npos || line[0] == ';' || line[0] == '#') continue;
			const auto name = line.substr(0, eq);
			const int  v = int(std::strtol(line.c_str() + eq + 1, nullptr, 0));
			if (name == "mode_key" && v > 0 && v < 0xFF) g_opt.modeKey = v;
			else if (name == "probe_key" && v > 0 && v < 0xFF) g_opt.probeKey = v;
			else if (name == "tune") g_opt.tune = v != 0;
			else if (name == "mode" && v >= 0 && v <= 2) g_opt.mode = Mode(v);
		}
		REX::INFO("options: mode_key 0x{:X} probe_key 0x{:X} tune {} mode {}", g_opt.modeKey, g_opt.probeKey, g_opt.tune, int(g_opt.mode));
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
	std::atomic_uint32_t          g_attached{ 0 };

	bool Attach_Hook(void* a_ctx, void** a_model)
	{
		const bool result = g_attachOrig(a_ctx, a_model);
		if (a_model && *a_model) {
			auto*       obj = static_cast<RE::NiAVObject*>(*a_model);
			const char* n = obj->name.c_str();
			if (n && std::strcmp(n, kRootName) == 0) {
				std::lock_guard lk(g_captureLock);
				g_captured = RE::NiPointer<RE::NiAVObject>(obj);
				++g_attached;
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

	// right, up, forward of the view in world space, picked from the camera's axes so its matrix convention does not matter
	bool CameraAxes(const Vec& a_object, Vec& a_eye, Vec& a_right, Vec& a_up, Vec& a_fwd)
	{
		auto* cam = RE::PlayerCamera::GetSingleton();
		auto* root = cam && cam->cameraRoot ? cam->cameraRoot.get() : nullptr;
		if (!root) return false;
		const Node& w = AsNode(root->world);
		a_eye = Pose::TransOf(w);
		const Vec dir = Pose::Norm(Pose::Sub(a_object, a_eye));
		const Vec axes[3] = { { w.rot[0][0], w.rot[1][0], w.rot[2][0] }, { w.rot[0][1], w.rot[1][1], w.rot[2][1] }, { w.rot[0][2], w.rot[1][2], w.rot[2][2] } };
		int       f = 0;
		for (int i = 1; i < 3; ++i) {
			if (std::abs(Pose::Dot(axes[i], dir)) > std::abs(Pose::Dot(axes[f], dir))) f = i;
		}
		const int a = (f + 1) % 3, b = (f + 2) % 3;
		const int u = std::abs(axes[a][2]) >= std::abs(axes[b][2]) ? a : b;
		a_fwd = Pose::Scale(axes[f], Pose::Dot(axes[f], dir) >= 0 ? 1.0F : -1.0F);
		a_up = Pose::Scale(axes[u], axes[u][2] >= 0 ? 1.0F : -1.0F);
		a_right = Pose::Cross(a_fwd, a_up);
		return true;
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
		RE::NiAVObject* phone = nullptr;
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
		const bool phone = a_obj == g_arm.phone;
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

	// the player's copy pairs { source, target }: count at +0x1038, array at +0x1040
	void FindSources()
	{
		const auto base = reinterpret_cast<std::uintptr_t>(RE::PlayerCharacter::GetSingleton());
		const auto count = base ? ReadAt<std::uint32_t>(base + 0x1038) : 0;
		const auto pairs = base ? ReadPtr(base + 0x1040) : 0;
		int        found = 0;
		for (std::uint32_t k = 0; pairs && k < count && count <= 4096; ++k) {
			const auto src = ReadPtr(pairs + std::uintptr_t(k) * 16);
			const auto dst = ReadPtr(pairs + std::uintptr_t(k) * 16 + 8);
			for (int b = 0; b < Pose::kBones; ++b) {
				if (src && dst && src != dst && dst == reinterpret_cast<std::uintptr_t>(g_arm.bone[b])) {
					g_arm.source[b] = reinterpret_cast<RE::NiAVObject*>(src);
					++found;
				}
			}
		}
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

	// from the game's task queue: follow the bones above the phone, then pose the nodes
	void ArmTick(RE::NiAVObject* a_phone, float a_weight)
	{
		RE::NiAVObject* chain[Pose::kBones]{};
		auto*           n = a_phone->parent ? a_phone->parent->parent : nullptr;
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
		g_arm.phone = a_phone;
		g_weight = a_weight;
		g_armLive = true;
		const bool had = Written();
		ApplyNodes();
		if (had || a_weight > 0.0F) UpdateWorlds(chain[0], *reinterpret_cast<const void* const*>(chain[0]));
	}

	// ---- tuning with the numpad ----

	constexpr const char* kPartNames[] = { "ganzer Arm", "Oberarm", "Unterarm", "Handgelenk" };
	int                   g_part = 0;  // 0 moves the whole arm at the shoulder, 1..3 turn that bone

	void Say(const std::string& a_text)
	{
		REX::INFO("tune: {}", a_text);
		Notify(a_text.c_str());
	}

	void SavePose()
	{
		std::ofstream out(kPosePath, std::ios::trunc);
		{
			std::lock_guard lk(g_armLock);
			Pose::Save(out, g_pose);
		}
		out.flush();
		Say(out ? "Haltung gespeichert" : "Haltung konnte nicht gespeichert werden");
	}

	void LoadPose()
	{
		std::ifstream in(kPosePath);
		if (!in) {
			REX::INFO("pose: no {} yet, the arm stays as animated until one is saved", kPosePath);
			return;
		}
		std::lock_guard lk(g_armLock);
		if (Pose::Load(in, g_pose)) REX::INFO("pose: loaded from {}", kPosePath);
		else REX::WARN("pose: {} could not be read, not used", kPosePath);
	}

	void Step(int a_vk, bool a_coarse, RE::NiAVObject* a_phone)
	{
		std::lock_guard lk(g_armLock);
		if (!g_arm.bone[0]) return;
		if (g_part == 0 && a_vk >= 0x62 && a_vk <= 0x69 && a_vk != 0x63) {
			Vec eye, right, up, fwd;
			if (!CameraAxes(Pose::TransOf(AsNode(a_phone->world)), eye, right, up, fwd)) return;
			const float s = a_coarse ? 0.02F : 0.004F;  // metres
			Vec         move{ 0, 0, 0 };
			switch (a_vk) {
			case 0x64: move = Pose::Scale(right, -s); break;  // 4
			case 0x66: move = Pose::Scale(right, s); break;   // 6
			case 0x68: move = Pose::Scale(up, s); break;      // 8
			case 0x62: move = Pose::Scale(up, -s); break;     // 2
			case 0x67: move = Pose::Scale(fwd, -s); break;    // 7 closer
			case 0x69: move = Pose::Scale(fwd, s); break;     // 9 farther
			default: return;
			}
			const Node& parent = AsNode(g_arm.bone[0]->parent->world);
			const Vec   local = Pose::Scale(Pose::Mul(Pose::RotOf(parent), move), parent.scale > 1e-6F ? 1.0F / parent.scale : 1.0F);
			g_pose[0].trans = Pose::Add(g_pose[0].trans, local);
			return;
		}
		const float turn = (a_coarse ? 5.0F : 1.0F) * std::numbers::pi_v<float> / 180.0F;
		int         axis = 0;
		float       sign = 1;
		switch (a_vk) {
		case 0x68: axis = 0, sign = 1; break;   // 8
		case 0x62: axis = 0, sign = -1; break;  // 2
		case 0x64: axis = 1, sign = 1; break;   // 4
		case 0x66: axis = 1, sign = -1; break;  // 6
		case 0x67: axis = 2, sign = 1; break;   // 7
		case 0x69: axis = 2, sign = -1; break;  // 9
		case 0x61: axis = 0, sign = 1; break;   // 1  (these six also turn the whole arm at the shoulder)
		case 0x63: axis = 0, sign = -1; break;  // 3
		case 0x6F: axis = 1, sign = 1; break;   // /
		case 0x6A: axis = 1, sign = -1; break;  // *
		case 0x6D: axis = 2, sign = 1; break;   // -
		case 0x6B: axis = 2, sign = -1; break;  // +
		default: return;
		}
		g_pose[g_part].rot = Pose::Orthonormal(Pose::Mul(g_pose[g_part].rot, Pose::AxisAngle(axis, sign * turn)));
	}

	void TuneTick(RE::NiAVObject* a_phone)
	{
		static bool              was[0x70 - 0x60]{};
		static Clock::time_point repeat{};
		const auto               now = Clock::now();
		const bool               coarse = (GetAsyncKeyState(0x11) & 0x8000) != 0;  // Ctrl
		bool                     stepped = false;
		for (int vk = 0x60; vk < 0x70; ++vk) {
			const bool pressed = Pressed(vk, was[vk - 0x60]);
			if (!was[vk - 0x60]) continue;
			if (vk == 0x6E) {  // . next part
				if (pressed) {
					g_part = (g_part + 1) % int(std::size(kPartNames));
					Say(std::string("Haltung: ") + kPartNames[g_part]);
				}
			} else if (vk == 0x60) {  // 0 this part back to the animation
				if (pressed) {
					{
						std::lock_guard lk(g_armLock);
						g_pose[g_part] = {};
					}
					Say(std::string("Zurückgesetzt: ") + kPartNames[g_part]);
				}
			} else if (vk == 0x65) {  // 5 save
				if (pressed) SavePose();
			} else if (pressed || now >= repeat) {
				Step(vk, coarse, a_phone);
				stepped = true;
			}
		}
		if (stepped) repeat = now + 60ms;
	}

	// ---- the pilot seat ----
	// The phone comes out through the game's action ActionDataSlateOpen. The probe asks for the same action itself and
	// writes down the answer and the animation event the game picked. If the action is refused, the event goes straight to
	// the player's animation graph, past the action's conditions. Pressed again, it puts the slate away.

	constexpr std::uint32_t kOpenAction = 0x0001901F;
	constexpr std::uint32_t kCloseAction = 0x000222CD;

	struct ActionData  // as the game's SecurityMenu builds it on the stack
	{
		void*         vtblInput;
		void*         source;
		void*         target;
		RE::TESForm*  action;
		std::uint64_t unk20;
		void*         vtblOutput;
		void*         event;  // BSFixedString: the picked idle's event
		void*         str38;
		std::uint8_t  rest[0x40];
	};
	static_assert(offsetof(ActionData, vtblOutput) == 0x28 && offsetof(ActionData, event) == 0x30 && sizeof(ActionData) == 0x80);

	bool PerformAction(std::uint32_t a_form, std::string& a_event)
	{
		static REL::Relocation<bool (**)(ActionData*)> perform{ REL::ID(936442) };
		static REL::Relocation<void*>                  input{ REL::ID(393262) }, output{ REL::ID(393260) };
		auto*                                          player = RE::PlayerCharacter::GetSingleton();
		auto*                                          form = RE::TESForm::LookupByID(a_form);
		if (!player || !form || !*perform) return false;
		ActionData d{};
		d.vtblInput = reinterpret_cast<void*>(input.address());
		d.vtblOutput = reinterpret_cast<void*>(output.address());
		d.source = player;
		d.action = form;
		const bool ok = (*perform)(&d);
		if (d.event) {
			if (const char* s = reinterpret_cast<const RE::BSFixedString*>(&d.event)->c_str()) a_event = s;
		}
		return ok;
	}

	bool SendGraphEvent(const char* a_event)
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!player) return false;
		const RE::BSFixedString event{ a_event };
		const auto              holder = reinterpret_cast<std::uintptr_t>(player) + 0x60;
		using Notify_t = bool (*)(std::uintptr_t, const RE::BSFixedString*, std::uintptr_t);
		return (*reinterpret_cast<Notify_t* const*>(holder))[1](holder, &event, 0);
	}

	bool              g_probeOut = false;
	Clock::time_point g_probeReport{};
	std::uint32_t     g_probeAttached = 0;

	void Probe()
	{
		LogSituation(g_now);
		const bool  open = !g_probeOut;
		std::string event;
		g_probeAttached = g_attached;
		const bool ok = PerformAction(open ? kOpenAction : kCloseAction, event);
		REX::INFO("probe: {} action {} , event '{}'", open ? "open" : "close", ok ? "accepted" : "REFUSED", event);
		bool sent = false;
		if (!ok) {
			if (event.empty()) event = open ? "DataSlateOpen" : "DataSlateClose";
			sent = SendGraphEvent(event.c_str());
			REX::INFO("probe: event '{}' sent to the animation graph: {}", event, sent ? "accepted" : "REFUSED");
		}
		g_probeOut = open && (ok || sent);
		g_probeReport = open ? Clock::now() + 2s : Clock::time_point{};
		Notify(!open ? "Prüfung beendet" : ok || sent ? "Prüfung: Gerät angefordert" : "Prüfung: nicht möglich");
	}

	// where the phone is, seen from the eyes: the same numbers standing and seated show how far the pose is off
	void LogPlace(RE::NiAVObject* a_phone)
	{
		Vec eye, right, up, fwd;
		const Vec at = Pose::TransOf(AsNode(a_phone->world));
		if (!CameraAxes(at, eye, right, up, fwd)) return;
		const Vec d = Pose::Sub(at, eye);
		REX::INFO("place: phone right {:.3f} up {:.3f} forward {:.3f} | view up/down {:.2f} | weight {:.2f} part {} | updates anim {} pose {}",
			Pose::Dot(d, right), Pose::Dot(d, up), Pose::Dot(d, fwd), fwd[2], g_weight, g_part, g_animUpdates.exchange(0), g_poseUpdates.exchange(0));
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

		const bool  menu = MenuOpen("Console") || MenuOpen("PauseMenu") || MenuOpen("MainMenu") || MenuOpen("LoadingMenu");
		static bool wasMode = false, wasProbe = false;
		if (Pressed(g_opt.modeKey, wasMode) && !menu) {
			g_opt.mode = Mode((int(g_opt.mode) + 1) % 3);
			Say(g_opt.mode == Mode::kAuto ? "Sitzhaltung: automatisch" : g_opt.mode == Mode::kOn ? "Sitzhaltung: immer" : "Sitzhaltung: aus");
		}
		if (Pressed(g_opt.probeKey, wasProbe) && !menu && !g_now.phoneOut && (g_now.Seated() || g_probeOut)) Probe();

		const auto model = PhoneModel();
		if (g_probeReport != Clock::time_point{} && now >= g_probeReport) {
			g_probeReport = {};
			REX::INFO("probe: 2 s later the phone's model is {}", g_attached != g_probeAttached ? "in the hand" : "NOT in the hand");
			LogSituation(g_now);
			if (model) LogPlace(model.get());
		}

		// the weight eases in and out over 0.35 s; the arm is let go once the pose is out of every copy of the bones
		static float             weight = 0;
		static Clock::time_point last = now, letGo{};
		const float              dt = std::min(0.1F, std::chrono::duration<float>(now - last).count());
		last = now;
		const bool out = g_now.phoneOut || g_probeOut;
		const bool want = out && (g_opt.mode == Mode::kOn || (g_opt.mode == Mode::kAuto && g_now.Seated()));
		weight = std::clamp(weight + (want ? dt : -dt) / 0.35F, 0.0F, 1.0F);
		if (!model) {
			if (g_armLive) ForgetArm();
			return;
		}
		if (weight > 0.0F || want) {
			letGo = {};
			ArmTick(model.get(), weight * weight * (3.0F - 2.0F * weight));
		} else if (g_armLive) {
			if (letGo == Clock::time_point{}) letGo = now + 500ms;
			ArmTick(model.get(), 0.0F);
			bool written = false;
			{
				std::lock_guard lk(g_armLock);
				written = Written();
			}
			if (!written || now >= letGo) ForgetArm();
		}
		if (want && weight >= 1.0F && g_opt.tune && !menu) TuneTick(model.get());
		if (out && now >= nextPlace) {
			nextPlace = now + 3s;
			LogPlace(model.get());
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
		g_probeOut = false;
		g_probeReport = {};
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
		} else if (a_msg->type == SFSE::MessagingInterface::kPostDataLoad && g_phone) {
			LoadOptions();
			LoadPose();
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
