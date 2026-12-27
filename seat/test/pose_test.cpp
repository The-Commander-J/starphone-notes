// The seated pose's math on made-up bones: offsets go on once, come out again, and survive the file.
#include "pose.h"

#include <cstdio>
#include <sstream>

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

int main()
{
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
	{  // adjustments as seen by the player: camera 1.6 m up, turned 50 degrees to the side, phone in front of it and high
		const Node camera = Make(2, 0.9F, { 10, 20, 1.6F });
		const Mat  c = RotOf(camera);
		const Vec  object = Add(Add(TransOf(camera), Scale(c[1], 0.4F)), Vec{ 0, 0, 0.35F });
		const View v = ViewOf(camera, object);
		CHECK(Dot(v.fwd, c[1]) > 0.999F && v.up[2] > 0.999F && Dot(v.right, c[0]) > 0.999F);

		const Node parent = Make(0, 1.2F, { 10, 20, 1.3F }), upper = Make(1, -0.4F, { 0.1F, 0, 0 }), fore = Make(2, 0.8F, { 0.3F, 0, 0 }),
		           wrist = Make(0, 0.5F, { 0.25F, 0, 0 });
		const auto arm = [&](const ArmPose& a_p, Node& a_fore, Node& a_wrist) {
			Node w0{}, w1{};
			ComposeWorld(parent, WithOffset(anim, a_p[0], 1.0F), w0);
			ComposeWorld(w0, WithOffset(upper, a_p[1], 1.0F), w1);
			ComposeWorld(w1, WithOffset(fore, a_p[2], 1.0F), a_fore);
			ComposeWorld(a_fore, WithOffset(wrist, a_p[3], 1.0F), a_wrist);
		};
		ArmPose pose;
		Node    f0{}, w0{}, f1{}, w1{};
		arm(pose, f0, w0);
		Adjust(pose, v, parent, f0, 0, -0.1F);
		Adjust(pose, v, parent, f0, 1, 0.05F);
		arm(pose, f1, w1);
		const Vec d = Sub(TransOf(w1), TransOf(w0));
		CHECK(std::fabs(Dot(d, v.up) + 0.1F) < 1e-4F && std::fabs(Dot(d, v.right) - 0.05F) < 1e-4F && std::fabs(Dot(d, v.fwd)) < 1e-4F);

		// two turns after each other: the hand turns about the view's axis, whatever was set before
		Adjust(pose, v, parent, f1, 4, 0.3F);
		arm(pose, f1, w1);
		const Mat before = RotOf(w1);
		Adjust(pose, v, parent, f1, 3, 0.4F);
		arm(pose, f1, w1);
		const Mat after = RotOf(w1);
		for (int i = 0; i < 3; ++i) {
			CHECK(std::fabs(Dot(before[i], v.right) - Dot(after[i], v.right)) < 1e-4F);
			// a direction along forward turns towards up
			const float was = std::atan2(Dot(before[i], v.up), Dot(before[i], v.fwd)), is = std::atan2(Dot(after[i], v.up), Dot(after[i], v.fwd));
			const float turned = std::remainder(is - was, 6.2831853F);
			CHECK(std::fabs(turned - 0.4F) < 1e-3F);
		}
	}
	{  // file
		ArmPose p, q;
		p[0] = off;
		p[3].rot = AxisAngle(1, 0.5F);
		std::stringstream s;
		Save(s, p);
		CHECK(Load(s, q));
		for (int b = 0; b < kBones; ++b)
			for (int i = 0; i < 3; ++i) {
				CHECK(std::fabs(p[b].trans[i] - q[b].trans[i]) < 1e-6F);
				for (int j = 0; j < 3; ++j) CHECK(std::fabs(p[b].rot[i][j] - q[b].rot[i][j]) < 1e-5F);
			}
		std::stringstream bad("bone 0 1 0 0");
		q[0] = off;
		CHECK(!Load(bad, q));
		CHECK(q[0].trans == off.trans);
	}
	std::printf(g_failed ? "%d checks failed\n" : "all checks passed\n", g_failed);
	return g_failed ? 1 : 0;
}
