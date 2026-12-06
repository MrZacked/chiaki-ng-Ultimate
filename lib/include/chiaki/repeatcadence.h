// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

#ifndef CHIAKI_REPEATCADENCE_H
#define CHIAKI_REPEATCADENCE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Compressed-size heuristic for alternating new/repeated pictures. Packet
// size does not establish image novelty. Feed decoded pictures in order.
typedef struct chiaki_repeat_cadence_detector_t
{
	size_t last_new;
	size_t last_size;
	uint32_t history;
	int seen;
	int misses;
	bool locked;
	bool expect_repeat;
} ChiakiRepeatCadenceDetector;

static inline void chiaki_repeat_cadence_init(ChiakiRepeatCadenceDetector *detector)
{
	memset(detector, 0, sizeof(*detector));
}

static inline void chiaki_repeat_cadence_unlock(ChiakiRepeatCadenceDetector *detector)
{
	detector->locked = false;
	detector->history = 0;
	detector->seen = 0;
}

// 0 means unknown and leaves this classifier unchanged. Callers that lose a
// decoded picture's metadata must reset before classifying later pictures.
static inline bool chiaki_repeat_cadence_feed(ChiakiRepeatCadenceDetector *detector, size_t packet_size)
{
	if(!packet_size)
		return false;
	detector->last_size = packet_size;
	const bool small = detector->last_new > 0 && (double)packet_size < (double)detector->last_new * 0.3;
	if(!small)
		detector->last_new = packet_size;

	if(!detector->locked)
	{
		detector->history = (detector->history << 1) | (small ? 1u : 0u);
		if(detector->seen < 32)
			detector->seen++;
		// 12 frames (200 ms at 60 fps) strictly alternating.
		const uint32_t last12 = detector->history & 0xfffu;
		if(detector->seen >= 12 && (last12 == 0xaaau || last12 == 0x555u))
		{
			detector->locked = true;
			detector->misses = 0;
			detector->expect_repeat = !small;
			return small;
		}
		return false;
	}

	if(detector->expect_repeat)
	{
		if(small)
		{
			detector->misses = 0;
			detector->expect_repeat = false;
			return true;
		}
		// A new picture where a repeat was due: the game runs faster.
		if(++detector->misses >= 2)
			chiaki_repeat_cadence_unlock(detector);
		return false;
	}
	// Slot of a new picture: always kept. A small frame here means the game
	// dropped below 30 fps for a moment; keep the phase.
	detector->expect_repeat = true;
	return false;
}

static inline int chiaki_repeat_cadence_get(const ChiakiRepeatCadenceDetector *detector)
{
	return detector->locked ? 2 : 1;
}

#endif // CHIAKI_REPEATCADENCE_H
