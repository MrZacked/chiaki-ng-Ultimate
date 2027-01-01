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
	unsigned int similar_pairs;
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
	detector->similar_pairs = 0;
}

// 0 means unknown and leaves this classifier unchanged. Callers that lose a
// decoded picture's metadata must reset before classifying later pictures.
static inline bool chiaki_repeat_cadence_feed(ChiakiRepeatCadenceDetector *detector, size_t packet_size)
{
	if(!packet_size)
		return false;
	const size_t previous_size = detector->last_size;
	detector->last_size = packet_size;
	const double repeat_limit = (double)detector->last_new * 0.3;
	const bool small = packet_size < repeat_limit;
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
			detector->similar_pairs = 0;
			detector->expect_repeat = !small;
			return small;
		}
		return false;
	}

	if(detector->expect_repeat)
	{
		// A large picture from an earlier scene can dwarf both halves of
		// every subsequent pair. Release the stale phase when four pairs
		// in a row lose the alternating size contrast. Equal sizes alone
		// are common during a static hold and give no evidence of motion.
		const bool similar = small && previous_size < repeat_limit &&
				previous_size != packet_size && packet_size >= previous_size * 0.7 &&
				previous_size >= packet_size * 0.7;
		// Start counting only on a size inversion. A persistent smaller
		// second slot can be valid even with a weak ratio.
		if(!similar)
			detector->similar_pairs = 0;
		else if(detector->similar_pairs || packet_size > previous_size)
			detector->similar_pairs++;
		if(detector->similar_pairs >= 4)
		{
			chiaki_repeat_cadence_init(detector);
			detector->last_new = detector->last_size = packet_size;
			return false;
		}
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
