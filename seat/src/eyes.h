#pragma once
// How far the view is lowered while the player sits with the phone out: no game headers, also built by test/pose_test.cpp.
//
// Taking the phone out plays a standing animation, so the eyes rise to standing height. The height the eyes had in the
// seat before is remembered and the difference taken off again. What has to be moved for that depends on how the game
// ties the camera and the 1st-person skeleton together, so it is tried out once with a 3 cm nudge:
//   the skeleton follows the camera  -> move the camera only
//   neither follows the other        -> move both
//   the camera follows the skeleton  -> move the skeleton only

#include <algorithm>
#include <cmath>

namespace Eyes
{
	enum class Way
	{
		kCamera,
		kBoth,
		kRoot,
	};

	struct Input
	{
		bool  phone = false;     // out
		bool  seated = false;    // sits still, not sitting down or standing up
		bool  still = true;      // the view does not turn
		bool  haveRoot = false;  // the skeleton's root is known
		bool  apart = false;     // the skeleton lives far from the camera, in a space of its own: it goes with the camera
		float weight = 0;        // 0..1, eased by the caller
		float raise = 0;         // the player's own setting, metres
		float camera = 0;        // height of the camera over the player's feet, before our own shift of the camera
		float root = 0;          // height of the skeleton's root, as drawn
		float dt = 0;
	};

	class Level
	{
	public:
		float CameraDrop() const { return m_drop * m_cameraShare + (m_step == Step::kNudgeCamera ? m_nudge : 0.0F); }
		float RootDrop() const { return m_drop * m_rootShare + (m_step == Step::kNudgeRoot ? m_nudge : 0.0F); }
		float Drop() const { return m_drop; }
		Way   GetWay() const { return m_way; }
		bool  Decided() const { return m_decided; }
		bool  HaveSeat() const { return m_haveSeat; }
		float Seat() const { return m_seat; }

		void Forget() { *this = {}; }

		void Update(const Input& a_in)
		{
			// the root's share moves the camera as well when the camera hangs on it
			const float eyes = a_in.camera + (m_way == Way::kRoot ? m_drop * m_rootShare : 0.0F);

			m_away = a_in.phone ? 0.0F : m_away + a_in.dt;
			m_out = a_in.phone ? m_out + a_in.dt : 0.0F;
			m_sits = a_in.seated ? m_sits + a_in.dt : 0.0F;
			if (!a_in.seated) m_haveSeat = m_usedSeat = false;
			if (a_in.phone) m_usedSeat = true;
			// not right after the phone went away: the eyes are still on their way down then
			if (a_in.seated && !a_in.phone && m_sits > 0.3F && (!m_usedSeat || m_away > 2.5F)) {
				m_seat = m_haveSeat ? m_seat + (eyes - m_seat) * std::min(1.0F, a_in.dt / 0.3F) : eyes;
				m_haveSeat = true;
			}

			const float rise = m_haveSeat ? eyes - m_seat : 0.0F;
			const float off = rise > 0.0F && rise < 1.2F ? rise : 0.0F;  // more is no seat, but a moved world
			const float target = std::clamp(a_in.weight * (off - a_in.raise), -1.0F, 1.5F);
			m_drop += (target - m_drop) * (m_way == Way::kRoot ? std::min(1.0F, a_in.dt / 0.15F) : 1.0F);

			const float to = m_decided && m_way != Way::kCamera ? 1.0F : 0.0F;
			const float by = a_in.dt / 0.4F;
			m_rootShare = to > m_rootShare ? std::min(to, m_rootShare + by) : std::max(to, m_rootShare - by);
			m_cameraShare = m_way == Way::kRoot ? 1.0F - m_rootShare : 1.0F;

			TryOut(a_in);
		}

	private:
		enum class Step
		{
			kIdle,
			kNudgeCamera,
			kNudgeRoot,
		};

		static constexpr float kNudge = 0.03F;

		void Begin(Step a_step)
		{
			m_step = a_step;
			m_time = m_nudge = 0;
			m_before = m_after = {};
		}

		void Decide(Way a_way)
		{
			m_way = a_way;
			m_decided = true;
			Begin(Step::kIdle);
		}

		struct Mean
		{
			float camera = 0, root = 0;
			int   n = 0;

			void Add(const Input& a_in)
			{
				camera += a_in.camera;
				root += a_in.root;
				++n;
			}
			float Camera() const { return n ? camera / n : 0.0F; }
			float Root() const { return n ? root / n : 0.0F; }
		};

		void TryOut(const Input& a_in)
		{
			if (m_decided) return;
			if (!a_in.haveRoot || !a_in.phone || !a_in.still || a_in.weight < 1.0F || m_out < 2.0F || std::fabs(m_drop) < 0.02F) {
				if (m_step != Step::kIdle) Begin(Step::kIdle);
				return;
			}
			if (a_in.apart) {
				Decide(Way::kCamera);
				return;
			}
			if (m_step == Step::kIdle) Begin(Step::kNudgeCamera);

			// 0.25 s before the nudge, 0.2 s to put it on, 0.15 s to settle, 0.25 s after it, 0.2 s to take it off
			m_time += a_in.dt;
			if (m_time < 0.25F) {
				m_before.Add(a_in);
			} else if (m_time < 0.6F) {
				m_nudge = kNudge * std::min(1.0F, (m_time - 0.25F) / 0.2F);
			} else if (m_time < 0.85F) {
				m_after.Add(a_in);
			} else if (m_time < 1.05F) {
				m_nudge = kNudge * std::max(0.0F, 1.0F - (m_time - 0.85F) / 0.2F);
			} else {
				const bool rootMoved = m_before.Root() - m_after.Root() > kNudge / 2;
				const bool cameraMoved = m_before.Camera() - m_after.Camera() > kNudge / 2;
				if (m_before.n == 0 || m_after.n == 0) Begin(m_step);  // a hitch: once more
				else if (m_step == Step::kNudgeCamera) rootMoved ? Decide(Way::kCamera) : Begin(Step::kNudgeRoot);
				else Decide(!rootMoved ? Way::kCamera : cameraMoved ? Way::kRoot : Way::kBoth);
			}
		}

		Way   m_way = Way::kCamera;
		bool  m_decided = false;
		bool  m_haveSeat = false, m_usedSeat = false;
		float m_seat = 0, m_drop = 0;
		float m_cameraShare = 1, m_rootShare = 0;
		float m_away = 10, m_out = 0, m_sits = 0;
		Step  m_step = Step::kIdle;
		float m_time = 0, m_nudge = 0;
		Mean  m_before, m_after;
	};
}
