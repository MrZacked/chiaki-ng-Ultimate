// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

#include <munit.h>

#include <chiaki/ffmpegdecoder.h>

#include <libavutil/frame.h>
#include <libavutil/avutil.h>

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
