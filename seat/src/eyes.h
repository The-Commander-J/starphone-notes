#pragma once
// How far the view is lowered while the player sits with the phone out: no game headers, also built by test/pose_test.cpp.
//
// Taking the phone out plays a standing animation, so the eyes rise to standing height (1.28 m to 1.67 m in the log of
// 0.3.0). The height the eyes had in the seat before is remembered and the difference taken off again.

#include <algorithm>

namespace Eyes
{
	struct Input
	{
		bool  phone = false;   // out
		bool  seated = false;  // sits still, not sitting down or standing up
		float weight = 0;      // 0..1, eased by the caller
		float raise = 0;       // the player's own setting, metres
		float eyes = 0;        // the game's own height of the eyes over the player's feet
		float dt = 0;
	};

	class Level
	{
	public:
		float Drop() const { return m_drop; }
		bool  HaveSeat() const { return m_haveSeat; }
		float Seat() const { return m_seat; }

		void Forget() { *this = {}; }

		void Update(const Input& a_in)
		{
			m_away = a_in.phone ? 0.0F : m_away + a_in.dt;
			m_sits = a_in.seated ? m_sits + a_in.dt : 0.0F;
			if (!a_in.seated) m_haveSeat = m_usedSeat = false;
			if (a_in.phone) m_usedSeat = true;
			// not right after the phone went away: the eyes are still on their way down then
			if (a_in.seated && !a_in.phone && m_sits > 0.3F && (!m_usedSeat || m_away > 2.5F)) {
				m_seat = m_haveSeat ? m_seat + (a_in.eyes - m_seat) * std::min(1.0F, a_in.dt / 0.3F) : a_in.eyes;
				m_haveSeat = true;
			}
			const float rise = m_haveSeat ? a_in.eyes - m_seat : 0.0F;
			const float off = rise > 0.0F && rise < 1.2F ? rise : 0.0F;  // more is no seat, but a moved world
			m_drop = std::clamp(a_in.weight * (off - a_in.raise), -1.0F, 1.5F);
		}

	private:
		bool  m_haveSeat = false, m_usedSeat = false;
		float m_seat = 0, m_drop = 0;
		float m_away = 10, m_sits = 0;
	};
}
