// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

#ifndef CHIAKI_GUI_AUDIOBUFFERSTATS_H
#define CHIAKI_GUI_AUDIOBUFFERSTATS_H

#include <cstddef>
#include <cstdint>

// A stored software-queue observation, not hardware latency or an underrun
// detector. StreamSession protects this value with its diagnostics mutex.
struct AudioBufferStats
{
	unsigned sample_rate = 0;
	unsigned channels = 0;
	unsigned sample_format = 0;
	unsigned sample_bits = 0;
	std::size_t obtained_buffer_bytes = 0;
	std::size_t queued_bytes = 0;
	std::size_t ring_bytes = 0;
	std::uint64_t observations = 0;
	std::uint64_t empty_observations = 0;
	std::uint64_t queue_trims = 0;
	std::uint64_t ring_trims = 0;
	std::uint64_t observed_us = 0;

	void configure(unsigned rate, unsigned channel_count, unsigned format,
		unsigned bits, std::size_t buffer_bytes)
	{
		*this = AudioBufferStats();
		sample_rate = rate;
		channels = channel_count;
		sample_format = format;
		sample_bits = bits;
		obtained_buffer_bytes = buffer_bytes;
	}

	double milliseconds(std::size_t bytes) const
	{
		if(!sample_rate || !channels || !sample_bits || sample_bits % 8)
			return 0.0;
		const double bytes_per_second = double(sample_rate) * channels * (sample_bits / 8);
		return double(bytes) * 1000.0 / bytes_per_second;
	}

	void observe(std::size_t queued, std::size_t ring, std::uint64_t now_us)
	{
		queued_bytes = queued;
		ring_bytes = ring;
		observed_us = now_us;
		observations++;
		// A zero SDL queue can also occur at startup or between incoming frames.
		// Count observations, never label them as distinct hardware underruns.
		if(!queued)
			empty_observations++;
	}

	double ageMs(std::uint64_t now_us) const
	{
		return observations && now_us >= observed_us ? double(now_us - observed_us) / 1000.0 : 0.0;
	}
};

#endif // CHIAKI_GUI_AUDIOBUFFERSTATS_H
