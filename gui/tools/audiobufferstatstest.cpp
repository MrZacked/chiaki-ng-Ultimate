// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

#include "audiobufferstats.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <limits>

static unsigned checks = 0;

static void check(bool ok, const char *message)
{
	checks++;
	if(!ok)
	{
		std::fprintf(stderr, "FAIL: %s\n", message);
		std::exit(1);
	}
}

static bool near(double a, double b)
{
	return std::fabs(a - b) < 1e-8;
}

int main()
{
	AudioBufferStats stats;
	check(near(stats.milliseconds(9600), 0.0), "unconfigured format must not divide by zero");
	check(near(stats.ageMs(1000), 0.0), "an unobserved queue has no sample age");
	stats.configure(48000, 2, 0x8010, 16, 9600);
	check(stats.sample_rate == 48000 && stats.channels == 2 && stats.sample_format == 0x8010 && stats.sample_bits == 16,
		"negotiated SDL format must be retained");
	check(near(stats.milliseconds(stats.obtained_buffer_bytes), 50.0), "48 kHz stereo S16 buffer amount");
	stats.observe(19200, 9600, 1000000);
	check(near(stats.milliseconds(stats.queued_bytes), 100.0), "SDL software queue duration");
	check(near(stats.milliseconds(stats.ring_bytes), 50.0), "application ring duration");
	check(stats.observations == 1 && stats.empty_observations == 0, "nonempty observation counter");
	check(near(stats.ageMs(1012500), 12.5), "sample age uses monotonic microseconds");
	check(near(stats.ageMs(999000), 0.0), "sample age must not underflow");
	stats.observe(0, 1920, 2000000);
	stats.observe(0, 0, 2001000);
	check(stats.observations == 3 && stats.empty_observations == 2,
		"zero SDL samples are observations even if the app ring has data");
	stats.queue_trims = 2;
	stats.ring_trims = 3;
	stats.configure(44100, 2, 0x8010, 16, 1764);
	check(near(stats.milliseconds(1764), 10.0), "44.1 kHz conversion must not assume 48 kHz");
	check(stats.observations == 0 && stats.empty_observations == 0 && stats.queue_trims == 0 && stats.ring_trims == 0 &&
		stats.queued_bytes == 0 && stats.ring_bytes == 0 && stats.observed_us == 0,
		"reinitializing an audio device must reset every old-session observation and counter");
	stats.configure(48000, 6, 0x8010, 16, 5760);
	check(near(stats.milliseconds(5760), 10.0), "multichannel byte conversion");
	stats.configure(48000, 2, 0x8120, 32, 3840);
	check(near(stats.milliseconds(3840), 10.0), "32-bit sample conversion");
	const std::size_t large = std::numeric_limits<std::size_t>::max() / 4;
	check(std::fabs(stats.milliseconds(large) / (double(large) * 1000.0 / 384000.0) - 1.0) < 1e-12,
		"large byte counts must not overflow integer arithmetic");
	for(unsigned bits : {0u, 7u, 15u})
	{
		stats.configure(48000, 2, 0, bits, 0);
		check(near(stats.milliseconds(9600), 0.0), "invalid sample width must not produce a bogus duration");
	}
	stats.configure(0, 2, 0x8010, 16, 0);
	check(near(stats.milliseconds(9600), 0.0), "zero sample rate");
	stats.configure(48000, 0, 0x8010, 16, 0);
	check(near(stats.milliseconds(9600), 0.0), "zero channel count");
	std::printf("PASS: %u actual AudioBufferStats math/state checks; software observations only, no audio device or stream opened.\n", checks);
	return 0;
}
