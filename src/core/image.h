// A picture as RGBA pixels: what the canvas draws into and the phone shows (SetImage).
#pragma once

#include "core/pointer.h"

#include <cstdint>
#include <vector>

namespace Notes
{
	struct Image
	{
		int                  w = 0, h = 0;
		std::vector<uint8_t> rgba;  // w * h * 4, rows top to bottom
		PhoneMouse::Targets  targets;  // what the mouse can point at on it

		bool Empty() const { return w <= 0 || h <= 0; }
	};
}
