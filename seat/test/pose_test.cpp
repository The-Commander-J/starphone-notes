// The seated pose's math on made-up bones: offsets go on once, come out again, and survive the file.
#include "eyes.h"
#include "pose.h"
#include "tile.h"

#include <cstdio>
#include <sstream>
#include <vector>

using namespace Pose;

static int g_failed = 0;
#define CHECK(x) \
	do { \
		if (!(x)) { \
			++g_failed; \
			std::printf("FAILED line %d: %s\n", __LINE__, #x); \
		} \
	} while (0)

static Node Make(int a_axis, float a_rad, Vec a_t)
{
	Node n{};
	SetRot(n, AxisAngle(a_axis, a_rad));
	for (int i = 0; i < 3; ++i) n.trans[i] = a_t[i];
	n.scale = 1;
	return n;
}

// A made-up seat: the eyes rise 0.39 m while the phone is out.
static void SimulateSeat(float a_fps, float a_raise)
{
	Eyes::Level level;
	const float dt = 1.0F / a_fps;
	float       rise = 0, eyes = 0, weight = 0, highest = 0;
	const auto  run = [&](float a_seconds, bool a_phone) {
		for (float t = 0; t < a_seconds; t += dt) {
			rise = std::clamp(rise + (a_phone ? dt : -dt) / 0.4F * 0.39F, 0.0F, 0.39F);
			weight = std::clamp(weight + (a_phone || rise > 0.0F ? dt / 0.1F : -dt / 0.35F), 0.0F, 1.0F);
			eyes = 1.28F + rise - level.Drop();
			highest = std::max(highest, eyes);
			Eyes::Input in;
			in.phone = a_phone, in.seated = true, in.weight = weight, in.raise = a_raise, in.eyes = 1.28F + rise, in.dt = dt;
			level.Update(in);
		}
	};
	run(1.0F, false);
	CHECK(level.HaveSeat() && std::fabs(level.Seat() - 1.28F) < 1e-3F);
	run(2.0F, true);
	CHECK(std::fabs(eyes - 1.28F - a_raise) < 0.001F && highest < 1.28F + 0.08F);
	run(4.0F, false);
	CHECK(std::fabs(eyes - 1.28F) < 0.001F && std::fabs(level.Seat() - 1.28F) < 0.01F);
	Eyes::Input up;  // stands up: nothing stays behind
	up.dt = dt;
	level.Update(up);
	CHECK(level.Drop() == 0.0F && !level.HaveSeat());
}

// the arm as it was seen from the eyes while standing comes out the same in a seat, whatever the seated animation does
static void TakeOverHold()
{
	const Node eyeStanding = Make(2, 0.9F, { 100, 50, 11.67F }), eyeSeated = Make(2, -2.1F, { 108, 47, 11.28F });
	const Node chest = Make(0, 0.4F, { 100, 50.1F, 11.4F }), chestSeated = Make(1, -0.8F, { 108.2F, 47, 11.7F });
	const Node standing[kBones] = { Make(1, 0.5F, { -0.1F, 0, 0.1F }), Make(0, 1, { 0.2F, 0, 0 }), Make(2, 1.2F, { 0.3F, 0, 0 }), Make(1, 0.3F, { 0.25F, 0, 0 }) };
	const Node seated[kBones] = { Make(2, 0.1F, { 0.1F, 0, 0 }), Make(1, -1, { 0.2F, 0, 0 }), Make(0, 0.2F, { 0.3F, 0, 0 }), Make(2, -1, { 0.25F, 0, 0 }) };
	const auto down = [](const Node& a_top, const Node* a_local) {
		Node w = a_top, n{};
		for (int b = 0; b < kBones; ++b) ComposeWorld(w, a_local[b], n), w = n;
		return w;
	};
	Hold hold;
	Node clavicle{};
	ComposeWorld(chest, standing[0], clavicle);
	hold.bone = { LocalOf(eyeStanding, clavicle), standing[1], standing[2], standing[3] };
	hold.have = true;

	std::stringstream file;
	Save(file, hold);
	Hold    loaded;
	CHECK(Load(file, loaded) && loaded.have);

	Node target[kBones], local[kBones], want{};
	ComposeWorld(eyeSeated, loaded.bone[0], want);
	target[0] = LocalOf(chestSeated, want);
	for (int b = 1; b < kBones; ++b) target[b] = loaded.bone[b];
	for (int b = 0; b < kBones; ++b) {
		Track t;
		local[b] = seated[b];
		Apply(local[b], t, {}, Offset{}, 0.5F, &target[b]);
		Apply(local[b], t, {}, Offset{}, 1.0F, &target[b]);
	}
	const Node handStanding = LocalOf(eyeStanding, down(chest, standing)), handSeated = LocalOf(eyeSeated, down(chestSeated, local));
	CHECK(Difference(handStanding, handSeated) < 1e-4F);
}

// the game gives the camera back a little changed: the shift must not add up
static void ShiftStays()
{
	Shift shift;
	Node  lens = Make(0, 0, { 0, 0, 0 });
	for (int i = 0; i < 2000; ++i) {
		shift.Set(lens, { 0, 0, -0.39F }, true);
		CHECK(std::fabs(lens.trans[2] + 0.39F) < 1e-5F);
		for (float& v : lens.trans) v += 0.0002F;
	}
	shift.Set(lens, {}, false);
	CHECK(lens.trans[0] == 0.0F && lens.trans[2] == 0.0F);
	lens.trans[2] = 0.1F;  // from here on it is left alone
	shift.Set(lens, {}, false);
	CHECK(lens.trans[2] == 0.1F);
	lens.trans[2] = -60.0F;  // far off: back to its parent
	shift.Set(lens, { 0, 0, -0.39F }, true);
	CHECK(lens.trans[2] == -0.39F);
}

// the phone's list is a std::vector: ours goes in and out of it, and the others keep their places
static void TileInAndOut()
{
	int                a[8]{};
	std::vector<void*> apps;
	static_assert(sizeof(apps) == sizeof(Tile::List));
	auto& list = reinterpret_cast<Tile::List&>(apps);
	apps.reserve(5);
	for (int i = 0; i < 3; ++i) apps.push_back(&a[i]);
	const auto  others = apps;
	Tile::Place place;
	apps.push_back(&a[7]);
	Tile::Take(list, &a[7], place);
	CHECK(apps == others);
	Tile::Take(list, &a[7], place);  // not in it: nothing happens
	CHECK(apps == others);
	CHECK(Tile::Put(list, &a[7], &a[1], place) && Tile::Put(list, &a[7], &a[1], place));
	CHECK(apps.size() == 4 && apps[3] == &a[7]);
	apps.push_back(&a[3]);  // another one comes while ours is in
	Tile::Take(list, &a[7], place);
	CHECK(apps.size() == 4 && apps[2] == &a[2] && apps[3] == &a[3]);
	apps.push_back(&a[4]);  // full
	CHECK(apps.size() == apps.capacity());
	const auto full = apps;
	CHECK(Tile::Put(list, &a[7], &a[1], place) && apps[1] == &a[7] && apps.size() == 5);
	Tile::Take(list, &a[7], place);
	CHECK(apps == full);
	CHECK(!Tile::Put(list, &a[7], nullptr, place) && apps == full);
}

int main()
{
	TileInAndOut();
	ShiftStays();
	for (const float fps : { 30.0F, 60.0F }) {
		SimulateSeat(fps, 0.0F);
		SimulateSeat(fps, -0.1F);
	}
	TakeOverHold();
	Offset off;
	off.rot = Mul(AxisAngle(0, 0.3F), AxisAngle(2, -0.2F));
	off.trans = { 0.01F, -0.05F, 0.02F };
	const Node anim = Make(1, 0.7F, { 0.1F, 0.2F, 0.3F });
	const Node want = WithOffset(anim, off, 1.0F);

	{  // not refilled by the animation: still added once; weight 0 gives the animation's value back
		Node  n = anim;
		Track t;
		for (int i = 0; i < 5; ++i) Apply(n, t, {}, off, 1.0F);
		CHECK(Difference(n, want) < 1e-5F);
		Apply(n, t, {}, off, 0.0F);
		CHECK(Difference(n, anim) == 0.0F);
		CHECK(!t.have);
	}
	{  // a copy filled from a place that carries the offset already, with a new animation value every frame
		Track src, dst;
		for (int i = 0; i < 5; ++i) {
			const Node a = Make(1, 0.7F + 0.01F * i, { 0.1F, 0.2F, 0.3F });
			Node       s = a;
			Apply(s, src, {}, off, 1.0F);
			Node d = s;
			Apply(d, dst, { &src }, off, 1.0F);
			CHECK(Difference(d, WithOffset(a, off, 1.0F)) < 1e-5F);
			CHECK(Difference(dst.anim, a) == 0.0F);
		}
	}
	{  // blending: half way is a rotation, no offset at weight 0
		const Mat r = RotOf(WithOffset(anim, off, 0.5F));
		CHECK(std::fabs(Dot(r[0], r[0]) - 1) < 1e-4F && std::fabs(Dot(r[0], r[1])) < 1e-4F);
		CHECK(Difference(WithOffset(anim, off, 0.0F), anim) < 1e-6F);
	}
	{  // a move of the clavicle in world space, turned into its parent's space as the plugin does, moves the hand by it
		const Node parent = Make(2, 1.1F, { 5, 6, 7 });
		const Vec  move{ 0.0F, 0.0F, -0.1F };
		Offset     o;
		o.trans = Mul(RotOf(parent), move);
		Node a{}, b{}, handA{}, handB{};
		ComposeWorld(parent, anim, a);
		ComposeWorld(parent, WithOffset(anim, o, 1.0F), b);
		const Node hand = Make(0, 0.4F, { 0.3F, 0, 0 });
		ComposeWorld(a, hand, handA);
		ComposeWorld(b, hand, handB);
		const Vec d = Sub(TransOf(handB), TransOf(handA));
		CHECK(std::fabs(d[0]) < 1e-5F && std::fabs(d[1]) < 1e-5F && std::fabs(d[2] + 0.1F) < 1e-5F);
	}
	{  // the adjustments, as seen from the eyes: rows of the game's transforms are right, forward, up
		const std::array<Node, kBones> hold{ anim, Make(1, -0.4F, { 0.1F, 0, 0 }), Make(2, 0.8F, { 0.3F, 0, 0 }), Make(0, 0.5F, { 0.25F, 0, 0 }) };
		const Node eye = Make(2, 0.9F, { 10, 20, 1.6F });
		const View v = ViewOf(eye);
		const auto hand = [&](const std::array<Node, kBones>& a_arm) {
			Node w = eye, n{};
			for (const auto& b : a_arm) ComposeWorld(w, b, n), w = n;
			return w;
		};
		const Node was = hand(hold), same = hand(Adjusted(hold, {}, {}));
		CHECK(Difference(was, same) < 1e-4F);
		const Vec d = Sub(TransOf(hand(Adjusted(hold, { 0.05F, 0.02F, -0.1F }, {}))), TransOf(was));
		CHECK(std::fabs(Dot(d, v.right) - 0.05F) < 1e-4F && std::fabs(Dot(d, v.fwd) - 0.02F) < 1e-4F && std::fabs(d[2] + 0.1F) < 1e-4F);
		const Node tilted = hand(Adjusted(hold, {}, { 0.4F, 0, 0 }));
		CHECK(std::fabs(Dot(Sub(TransOf(tilted), TransOf(was)), v.up)) < 1e-4F);
		for (int i = 0; i < 3; ++i) {
			const Vec   a = RotOf(was)[i], b = RotOf(tilted)[i];
			const float turned = std::remainder(std::atan2(Dot(b, v.up), Dot(b, v.fwd)) - std::atan2(Dot(a, v.up), Dot(a, v.fwd)), 6.2831853F);
			CHECK(std::fabs(Dot(a, v.right) - Dot(b, v.right)) < 1e-4F && std::fabs(turned - 0.4F) < 1e-3F);
		}
	}
	{  // hidden: every bone of the arm ends up in one place; put back: as before
		const Node from = Make(1, 0.5F, { 0.1F, 0, 0.2F }), to = Make(0, 1, { -0.1F, 0, -0.9F }), hand = Make(2, 1, { 0.6F, 0.1F, 0.3F });
		Node       n{};
		ComposeWorld(Shrunk(from, to, 1.0F), LocalOf(from, hand), n);
		const Vec d = Sub(TransOf(n), TransOf(to));
		CHECK(Dot(d, d) < 1e-6F && n.scale < 0.002F);
		ComposeWorld(Shrunk(from, to, 0.0F), LocalOf(from, hand), n);
		CHECK(Difference(n, hand) < 1e-5F && std::fabs(n.scale - 1) < 1e-5F);
	}
	{  // the drawing camera's axes are forward, up, right
		const Node camera = Make(1, 0.8F, { 1, 2, 3 }), view = ViewNode(camera);
		for (int i = 0; i < 3; ++i) CHECK(view.rot[0][i] == camera.rot[2][i] && view.rot[1][i] == camera.rot[0][i] && view.rot[2][i] == camera.rot[1][i]);
		CHECK(TransOf(view) == TransOf(camera));
	}
	{  // looking around, taken back: the two pictures are from the log of 0.6.12, yaw and pitch and where ahead was
		Node flat{};
		SetRot(flat, kIdentity);
		flat.scale = 1;
		for (const auto& [yaw, pitch, x, y, z] : { std::array{ -0.60F, 0.09F, -0.57F, 0.81F, -0.09F }, std::array{ -0.60F, -0.21F, -0.56F, 0.80F, 0.21F } }) {
			// undoing it on a view at rest gives the turn's inverse, so its transpose is the view that was drawn
			Node view = flat;
			SetRot(view, Transpose(RotOf(WithoutLook(flat, yaw, pitch))));
			CHECK(std::fabs(view.rot[1][0] - x) < 0.02F && std::fabs(view.rot[1][1] - y) < 0.02F && std::fabs(view.rot[1][2] - z) < 0.02F);
			CHECK(std::fabs(view.rot[0][2]) < 1e-6F && view.rot[2][2] > 0.9F);
			CHECK(Difference(WithoutLook(view, yaw, pitch), flat) < 1e-5F);
		}
	}
	{  // the arm of the log of 0.6.14, led to the phone: the hand is there, the bones keep their lengths, the elbow is low
		Node above = Make(2, 0.3F, { 0.02F, 35.4F, -2.8F });
		above.scale = 1;
		const Vec                at[kBones] = { { 0.016F, 0.080F, -0.303F }, { -0.170F, 0.070F, -0.253F }, { -0.304F, 0.109F, -0.486F }, { -0.303F, 0.348F, -0.510F } };
		std::array<Node, kBones> rest{};
		Node                     up = above;
		for (int b = 0; b < kBones; ++b) {
			Node n = Make(b % 3, 0.4F * b, Add({ 0.02F, 35.1F, -2.5F }, at[b]));
			n.scale = 1;
			rest[b] = LocalOf(up, n);
			up = n;
		}
		const Mat loose = TurnWorld({ 0, 0, 1 }, 0.2F);
		for (const Vec& goal : { Vec{ -0.13F, 0.25F, -0.13F }, Vec{ -0.05F, 0.35F, -0.05F }, Vec{ 0.9F, 0.9F, 0.9F } }) {
			Node wrist = Make(1, 1.1F, Add({ 0.02F, 35.1F, -2.5F }, goal));
			wrist.scale = 1;
			float      gap = -1;
			const auto bones = Reach(rest, above, wrist, loose, loose, { -0.5F, -0.1F, -0.85F }, gap);
			Node       w[kBones], from = above;
			for (int b = 0; b < kBones; ++b) ComposeWorld(from, bones[b], w[b]), from = w[b];
			const Vec off = Sub(TransOf(w[3]), TransOf(wrist));
			CHECK(std::fabs(std::sqrt(Dot(off, off)) - gap) < 1e-3F && (goal[0] > 0.5F) == (gap > 0.01F));
			for (int b = 0; b < kBones; ++b) {
				CHECK(std::fabs(Dot(TransOf(bones[b]), TransOf(bones[b])) - Dot(TransOf(rest[b]), TransOf(rest[b]))) < 1e-4F);
				const Vec d = Sub(TransOf(bones[b]), TransOf(rest[b]));
				CHECK(Dot(d, d) < 1e-5F);  // the joints stay where they are on the bone above
			}
			for (int i = 0; i < 3; ++i) CHECK(std::fabs(w[3].rot[i][i] - wrist.rot[i][i]) < 1e-3F);
			if (goal[0] < 0.5F) CHECK(w[2].trans[2] < w[1].trans[2] && w[2].trans[2] < w[3].trans[2]);
		}
	}
	{  // the shoulder drawn back takes the elbow along, the hand stays
		Node above = Make(2, 0.0F, { 0, 0, 0 });
		above.scale = 1;
		std::array<Node, kBones> rest{};
		const Vec at[kBones] = { { 0.02F, 0.08F, -0.30F }, { -0.17F, 0.07F, -0.255F }, { -0.30F, 0.11F, -0.49F }, { -0.30F, 0.35F, -0.51F } };
		Node      up = above;
		for (int b = 0; b < kBones; ++b) {
			Node n = Make(b % 3, 0.3F * b, at[b]);
			n.scale = 1;
			rest[b] = LocalOf(up, n);
			up = n;
		}
		Node wrist = Make(1, 0.7F, { -0.124F, 0.235F, -0.142F });
		wrist.scale = 1;
		const Mat loose = TurnWorld({ 0, 0, 1 }, 0.1F);
		Vec       elbow[2]{};
		for (int k = 0; k < 2; ++k) {
			float      gap = -1;
			const auto bones = Reach(rest, above, wrist, loose, loose, { -0.57F, -0.1F, -0.82F }, gap, { 0, k ? -0.08F : 0.0F, 0 });
			Node       w[kBones], from = above;
			for (int b = 0; b < kBones; ++b) ComposeWorld(from, bones[b], w[b]), from = w[b];
			const Vec off = Sub(TransOf(w[3]), TransOf(wrist));
			CHECK(gap < 1e-3F && Dot(off, off) < 1e-6F);
			CHECK(std::fabs(Dot(TransOf(bones[2]), TransOf(bones[2])) - Dot(TransOf(rest[2]), TransOf(rest[2]))) < 1e-4F);
			CHECK(std::fabs(Dot(TransOf(bones[3]), TransOf(bones[3])) - Dot(TransOf(rest[3]), TransOf(rest[3]))) < 1e-4F);
			elbow[k] = TransOf(w[2]);
		}
		std::printf("elbow ahead %.3f, with the shoulder 8 cm back %.3f (up %.3f, %.3f; right %.3f, %.3f)\n", elbow[0][1], elbow[1][1], elbow[0][2], elbow[1][2], elbow[0][0], elbow[1][0]);
		CHECK(elbow[1][1] < elbow[0][1] - 0.05F);
	}
	{  // a damaged file changes nothing
		std::stringstream bad("hold 1 1 0 0");
		Hold              h;
		CHECK(!Load(bad, h) && !h.have);
	}
	std::printf(g_failed ? "%d checks failed\n" : "all checks passed\n", g_failed);
	return g_failed ? 1 : 0;
}
