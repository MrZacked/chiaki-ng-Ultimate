// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

#include <munit.h>

#include <chiaki/ffmpegdecoder.h>

#include <libavutil/frame.h>
#include <libavutil/avutil.h>

#include <stdlib.h>
#include <string.h>

#include "test_log.h"

/* A generated black 64x64 HEVC IDR, with VPS/SPS/PPS and without encoder SEI.
 * Repeating this independently decodable picture also exercises metadata-ring
 * wrap without an external encoder, input file, network or hardware device. */
#define RECOVERY_TEST_PACKET_SIZE 95
static uint8_t recovery_test_packet[RECOVERY_TEST_PACKET_SIZE + AV_INPUT_BUFFER_PADDING_SIZE] = {
	0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0x0c, 0x01, 0xff, 0xff, 0x04, 0x08, 0x00, 0x00, 0x03, 0x00,
	0x9f, 0xa8, 0x00, 0x00, 0x03, 0x00, 0x00, 0x1e, 0xba, 0x02, 0x40, 0x00, 0x00, 0x00, 0x01, 0x42,
	0x01, 0x01, 0x04, 0x08, 0x00, 0x00, 0x03, 0x00, 0x9f, 0xa8, 0x00, 0x00, 0x03, 0x00, 0x00, 0x1e,
	0xa0, 0x20, 0x81, 0x05, 0x96, 0xe9, 0x29, 0x30, 0xbc, 0x05, 0xa0, 0x20, 0x00, 0x00, 0x03, 0x00,
	0x20, 0x00, 0x00, 0x07, 0x81, 0x00, 0x00, 0x00, 0x01, 0x44, 0x01, 0xc0, 0x71, 0x81, 0x12, 0x00,
	0x00, 0x01, 0x28, 0x01, 0xad, 0xe0, 0xd1, 0x17, 0xff, 0xd3, 0x91, 0x73, 0x23, 0x8b, 0x80,
};

static void recovery_test_frame_available(ChiakiFfmpegDecoder *decoder, void *user)
{
	(void)decoder;
	(void)user;
}

static MunitResult test_recovery_after_no_picture(const MunitParameter params[], void *user)
{
	(void)user;
	const bool original_recovered = munit_parameters_get(params, "original_recovered")[0] == '1';
	const bool reject_packet = munit_parameters_get(params, "reject_packet")[0] == '1';
	ChiakiFfmpegDecoder decoder;
	munit_assert_int(chiaki_ffmpeg_decoder_init(&decoder, get_test_log(), CHIAKI_CODEC_H265, 60,
			NULL, NULL, recovery_test_frame_available, NULL), ==, CHIAKI_ERR_SUCCESS);
	munit_assert_true(chiaki_ffmpeg_decoder_video_sample_cb(recovery_test_packet,
			RECOVERY_TEST_PACKET_SIZE, 0, original_recovered, &decoder));
	if(reject_packet)
	{
		/* After draining begins FFmpeg rejects a new packet with EOF, while
		 * the earlier valid picture is still available for receive. */
		munit_assert_int(avcodec_send_packet(decoder.codec_context, NULL), ==, 0);
	}
	/* FFmpeg may accept invalid input before discovering it has no picture.
	 * It must not overwrite metadata of the valid picture still waiting. */
	uint8_t invalid_packet[8 + AV_INPUT_BUFFER_PADDING_SIZE] = {1, 2, 3, 4, 5, 6, 7, 8};
	const bool accepted = chiaki_ffmpeg_decoder_video_sample_cb(invalid_packet, 8, 0, !original_recovered, &decoder);
	if(reject_packet)
		munit_assert_false(accepted);
	int32_t lost;
	ChiakiFfmpegFrame output = chiaki_ffmpeg_decoder_pull_frame(&decoder, &lost);
	munit_assert_not_null(output.frame);
	munit_assert_int64(output.frame->pts, ==, 0);
	munit_assert_size(output.packet_size, ==, RECOVERY_TEST_PACKET_SIZE);
	munit_assert_int(output.recovered, ==, original_recovered);
	munit_assert_int(!!(output.frame->decode_error_flags & FF_DECODE_ERROR_INVALID_BITSTREAM), ==, original_recovered);
	av_frame_free(&output.frame);
	chiaki_ffmpeg_decoder_fini(&decoder);
	return MUNIT_OK;
}

static MunitResult test_recovery_metadata_ring_wrap(const MunitParameter params[], void *user)
{
	(void)params;
	(void)user;
	ChiakiFfmpegDecoder decoder;
	munit_assert_int(chiaki_ffmpeg_decoder_init(&decoder, get_test_log(), CHIAKI_CODEC_H265, 60,
			NULL, NULL, recovery_test_frame_available, NULL), ==, CHIAKI_ERR_SUCCESS);
	for(unsigned int i = 0; i < CHIAKI_FFMPEG_PACKET_SIZE_HISTORY + 16; i++)
	{
		const bool recovered = i % 3 == 1;
		const int64_t expected_pts = decoder.synthetic_packet_pts;
		munit_assert_true(chiaki_ffmpeg_decoder_video_sample_cb(recovery_test_packet,
				RECOVERY_TEST_PACKET_SIZE, 0, recovered, &decoder));
		int32_t lost;
		ChiakiFfmpegFrame output = chiaki_ffmpeg_decoder_pull_frame(&decoder, &lost);
		munit_assert_not_null(output.frame);
		munit_assert_int64(output.frame->pts, ==, expected_pts);
		munit_assert_size(output.packet_size, ==, RECOVERY_TEST_PACKET_SIZE);
		munit_assert_int(output.recovered, ==, recovered);
		munit_assert_int(!!(output.frame->decode_error_flags & FF_DECODE_ERROR_INVALID_BITSTREAM), ==, recovered);
		av_frame_free(&output.frame);
	}
	chiaki_ffmpeg_decoder_fini(&decoder);
	return MUNIT_OK;
}

static char *recovery_values[] = {"0", "1", NULL};
static MunitParameterEnum recovery_parameters[] = {
	{"original_recovered", recovery_values},
	{"reject_packet", recovery_values},
	{NULL, NULL},
};

/* Valid independently decodable pictures with trailing zero padding exercise
 * the existing compressed-size heuristic, not actual image identity. */
static int64_t cadence_test_send(ChiakiFfmpegDecoder *decoder, bool small, bool recovered)
{
	uint8_t packet[1024 + AV_INPUT_BUFFER_PADDING_SIZE] = {0};
	memcpy(packet, recovery_test_packet, RECOVERY_TEST_PACKET_SIZE);
	const int64_t pts = decoder->synthetic_packet_pts;
	munit_assert_true(chiaki_ffmpeg_decoder_video_sample_cb(packet,
			small ? RECOVERY_TEST_PACKET_SIZE : 1024, 0, recovered, decoder));
	return pts;
}

static MunitResult test_cadence_before_decoder_coalescing(const MunitParameter params[], void *user)
{
	(void)user;
	const int pull_every = atoi(munit_parameters_get(params, "pull_every"));
	const bool alternating = munit_parameters_get(params, "alternating")[0] == '1';
	ChiakiFfmpegDecoder decoder;
	munit_assert_int(chiaki_ffmpeg_decoder_init(&decoder, get_test_log(), CHIAKI_CODEC_H265, 60,
			NULL, NULL, recovery_test_frame_available, NULL), ==, CHIAKI_ERR_SUCCESS);
	ChiakiRepeatCadenceDetector reference;
	chiaki_repeat_cadence_init(&reference);
	uint64_t picture_serial = 0, last_returned_serial = 0;
	for(int i = 0; i < 96; i++)
	{
		const bool small = alternating && i % 2;
		const size_t size = small ? RECOVERY_TEST_PACKET_SIZE : 1024;
		const bool repeat = chiaki_repeat_cadence_feed(&reference, size);
		if(!repeat)
			picture_serial++;
		const bool recovered = i % 3 == 1;
		const int64_t pts = cadence_test_send(&decoder, small, recovered);
		if((i + 1) % pull_every && i != 95)
			continue;
		int32_t lost;
		ChiakiFfmpegFrame output = chiaki_ffmpeg_decoder_pull_frame(&decoder, &lost);
		munit_assert_not_null(output.frame);
		munit_assert_int64(output.frame->pts, ==, pts);
		munit_assert_size(output.packet_size, ==, size);
		munit_assert_int(output.recovered, ==, recovered);
		munit_assert_int(output.source_cadence, ==, chiaki_repeat_cadence_get(&reference));
		munit_assert_int(output.repeat_droppable, ==, repeat && picture_serial == last_returned_serial);
		last_returned_serial = picture_serial;
		av_frame_free(&output.frame);
	}
	for(int i = 0; i < 3; i++)
	{
		int32_t lost;
		ChiakiFfmpegFrame output = chiaki_ffmpeg_decoder_pull_frame(&decoder, &lost);
		munit_assert_null(output.frame);
		munit_assert_int(output.source_cadence, ==, 0);
		munit_assert_false(output.repeat_droppable);
	}
	chiaki_ffmpeg_decoder_fini(&decoder);
	return MUNIT_OK;
}

static MunitResult test_cadence_after_missing_picture(const MunitParameter params[], void *user)
{
	(void)params;
	(void)user;
	ChiakiFfmpegDecoder decoder;
	munit_assert_int(chiaki_ffmpeg_decoder_init(&decoder, get_test_log(), CHIAKI_CODEC_H265, 60,
			NULL, NULL, recovery_test_frame_available, NULL), ==, CHIAKI_ERR_SUCCESS);
	for(int i = 0; i < 13; i++)
	{
		cadence_test_send(&decoder, i % 2, false);
		int32_t lost;
		ChiakiFfmpegFrame output = chiaki_ffmpeg_decoder_pull_frame(&decoder, &lost);
		munit_assert_not_null(output.frame);
		av_frame_free(&output.frame);
	}
	munit_assert_int(chiaki_repeat_cadence_get(&decoder.repeat_cadence), ==, 2);
	// A repeat was lost. The following low-detail picture lands in the
	// old repeat slot but must be available for presentation.
	munit_assert_true(chiaki_ffmpeg_decoder_video_sample_cb(recovery_test_packet,
			RECOVERY_TEST_PACKET_SIZE, 1, false, &decoder));
	int32_t lost;
	ChiakiFfmpegFrame output = chiaki_ffmpeg_decoder_pull_frame(&decoder, &lost);
	munit_assert_not_null(output.frame);
	munit_assert_int(lost, ==, 1);
	munit_assert_size(output.packet_size, ==, RECOVERY_TEST_PACKET_SIZE);
	munit_assert_false(output.repeat_droppable);
	munit_assert_int(output.source_cadence, ==, 1);
	av_frame_free(&output.frame);
	chiaki_ffmpeg_decoder_fini(&decoder);
	return MUNIT_OK;
}

static MunitResult test_cadence_unknown_metadata(const MunitParameter params[], void *user)
{
	(void)user;
	const int unknown = atoi(munit_parameters_get(params, "unknown"));
	ChiakiFfmpegDecoder decoder;
	munit_assert_int(chiaki_ffmpeg_decoder_init(&decoder, get_test_log(), CHIAKI_CODEC_H265, 60,
			NULL, NULL, recovery_test_frame_available, NULL), ==, CHIAKI_ERR_SUCCESS);
	for(int i = 0; i < 12; i++)
	{
		cadence_test_send(&decoder, i % 2, false);
		int32_t lost;
		ChiakiFfmpegFrame output = chiaki_ffmpeg_decoder_pull_frame(&decoder, &lost);
		munit_assert_not_null(output.frame);
		av_frame_free(&output.frame);
	}
	munit_assert_int(chiaki_repeat_cadence_get(&decoder.repeat_cadence), ==, 2);
	// A rejected or accepted-without-picture input must not advance the phase.
	const ChiakiRepeatCadenceDetector before = decoder.repeat_cadence;
	const uint64_t serial_before = decoder.cadence_picture_serial;
	uint8_t invalid[8 + AV_INPUT_BUFFER_PADDING_SIZE] = {1, 2, 3, 4, 5, 6, 7, 8};
	chiaki_ffmpeg_decoder_video_sample_cb(invalid, 8, 0, false, &decoder);
	int32_t empty_lost;
	ChiakiFfmpegFrame empty = chiaki_ffmpeg_decoder_pull_frame(&decoder, &empty_lost);
	munit_assert_null(empty.frame);
	munit_assert_memory_equal(sizeof(before), &before, &decoder.repeat_cadence);
	munit_assert_uint64(decoder.cadence_picture_serial, ==, serial_before);
	if(unknown == 1)
		decoder.synthetic_packet_pts = AV_NOPTS_VALUE;
	const int64_t pts = cadence_test_send(&decoder, false, true);
	if(unknown == 0)
		memset(decoder.packet_sizes, 0, sizeof(decoder.packet_sizes));
	if(unknown == 2)
	{
		// Rejected packets can wrap the metadata ring while a decoded picture
		// is still pending. Its old size must not be guessed from newer data.
		munit_assert_int(avcodec_send_packet(decoder.codec_context, NULL), ==, 0);
		for(int i = 0; i < CHIAKI_FFMPEG_PACKET_SIZE_HISTORY; i++)
			munit_assert_false(chiaki_ffmpeg_decoder_video_sample_cb(recovery_test_packet,
					RECOVERY_TEST_PACKET_SIZE, 0, false, &decoder));
	}
	int32_t lost;
	ChiakiFfmpegFrame output = chiaki_ffmpeg_decoder_pull_frame(&decoder, &lost);
	munit_assert_not_null(output.frame);
	munit_assert_int64(output.frame->pts, ==, pts);
	munit_assert_size(output.packet_size, ==, 0);
	munit_assert_int(output.source_cadence, ==, 0);
	munit_assert_false(output.repeat_droppable);
	munit_assert_int(chiaki_repeat_cadence_get(&decoder.repeat_cadence), ==, 1);
	av_frame_free(&output.frame);
	if(unknown == 2)
	{
		chiaki_ffmpeg_decoder_fini(&decoder);
		munit_assert_int(chiaki_ffmpeg_decoder_init(&decoder, get_test_log(), CHIAKI_CODEC_H265, 60,
				NULL, NULL, recovery_test_frame_available, NULL), ==, CHIAKI_ERR_SUCCESS);
		munit_assert_uint64(decoder.cadence_picture_serial, ==, 0);
		munit_assert_uint64(decoder.cadence_last_returned_picture_serial, ==, 0);
	}
	else if(unknown == 1)
		decoder.synthetic_packet_pts = 1000000;
	cadence_test_send(&decoder, true, false);
	output = chiaki_ffmpeg_decoder_pull_frame(&decoder, &lost);
	munit_assert_not_null(output.frame);
	munit_assert_int(output.source_cadence, ==, 1);
	munit_assert_false(output.repeat_droppable);
	av_frame_free(&output.frame);
	chiaki_ffmpeg_decoder_fini(&decoder);
	return MUNIT_OK;
}

static char *cadence_pull_values[] = {"1", "2", "3", "5", NULL};
static MunitParameterEnum cadence_parameters[] = {
	{"pull_every", cadence_pull_values},
	{"alternating", recovery_values},
	{NULL, NULL},
};
static char *cadence_unknown_values[] = {"0", "1", "2", NULL};
static MunitParameterEnum cadence_unknown_parameters[] = {
	{"unknown", cadence_unknown_values},
	{NULL, NULL},
};

/* Helper: allocate an AVFrame with both timestamp fields set to AV_NOPTS_VALUE */
static AVFrame *alloc_blank_frame(void)
{
	AVFrame *f = av_frame_alloc();
	munit_assert_not_null(f);
	f->best_effort_timestamp = AV_NOPTS_VALUE;
	f->pts                   = AV_NOPTS_VALUE;
	return f;
}

/* pts = best_effort_timestamp * av_q2d(pkt_timebase) */
static MunitResult test_pts_from_best_effort(const MunitParameter params[], void *user)
{
	AVFrame *frame = alloc_blank_frame();
	frame->best_effort_timestamp = 12345;

	double pts = 0.0, dur = 0.0;
	/* 1/90000 timebase, 60 fps */
	chiaki_ffmpeg_frame_get_timing(
		frame,
		(AVRational){1, 90000},  /* pkt_timebase */
		(AVRational){0, 0},      /* ctx_timebase (invalid → not used) */
		(AVRational){60, 1},     /* framerate */
		&pts, &dur);

	munit_assert_double_equal(pts, 12345.0 / 90000.0, 9);
	munit_assert_double_equal(dur, 1.0 / 60.0, 9);

	av_frame_free(&frame);
	return MUNIT_OK;
}

/* best_effort_timestamp == AV_NOPTS_VALUE → fall back to frame->pts */
static MunitResult test_pts_fallback_to_pts(const MunitParameter params[], void *user)
{
	AVFrame *frame = alloc_blank_frame();
	frame->pts = 9000;  /* best_effort stays NOPTS */

	double pts = 0.0, dur = 0.0;
	chiaki_ffmpeg_frame_get_timing(
		frame,
		(AVRational){1, 90000},
		(AVRational){0, 0},
		(AVRational){30, 1},
		&pts, &dur);

	munit_assert_double_equal(pts, 9000.0 / 90000.0, 9);
	munit_assert_double_equal(dur, 1.0 / 30.0, 9);

	av_frame_free(&frame);
	return MUNIT_OK;
}

/* both timestamp fields == AV_NOPTS_VALUE → pts == 0.0 */
static MunitResult test_pts_both_nopts(const MunitParameter params[], void *user)
{
	AVFrame *frame = alloc_blank_frame();
	/* both stay AV_NOPTS_VALUE */

	double pts = -1.0, dur = 0.0;
	chiaki_ffmpeg_frame_get_timing(
		frame,
		(AVRational){1, 90000},
		(AVRational){0, 0},
		(AVRational){60, 1},
		&pts, &dur);

	munit_assert_double_equal(pts, 0.0, 9);

	av_frame_free(&frame);
	return MUNIT_OK;
}

/* pkt_timebase invalid → fall through to ctx_timebase */
static MunitResult test_timebase_fallback_to_ctx(const MunitParameter params[], void *user)
{
	AVFrame *frame = alloc_blank_frame();
	frame->best_effort_timestamp = 1000;

	double pts = 0.0, dur = 0.0;
	/* pkt_timebase invalid, ctx_timebase = 1/1000 */
	chiaki_ffmpeg_frame_get_timing(
		frame,
		(AVRational){0, 0},    /* invalid pkt_timebase */
		(AVRational){1, 1000}, /* ctx_timebase */
		(AVRational){60, 1},
		&pts, &dur);

	munit_assert_double_equal(pts, 1000.0 / 1000.0, 9);

	av_frame_free(&frame);
	return MUNIT_OK;
}

/* both timebases invalid → fall back to 1/1000000 (microsecond timebase) */
static MunitResult test_timebase_fallback_to_default(const MunitParameter params[], void *user)
{
	AVFrame *frame = alloc_blank_frame();
	frame->best_effort_timestamp = 1000000; /* 1 second in µs */

	double pts = 0.0, dur = 0.0;
	chiaki_ffmpeg_frame_get_timing(
		frame,
		(AVRational){0, 0},  /* invalid */
		(AVRational){0, 0},  /* invalid */
		(AVRational){60, 1},
		&pts, &dur);

	munit_assert_double_equal(pts, 1.0, 9);

	av_frame_free(&frame);
	return MUNIT_OK;
}

/* framerate invalid (0/0) → fps falls back to 60, duration = 1/60 */
static MunitResult test_duration_framerate_fallback(const MunitParameter params[], void *user)
{
	AVFrame *frame = alloc_blank_frame();
	frame->best_effort_timestamp = 0;

	double pts = 0.0, dur = 0.0;
	chiaki_ffmpeg_frame_get_timing(
		frame,
		(AVRational){1, 90000},
		(AVRational){0, 0},
		(AVRational){0, 0},  /* invalid framerate */
		&pts, &dur);

	munit_assert_double_equal(dur, 1.0 / 60.0, 9);

	av_frame_free(&frame);
	return MUNIT_OK;
}

/* 120 fps → duration = 1/120 */
static MunitResult test_duration_120fps(const MunitParameter params[], void *user)
{
	AVFrame *frame = alloc_blank_frame();
	frame->best_effort_timestamp = 0;

	double pts = 0.0, dur = 0.0;
	chiaki_ffmpeg_frame_get_timing(
		frame,
		(AVRational){1, 90000},
		(AVRational){0, 0},
		(AVRational){120, 1},
		&pts, &dur);

	munit_assert_double_equal(dur, 1.0 / 120.0, 9);

	av_frame_free(&frame);
	return MUNIT_OK;
}

MunitTest tests_ffmpegdecoder[] = {
	{
		"/cadence_after_missing_picture",
		test_cadence_after_missing_picture,
		NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL
	},
	{
		"/cadence_before_decoder_coalescing",
		test_cadence_before_decoder_coalescing,
		NULL, NULL, MUNIT_TEST_OPTION_NONE, cadence_parameters
	},
	{
		"/cadence_unknown_metadata",
		test_cadence_unknown_metadata,
		NULL, NULL, MUNIT_TEST_OPTION_NONE, cadence_unknown_parameters
	},
	{
		"/recovery_after_no_picture",
		test_recovery_after_no_picture,
		NULL, NULL, MUNIT_TEST_OPTION_NONE, recovery_parameters
	},
	{
		"/recovery_metadata_ring_wrap",
		test_recovery_metadata_ring_wrap,
		NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL
	},
	{
		"/pts_from_best_effort",
		test_pts_from_best_effort,
		NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL
	},
	{
		"/pts_fallback_to_pts",
		test_pts_fallback_to_pts,
		NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL
	},
	{
		"/pts_both_nopts",
		test_pts_both_nopts,
		NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL
	},
	{
		"/timebase_fallback_to_ctx",
		test_timebase_fallback_to_ctx,
		NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL
	},
	{
		"/timebase_fallback_to_default",
		test_timebase_fallback_to_default,
		NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL
	},
	{
		"/duration_framerate_fallback",
		test_duration_framerate_fallback,
		NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL
	},
	{
		"/duration_120fps",
		test_duration_120fps,
		NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL
	},
	{ NULL, NULL, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL }
};
