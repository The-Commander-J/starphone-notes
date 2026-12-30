#pragma once
// Pose math for the seated arm pose: no game headers, also built by test/pose_test.cpp.
// Derived from tuner.cpp of StarPhone Pro Max (github.com/Stevenzsc/starfield-phone, GPL-3.0).

#include <array>
#include <cmath>
#include <initializer_list>
#include <istream>
#include <locale>
#include <ostream>
#include <string>

namespace Pose
{
	using Vec = std::array<float, 3>;
	using Mat = std::array<std::array<float, 3>, 3>;

	constexpr Mat kIdentity{ { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } } };

	// a transform as the game keeps it in memory (NiTransform and the skeleton's pose arrays): rows of 4, 0x40 bytes
	struct Node
	{
		float rot[3][4];
		float trans[3];
		float scale;
	};
	static_assert(sizeof(Node) == 0x40);

	// what the pose adds to one bone
	struct Offset
	{
		Mat rot = kIdentity;
		Vec trans{ 0, 0, 0 };
	};

	constexpr int kBones = 4;  // 0 clavicle, 1 upper arm, 2 forearm, 3 wrist

	inline Mat Mul(const Mat& a, const Mat& b)
	{
		Mat r{};
		for (int i = 0; i < 3; ++i)
			for (int j = 0; j < 3; ++j) r[i][j] = a[i][0] * b[0][j] + a[i][1] * b[1][j] + a[i][2] * b[2][j];
		return r;
	}
	inline Vec Mul(const Mat& a, const Vec& v)
	{
		return { a[0][0] * v[0] + a[0][1] * v[1] + a[0][2] * v[2], a[1][0] * v[0] + a[1][1] * v[1] + a[1][2] * v[2],
			a[2][0] * v[0] + a[2][1] * v[1] + a[2][2] * v[2] };
	}
	inline Mat Transpose(const Mat& a)
	{
		Mat r{};
		for (int i = 0; i < 3; ++i)
			for (int j = 0; j < 3; ++j) r[i][j] = a[j][i];
		return r;
	}
	inline float Dot(const Vec& a, const Vec& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
	inline Vec   Cross(const Vec& a, const Vec& b) { return { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] }; }
	inline Vec   Scale(const Vec& a, float s) { return { a[0] * s, a[1] * s, a[2] * s }; }
	inline Vec   Add(const Vec& a, const Vec& b) { return { a[0] + b[0], a[1] + b[1], a[2] + b[2] }; }
	inline Vec   Sub(const Vec& a, const Vec& b) { return { a[0] - b[0], a[1] - b[1], a[2] - b[2] }; }
	inline Vec   Norm(const Vec& a)
	{
		const float l = std::sqrt(Dot(a, a));
		return l > 1e-6F ? Scale(a, 1.0F / l) : Vec{ 0, 0, 0 };
	}

	inline Mat AxisAngle(int a_axis, float a_rad)
	{
		const float c = std::cos(a_rad), s = std::sin(a_rad);
		Mat         r = kIdentity;
		const int   i = (a_axis + 1) % 3, j = (a_axis + 2) % 3;
		r[i][i] = c, r[i][j] = -s;
		r[j][i] = s, r[j][j] = c;
		return r;
	}

	// rows made orthonormal again (blending and many small turns drift)
	inline Mat Orthonormal(const Mat& a)
	{
		const Vec x = Norm(a[0]);
		const Vec y = Norm(Sub(a[1], Scale(x, Dot(x, a[1]))));
		return { x, y, Cross(x, y) };
	}

	inline Mat RotOf(const Node& a_n)
	{
		Mat r{};
		for (int i = 0; i < 3; ++i)
			for (int j = 0; j < 3; ++j) r[i][j] = a_n.rot[i][j];
		return r;
	}
	inline void SetRot(Node& a_n, const Mat& a_m)
	{
		for (int i = 0; i < 3; ++i)
			for (int j = 0; j < 3; ++j) a_n.rot[i][j] = a_m[i][j];
	}
	inline Vec TransOf(const Node& a_n) { return { a_n.trans[0], a_n.trans[1], a_n.trans[2] }; }

	// largest difference of any rotation or translation entry
	inline float Difference(const Node& a, const Node& b)
	{
		float d = 0;
		for (int i = 0; i < 3; ++i) {
			for (int j = 0; j < 3; ++j) d = std::fmax(d, std::fabs(a.rot[i][j] - b.rot[i][j]));
			d = std::fmax(d, std::fabs(a.trans[i] - b.trans[i]));
		}
		return d;
	}

	inline Node WithOffset(const Node& a_anim, const Offset& a_off, float a_weight)
	{
		Mat d = a_off.rot;
		if (a_weight < 1.0F) {
			for (int i = 0; i < 3; ++i)
				for (int j = 0; j < 3; ++j) d[i][j] = kIdentity[i][j] + (d[i][j] - kIdentity[i][j]) * a_weight;
			d = Orthonormal(d);
		}
		Node out = a_anim;
		SetRot(out, Mul(RotOf(a_anim), d));
		for (int i = 0; i < 3; ++i) out.trans[i] += a_off.trans[i] * a_weight;
		return out;
	}

	// world transform of a child: world = local * parent (the game's convention, measured by the phone's author)
	inline void ComposeWorld(const Node& a_parent, const Node& a_local, Node& a_out)
	{
		const Mat pr = RotOf(a_parent), r = Mul(RotOf(a_local), pr);
		const Vec t = Add(TransOf(a_parent), Mul(Transpose(pr), Scale(TransOf(a_local), a_parent.scale)));
		const float scale = a_parent.scale * a_local.scale;
		SetRot(a_out, r);
		for (int i = 0; i < 3; ++i) a_out.trans[i] = t[i];
		a_out.scale = scale;
	}

	// the other way round: the local transform that puts a child of a_parent at a_world
	inline Node LocalOf(const Node& a_parent, const Node& a_world)
	{
		const Mat   pr = RotOf(a_parent);
		const float scale = a_parent.scale > 1e-6F ? a_parent.scale : 1.0F;
		const Vec   t = Scale(Mul(pr, Sub(TransOf(a_world), TransOf(a_parent))), 1.0F / scale);
		Node        out = a_world;
		SetRot(out, Mul(RotOf(a_world), Transpose(pr)));
		for (int i = 0; i < 3; ++i) out.trans[i] = t[i];
		out.scale = a_world.scale / scale;
		return out;
	}

	inline Node Blend(const Node& a, const Node& b, float a_weight)
	{
		if (a_weight >= 1.0F) return b;
		Mat  m = RotOf(a);
		const Mat to = RotOf(b);
		for (int i = 0; i < 3; ++i)
			for (int j = 0; j < 3; ++j) m[i][j] += (to[i][j] - m[i][j]) * a_weight;
		Node out = a;
		SetRot(out, Orthonormal(m));
		for (int i = 0; i < 3; ++i) out.trans[i] += (b.trans[i] - a.trans[i]) * a_weight;
		return out;
	}

	// How the arm holds the phone while standing: the clavicle as seen from the eyes, the other bones as they are bent.
	struct Hold
	{
		std::array<Node, kBones> bone{};  // [0] relative to the eyes, the others relative to the bone above
		bool                     have = false;
	};

	// a_from on its way to a point at a_to; never quite 0, so that it can still be divided by
	inline Node Shrunk(const Node& a_from, const Node& a_to, float a_weight)
	{
		Node out = a_from;
		for (int i = 0; i < 3; ++i) out.trans[i] += (a_to.trans[i] - a_from.trans[i]) * a_weight;
		out.scale = a_from.scale * std::fmax(0.001F, 1.0F - a_weight);
		return out;
	}

	// a turn about any world axis (unit length), for the game's order of factors: world' = world * TurnWorld(...)
	inline Mat TurnWorld(const Vec& n, float a_rad)
	{
		const float c = std::cos(a_rad), s = std::sin(a_rad), t = 1 - c;
		return { { { t * n[0] * n[0] + c, t * n[0] * n[1] + s * n[2], t * n[0] * n[2] - s * n[1] },
			{ t * n[0] * n[1] - s * n[2], t * n[1] * n[1] + c, t * n[1] * n[2] + s * n[0] },
			{ t * n[0] * n[2] + s * n[1], t * n[1] * n[2] - s * n[0], t * n[2] * n[2] + c } } };
	}

	// A turned head, as rows right, forward, up: first up or down, then to the side. For a child: local' = local * Look.
	inline Mat Look(float a_right, float a_up)
	{
		return Mul(TurnWorld({ 1, 0, 0 }, a_up), TurnWorld({ 0, 0, 1 }, -a_right));
	}

	// The camera that draws has its axes in another order than everything else here: forward, up, right.
	inline Node ViewNode(const Node& a_camera)
	{
		const Mat c = RotOf(a_camera);
		Node      out = a_camera;
		SetRot(out, { c[2], c[0], c[1] });
		return out;
	}
	// a turn of the view, for that order: camera' = ForCamera(turn) * camera
	inline Mat ForCamera(const Mat& a_turn)
	{
		constexpr int from[3] = { 1, 2, 0 };
		Mat           r{};
		for (int i = 0; i < 3; ++i)
			for (int j = 0; j < 3; ++j) r[i][j] = a_turn[from[i]][from[j]];
		return r;
	}

	// the view's directions in world space
	struct View
	{
		Vec eye{}, right{}, up{}, fwd{};
	};

	// From the camera's transform, whose rows are its axes: right, forward, up.
	inline View ViewOf(const Node& a_camera)
	{
		const Mat axes = RotOf(a_camera);
		return { TransOf(a_camera), axes[0], axes[2], axes[1] };
	}

	// The hold with the player's adjustments, both as seen from the eyes. a_move: right, away, up (metres), moves the whole
	// arm; a_turn: tilt, turn, roll (radians), turns hand and phone about the wrist.
	inline std::array<Node, kBones> Adjusted(const std::array<Node, kBones>& a_hold, const Vec& a_move, const Vec& a_turn)
	{
		auto out = a_hold;
		for (int i = 0; i < 3; ++i) out[0].trans[i] += a_move[i];
		Node fore = out[0], wrist{};
		for (int b = 1; b < kBones - 1; ++b) {
			Node n{};
			ComposeWorld(fore, out[b], n);
			fore = n;
		}
		ComposeWorld(fore, out[kBones - 1], wrist);
		Mat r = RotOf(wrist);
		r = Mul(r, TurnWorld({ 1, 0, 0 }, a_turn[0]));
		r = Mul(r, TurnWorld({ 0, 0, 1 }, a_turn[1]));
		r = Mul(r, TurnWorld({ 0, 1, 0 }, a_turn[2]));
		SetRot(wrist, Orthonormal(r));
		out[kBones - 1] = LocalOf(fore, wrist);
		return out;
	}

	// One bone's transform in one place of the game's memory. The game keeps several copies of it (source node, pose
	// array, node), and may or may not refill each of them in a frame. The animation's own value is remembered, so the
	// offset is never added twice and can be taken out again.
	struct Track
	{
		Node anim{};
		Node written{};
		bool have = false;

		bool Holds(const Node& a_n) const { return have && Difference(a_n, written) < 1e-6F; }
	};

	// a_target: a transform that takes the place of the animation's, before the offset
	// a_from: tracks this copy may have been filled from (they already carry the offset)
	inline void Apply(Node& a_node, Track& a_track, std::initializer_list<const Track*> a_from, const Offset& a_off, float a_weight,
		const Node* a_target = nullptr)
	{
		Node base = a_node;
		if (a_track.Holds(a_node)) {
			base = a_track.anim;
		} else {
			for (const auto* f : a_from) {
				if (f->Holds(a_node)) {
					base = f->anim;
					break;
				}
			}
		}
		if (a_weight <= 0.0F) {
			if (Difference(base, a_node) > 0.0F) a_node = base;
			a_track.have = false;
			return;
		}
		a_track.anim = base;
		a_track.written = WithOffset(a_target ? Blend(base, *a_target, a_weight) : base, a_off, a_weight);
		a_track.have = true;
		a_node = a_track.written;
	}

	// A shift of a node that nothing else moves. The game hands the node back with rounding errors, so what is in it cannot
	// be told apart from a value of the game's own; 0.4.0 tried, and added its shift again in every frame. The place
	// without the shift is therefore kept from before it, and the shift always starts from there.
	struct Shift
	{
		Vec  rest{ 0, 0, 0 };
		bool on = false;

		void Set(Node& a_node, const Vec& a_by, bool a_on)
		{
			if (!on && !a_on) return;
			if (!on) {
				const Vec at = TransOf(a_node);
				rest = Dot(at, at) < 0.09F ? at : Vec{ 0, 0, 0 };  // it belongs where its parent is
			}
			on = a_on;
			for (int i = 0; i < 3; ++i) a_node.trans[i] = rest[i] + (a_on ? a_by[i] : 0.0F);
		}
	};

	inline void Save(std::ostream& a_out, const Hold& a_hold)
	{
		a_out.imbue(std::locale::classic());
		a_out.precision(8);
		a_out << "hold " << int(a_hold.have);
		for (const auto& n : a_hold.bone) {
			for (int i = 0; i < 3; ++i)
				for (int j = 0; j < 3; ++j) a_out << ' ' << n.rot[i][j];
			for (float v : n.trans) a_out << ' ' << v;
			a_out << ' ' << n.scale;
		}
		a_out << '\n';
	}

	inline bool Load(std::istream& a_in, Hold& a_hold)
	{
		a_in.imbue(std::locale::classic());
		Hold        h;
		std::string tag;
		int         have = 0;
		if (!(a_in >> tag >> have) || tag != "hold") return false;
		for (auto& n : h.bone) {
			for (int i = 0; i < 3; ++i)
				for (int j = 0; j < 3; ++j) a_in >> n.rot[i][j];
			for (float& v : n.trans) a_in >> v;
			a_in >> n.scale;
			if (!a_in) return false;
			if (have) SetRot(n, Orthonormal(RotOf(n)));
		}
		h.have = have != 0;
		a_hold = h;
		return true;
	}
}
