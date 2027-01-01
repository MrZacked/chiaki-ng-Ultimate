// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

#include <munit.h>
#include <chiaki/config.h>
#include <chiaki/session.h>
#include <chiaki/videoreceiver.h>
#include "../lib/src/takionvideo.h"
#include <string.h>
#include <stdlib.h>

#if CHIAKI_LIB_ENABLE_FFMPEG_DECODER
#include <chiaki/ffmpegdecoder.h>
#endif

/* Generated black 64x64 HEVC VPS/SPS/PPS and IDR, with encoder SEI removed.
 * The IDR's three-byte start code is extended to four bytes for the receiver.
 * No input files, encoder, console, network or hardware device are required. */
static const uint8_t video_header[] = {
	0,0,0,1,0x40,1,0x0c,1,0xff,0xff,4,8,0,0,3,0,
	0x9f,0xa8,0,0,3,0,0,0x1e,0xba,2,0x40,0,0,0,1,0x42,
	1,1,4,8,0,0,3,0,0x9f,0xa8,0,0,3,0,0,0x1e,
	0xa0,0x20,0x81,5,0x96,0xe9,0x29,0x30,0xbc,5,0xa0,0x20,0,0,3,0,
	0x20,0,0,7,0x81,0,0,0,1,0x44,1,0xc0,0x71,0x81,0x12,
};
static const uint8_t video_idr[] = {
	0,0,0,1,0x28,1,0xad,0xe0,0xd1,0x17,0xff,0xd3,0x91,0x73,0x23,0x8b,0x80,
};

/* This executable compiles the actual receiver source. Only its outgoing
 * network/event boundaries are replaced; frame assembly and FEC remain real. */
ChiakiErrorCode stream_connection_send_corrupt_frame(ChiakiStreamConnection *connection, ChiakiSeqNum16 start, ChiakiSeqNum16 end)
{
	(void)connection; (void)start; (void)end;
	return CHIAKI_ERR_SUCCESS;
}
ChiakiErrorCode stream_connection_send_idr_request(ChiakiStreamConnection *connection)
{
	(void)connection;
	return CHIAKI_ERR_SUCCESS;
}
void chiaki_session_send_event(ChiakiSession *session, ChiakiEvent *event)
{
	(void)session; (void)event;
}

typedef struct
{
	ChiakiSession session;
	ChiakiVideoReceiver receiver;
	ChiakiLog log;
	int callbacks;
	int32_t lost[8];
	bool reject_next;
#if CHIAKI_LIB_ENABLE_FFMPEG_DECODER
	ChiakiFfmpegDecoder *decoder;
#endif
} VideoFixture;

static bool video_sample(uint8_t *buf, size_t size, int32_t lost, bool recovered, void *user)
{
	VideoFixture *fixture = user;
	bool is_header = size == sizeof(video_header) && memcmp(buf, video_header, size) == 0;
	if(!is_header)
	{
		munit_assert_int(fixture->callbacks, <, 8);
		fixture->lost[fixture->callbacks++] = lost;
	}
#if CHIAKI_LIB_ENABLE_FFMPEG_DECODER
	if(fixture->decoder)
		return chiaki_ffmpeg_decoder_video_sample_cb(buf, size, lost, recovered, fixture->decoder);
#else
	(void)recovered;
#endif
	if(!is_header && fixture->reject_next)
	{
		fixture->reject_next = false;
		return false;
	}
	return true;
}

static void video_init(VideoFixture *fixture)
{
	memset(fixture, 0, sizeof(*fixture));
	chiaki_log_init(&fixture->log, 0, NULL, NULL);
	fixture->session.log = &fixture->log;
	fixture->session.connect_info.video_profile.codec = CHIAKI_CODEC_H265;
	fixture->session.video_sample_cb = video_sample;
	fixture->session.video_sample_cb_user = fixture;
	chiaki_video_receiver_init(&fixture->receiver, &fixture->session, NULL);
	ChiakiVideoProfile profile = {0};
	profile.width = profile.height = 64;
	profile.header = calloc(sizeof(video_header) + CHIAKI_VIDEO_BUFFER_PADDING_SIZE, 1);
	munit_assert_not_null(profile.header);
	memcpy(profile.header, video_header, sizeof(video_header));
	profile.header_sz = sizeof(video_header);
	chiaki_video_receiver_stream_info(&fixture->receiver, &profile, 1);
}

static void video_packet(VideoFixture *fixture, uint16_t index, int partial, uint8_t profile)
{
	uint8_t data[sizeof(video_idr) + 2] = {0};
	memcpy(data + 2, video_idr, sizeof(video_idr));
	ChiakiTakionAVPacket packet = {0};
	packet.is_video = true;
	packet.frame_index = index;
	packet.adaptive_stream_index = profile;
	packet.data = data;
	packet.data_size = sizeof(data);
	packet.units_in_frame_total = partial == 3 ? 0 : partial ? 3 : 1;
	/* A non-last partial unit fails only when a later frame flushes it. */
	packet.unit_index = partial == 1 ? 2 : 0;
	chiaki_video_receiver_av_packet(&fixture->receiver, &packet);
}

static MunitResult test_unused_video_parity(const MunitParameter params[], void *user)
{
	(void)params; (void)user;
	VideoFixture fixture;
	video_init(&fixture);
	uint8_t data[sizeof(video_idr) + 2] = {0};
	memcpy(data + 2, video_idr, sizeof(video_idr));
	ChiakiTakionAVPacket packet = {0};
	packet.is_video = true;
	packet.frame_index = UINT16_MAX;
	packet.packet_index = UINT16_MAX - 1;
	packet.units_in_frame_total = 3;
	packet.units_in_frame_fec = 2;
	packet.data = data;
	packet.data_size = sizeof(data);
	chiaki_video_receiver_av_packet(&fixture.receiver, &packet);
	munit_assert_true(packet.video_frame_complete);
	munit_assert_int(fixture.callbacks, ==, 1);

	ChiakiTakion takion = {0};
	ChiakiReorderQueue *queue = &takion.video_queue;
	munit_assert_int(chiaki_reorder_queue_init_16(queue, 3, UINT16_MAX), ==, CHIAKI_ERR_SUCCESS);
	takion_video_note_completion(&takion, &packet);
	TakionAVPacketEntry next = {0};
	next.packet = packet;
	next.packet.frame_index = 0;
	next.packet.packet_index = 1;
	next.packet.units_in_frame_total = 4;
	chiaki_reorder_queue_push(queue, 1, &next);
	munit_assert_false(takion_video_skip_unused_fec(&takion, queue));
	TakionAVPacketEntry second = next;
	second.packet.unit_index = 1;
	second.packet.packet_index = 2;
	chiaki_reorder_queue_push(queue, 2, &second);
	// A gap can contain source data until the next frame confirms the boundary.
	next.packet.unit_index = 1;
	munit_assert_false(takion_video_skip_unused_fec(&takion, queue));
	next.packet.unit_index = 0;
	next.packet.frame_index = 1;
	munit_assert_false(takion_video_skip_unused_fec(&takion, queue));
	next.packet.frame_index = 0;
	munit_assert_uint64(queue->begin, ==, UINT16_MAX);
	munit_assert_true(takion_video_skip_unused_fec(&takion, queue));
	uint64_t seq;
	void *entry;
	munit_assert_true(chiaki_reorder_queue_pull(queue, &seq, &entry));
	munit_assert_uint64(seq, ==, 1);
	munit_assert_ptr_equal(entry, &next);
	munit_assert_true(chiaki_reorder_queue_pull(queue, &seq, &entry));
	munit_assert_ptr_equal(entry, &second);
	munit_assert_uint64(queue->count, ==, 0);

	fixture.reject_next = true;
	next.packet.units_in_frame_total = 3;
	chiaki_video_receiver_av_packet(&fixture.receiver, &next.packet);
	munit_assert_false(next.packet.video_frame_complete);
	takion_video_note_completion(&takion, &next.packet);
	munit_assert_uint16(takion.video_queue_fec_remaining, ==, 0);
	chiaki_reorder_queue_fini(queue);
	chiaki_video_receiver_fini(&fixture.receiver);

	// Frame zero matches the initial completion index, even on rejection.
	video_init(&fixture);
	fixture.reject_next = true;
	packet.frame_index = 0;
	chiaki_video_receiver_av_packet(&fixture.receiver, &packet);
	munit_assert_int(fixture.callbacks, ==, 1);
	munit_assert_false(packet.video_frame_complete);
	chiaki_video_receiver_fini(&fixture.receiver);
	return MUNIT_OK;
}

static MunitResult test_loss_accounting(const MunitParameter params[], void *user)
{
	(void)user;
	const char *scenario = munit_parameters_get(params, "scenario");
	VideoFixture fixture;
	video_init(&fixture);
	uint16_t first = strstr(scenario, "wrap") ? 65534 : 1;
	video_packet(&fixture, first, 0, 0);
	munit_assert_int(fixture.callbacks, ==, 1);
	munit_assert_int(fixture.lost[0], ==, 0);
	if(strcmp(scenario, "consecutive") == 0)
	{
		video_packet(&fixture, 2, 1, 0);
		video_packet(&fixture, 3, 1, 0);
		video_packet(&fixture, 4, 0, 0);
	}
	else if(strcmp(scenario, "fec-wrap") == 0)
	{
		video_packet(&fixture, 0, 1, 0);
		video_packet(&fixture, 1, 0, 0);
	}
	else if(strcmp(scenario, "partial-then-gap") == 0)
	{
		video_packet(&fixture, 2, 2, 0);
		video_packet(&fixture, 4, 0, 0);
	}
	else if(strcmp(scenario, "fec-then-gap") == 0)
	{
		video_packet(&fixture, 2, 1, 0);
		video_packet(&fixture, 4, 0, 0);
	}
	else
		video_packet(&fixture, (uint16_t)(first + 3), 0, 0);
	munit_assert_int(fixture.callbacks, ==, 2);
	munit_assert_int(fixture.lost[1], ==, 2);
	munit_assert_int(fixture.receiver.frames_lost, ==, 0);
	munit_assert_int(chiaki_video_receiver_get_frames_lost_total(&fixture.receiver), ==, 2);
	/* Neither duplicate/old packets nor an invalid profile create losses. */
	video_packet(&fixture, (uint16_t)(first + 3), 0, 0);
	video_packet(&fixture, first, 0, 0);
	video_packet(&fixture, (uint16_t)(first + 10), 0, 1);
	munit_assert_int(fixture.callbacks, ==, 2);
	munit_assert_int(chiaki_video_receiver_get_frames_lost_total(&fixture.receiver), ==, 2);
	video_packet(&fixture, (uint16_t)(first + 4), 0, 0);
	munit_assert_int(fixture.callbacks, ==, 3);
	munit_assert_int(fixture.lost[2], ==, 0);
	chiaki_video_receiver_fini(&fixture.receiver);
	return MUNIT_OK;
}

static MunitResult test_callback_rejection(const MunitParameter params[], void *user)
{
	(void)params; (void)user;
	VideoFixture fixture;
	video_init(&fixture);
	video_packet(&fixture, 1, 0, 0);
	fixture.reject_next = true;
	video_packet(&fixture, 3, 0, 0);
	video_packet(&fixture, 4, 0, 0);
	munit_assert_int(fixture.callbacks, ==, 3);
	munit_assert_int(fixture.lost[1], ==, 1);
	munit_assert_int(fixture.lost[2], ==, 0);
	munit_assert_int(chiaki_video_receiver_get_frames_lost_total(&fixture.receiver), ==, 1);
	chiaki_video_receiver_fini(&fixture.receiver);
	return MUNIT_OK;
}

static MunitResult test_healthy_ordered(const MunitParameter params[], void *user)
{
	(void)user;
	VideoFixture fixture;
	video_init(&fixture);
	uint16_t first = strcmp(munit_parameters_get(params, "start"), "wrap") == 0 ? 65534 : 1;
	video_packet(&fixture, first, 0, 0);
	video_packet(&fixture, (uint16_t)(first + 1), 0, 0);
	video_packet(&fixture, (uint16_t)(first + 2), 0, 0);
	video_packet(&fixture, (uint16_t)(first + 2), 0, 0); // duplicate
	video_packet(&fixture, first, 0, 0); // old
	video_packet(&fixture, (uint16_t)(first + 10), 0, 1); // invalid profile
	video_packet(&fixture, (uint16_t)(first + 3), 0, 0);
	munit_assert_int(fixture.callbacks, ==, 4);
	for(int i = 0; i < fixture.callbacks; i++)
		munit_assert_int(fixture.lost[i], ==, 0);
	munit_assert_int(chiaki_video_receiver_get_frames_lost_total(&fixture.receiver), ==, 0);
	munit_assert_int(fixture.receiver.frame_index_prev_complete, ==, (uint16_t)(first + 3));
	chiaki_video_receiver_fini(&fixture.receiver);
	return MUNIT_OK;
}

static MunitResult test_absent_index_not_recounted_after_malformed(const MunitParameter params[], void *user)
{
	(void)params; (void)user;
	VideoFixture fixture;
	video_init(&fixture);
	video_packet(&fixture, 1, 0, 0);
	// Index 2 is entirely absent; malformed indices 3/4 reach the receiver
	// but cannot be flushed. They must not cause index 2 to be counted again.
	video_packet(&fixture, 3, 3, 0);
	video_packet(&fixture, 4, 3, 0);
	video_packet(&fixture, 5, 0, 0);
	munit_assert_int(fixture.callbacks, ==, 2);
	munit_assert_int(fixture.lost[1], ==, 1);
	munit_assert_int(chiaki_video_receiver_get_frames_lost_total(&fixture.receiver), ==, 1);
	chiaki_video_receiver_fini(&fixture.receiver);
	return MUNIT_OK;
}

#if CHIAKI_LIB_ENABLE_FFMPEG_DECODER
static void frame_available(ChiakiFfmpegDecoder *decoder, void *user) { (void)decoder; (void)user; }
static MunitResult test_loss_advances_decoder_pts(const MunitParameter params[], void *user)
{
	(void)user;
	const char *scenario = munit_parameters_get(params, "scenario");
	VideoFixture fixture;
	ChiakiFfmpegDecoder decoder;
	video_init(&fixture);
	munit_assert_int(chiaki_ffmpeg_decoder_init(&decoder, &fixture.log, CHIAKI_CODEC_H265,
		60, NULL, NULL, frame_available, NULL), ==, CHIAKI_ERR_SUCCESS);
	fixture.decoder = &decoder;
	bool wrap = strcmp(scenario, "fec-wrap") == 0;
	video_packet(&fixture, wrap ? 65534 : 1, 0, 0);
	int32_t lost;
	ChiakiFfmpegFrame first = chiaki_ffmpeg_decoder_pull_frame(&decoder, &lost);
	munit_assert_not_null(first.frame);
	int64_t first_pts = first.frame->pts;
	av_frame_free(&first.frame);
	if(wrap)
		video_packet(&fixture, 0, 1, 0);
	else if(strcmp(scenario, "rejected-callback") == 0)
	{
		munit_assert_int(avcodec_send_packet(decoder.codec_context, NULL), ==, 0);
		video_packet(&fixture, 3, 0, 0);
		munit_assert_int(fixture.receiver.frame_index_prev_complete, ==, 1);
		avcodec_flush_buffers(decoder.codec_context);
	}
	video_packet(&fixture, wrap ? 1 : 4, 0, 0);
	ChiakiFfmpegFrame next = chiaki_ffmpeg_decoder_pull_frame(&decoder, &lost);
	munit_assert_not_null(next.frame);
	munit_assert_int64(next.frame->pts - first_pts, ==, 3 * 16667);
	munit_assert_int(lost, ==, strcmp(scenario, "rejected-callback") == 0 ? 1 : 2);
	av_frame_free(&next.frame);
	chiaki_ffmpeg_decoder_fini(&decoder);
	chiaki_video_receiver_fini(&fixture.receiver);
	return MUNIT_OK;
}
#endif


static void video_p_packet(VideoFixture *fixture, uint16_t index)
{
	/* Minimal P slice header for receiver classification only. No decoded
	 * picture is claimed by this callback-state test. */
	uint8_t data[32] = {0,0,0,0,0,1,2,1,0xd0};
	unsigned bit = 5 + fixture->receiver.bitstream.h265.sps.log2_max_pic_order_cnt_lsb_minus4 + 4;
	data[8 + bit / 8] |= (uint8_t)(1u << (7 - bit % 8));
	ChiakiTakionAVPacket packet = {0};
	packet.is_video = true; packet.frame_index = index; packet.data = data;
	packet.data_size = sizeof(data); packet.units_in_frame_total = 1;
	chiaki_video_receiver_av_packet(&fixture->receiver, &packet);
}

static MunitResult test_idr_callback_rejection(const MunitParameter params[], void *user)
{
	(void)params; (void)user;
	VideoFixture fixture;
	video_init(&fixture);
	video_packet(&fixture, 1, 0, 0);
	/* Manual RequestIDR sets the same state even when IDR-on-FEC is off. */
	chiaki_video_receiver_set_waiting_for_idr(&fixture.receiver, true);
	fixture.reject_next = true;
	video_packet(&fixture, 2, 0, 0);
	munit_assert_true(chiaki_video_receiver_get_waiting_for_idr(&fixture.receiver));
	munit_assert_int(fixture.receiver.frame_index_prev_complete, ==, 1);
	video_p_packet(&fixture, 3);
	munit_assert_int(fixture.callbacks, ==, 2);
	video_packet(&fixture, 4, 0, 0);
	munit_assert_false(chiaki_video_receiver_get_waiting_for_idr(&fixture.receiver));
	munit_assert_int(fixture.receiver.frame_index_prev_complete, ==, 4);
	video_p_packet(&fixture, 5);
	munit_assert_int(fixture.callbacks, ==, 4);
	chiaki_video_receiver_fini(&fixture.receiver);
	return MUNIT_OK;
}

#if CHIAKI_LIB_ENABLE_FFMPEG_DECODER
static MunitResult test_idr_rejected_by_ffmpeg(const MunitParameter params[], void *user)
{
	(void)params; (void)user;
	VideoFixture fixture;
	ChiakiFfmpegDecoder decoder;
	video_init(&fixture);
	munit_assert_int(chiaki_ffmpeg_decoder_init(&decoder, &fixture.log, CHIAKI_CODEC_H265,
		60, NULL, NULL, frame_available, NULL), ==, CHIAKI_ERR_SUCCESS);
	fixture.decoder = &decoder;
	video_packet(&fixture, 1, 0, 0);
	int32_t lost;
	ChiakiFfmpegFrame first = chiaki_ffmpeg_decoder_pull_frame(&decoder, &lost);
	munit_assert_not_null(first.frame);
	av_frame_free(&first.frame);
	chiaki_video_receiver_set_waiting_for_idr(&fixture.receiver, true);
	munit_assert_int(avcodec_send_packet(decoder.codec_context, NULL), ==, 0);
	video_packet(&fixture, 2, 0, 0);
	munit_assert_true(chiaki_video_receiver_get_waiting_for_idr(&fixture.receiver));
	munit_assert_int(fixture.receiver.frame_index_prev_complete, ==, 1);
	avcodec_flush_buffers(decoder.codec_context);
	video_packet(&fixture, 3, 0, 0);
	munit_assert_false(chiaki_video_receiver_get_waiting_for_idr(&fixture.receiver));
	munit_assert_int(fixture.receiver.frame_index_prev_complete, ==, 3);
	ChiakiFfmpegFrame next = chiaki_ffmpeg_decoder_pull_frame(&decoder, &lost);
	munit_assert_not_null(next.frame);
	av_frame_free(&next.frame);
	chiaki_ffmpeg_decoder_fini(&decoder);
	chiaki_video_receiver_fini(&fixture.receiver);
	return MUNIT_OK;
}
#endif


#if CHIAKI_LIB_ENABLE_FFMPEG_DECODER
/* Receiver/decoder missed-picture counters include deliberately skipped P
 * pictures. Congestion feedback uses separate packet statistics. */
static MunitResult test_wait_period_pts(const MunitParameter params[], void *user)
{
	(void)user;
	bool reject_first = strcmp(munit_parameters_get(params, "mode"), "reject-first") == 0;
	VideoFixture fixture;
	ChiakiFfmpegDecoder decoder;
	video_init(&fixture);
	munit_assert_int(chiaki_ffmpeg_decoder_init(&decoder, &fixture.log, CHIAKI_CODEC_H265,
		60, NULL, NULL, frame_available, NULL), ==, CHIAKI_ERR_SUCCESS);
	fixture.decoder = &decoder;
	munit_assert_false(fixture.session.connect_info.enable_idr_on_fec_failure);
	video_packet(&fixture, 1, 0, 0);
	int32_t lost;
	ChiakiFfmpegFrame first = chiaki_ffmpeg_decoder_pull_frame(&decoder, &lost);
	munit_assert_not_null(first.frame);
	int64_t first_pts = first.frame->pts;
	av_frame_free(&first.frame);
	chiaki_video_receiver_set_waiting_for_idr(&fixture.receiver, true);
	if(reject_first) {
		munit_assert_int(avcodec_send_packet(decoder.codec_context, NULL), ==, 0);
		video_packet(&fixture, 2, 0, 0);
		munit_assert_true(chiaki_video_receiver_get_waiting_for_idr(&fixture.receiver));
		avcodec_flush_buffers(decoder.codec_context);
	} else {
		video_p_packet(&fixture, 2);
	}
	video_p_packet(&fixture, 3);
	munit_assert_true(chiaki_video_receiver_get_waiting_for_idr(&fixture.receiver));
	video_packet(&fixture, 4, 0, 0);
	ChiakiFfmpegFrame next = chiaki_ffmpeg_decoder_pull_frame(&decoder, &lost);
	munit_assert_not_null(next.frame);
	munit_assert_int64(next.frame->pts - first_pts, ==, 3 * 16667);
	munit_assert_int(lost, ==, reject_first ? 1 : 2);
	munit_assert_int(chiaki_video_receiver_get_frames_lost_total(&fixture.receiver), ==, reject_first ? 1 : 2);
	av_frame_free(&next.frame);
	chiaki_ffmpeg_decoder_fini(&decoder);
	chiaki_video_receiver_fini(&fixture.receiver);
	return MUNIT_OK;
}
static char *wait_modes[] = {"two-skips", "reject-first", NULL};
static MunitParameterEnum wait_params[] = {{"mode", wait_modes}, {NULL, NULL}};
#endif

static char *loss_scenarios[] = {"consecutive", "fec-wrap", "gap", "gap-wrap", "partial-then-gap", "fec-then-gap", NULL};
static MunitParameterEnum loss_params[] = {{"scenario", loss_scenarios}, {NULL, NULL}};
static char *healthy_starts[] = {"ordinary", "wrap", NULL};
static MunitParameterEnum healthy_params[] = {{"start", healthy_starts}, {NULL, NULL}};
#if CHIAKI_LIB_ENABLE_FFMPEG_DECODER
static char *pts_scenarios[] = {"fec-wrap", "gap", "rejected-callback", NULL};
static MunitParameterEnum pts_params[] = {{"scenario", pts_scenarios}, {NULL, NULL}};
#endif
static MunitTest tests[] = {
	{"/unused_video_parity", test_unused_video_parity, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL},
#if CHIAKI_LIB_ENABLE_FFMPEG_DECODER
	{"/wait_period_pts", test_wait_period_pts, NULL, NULL, MUNIT_TEST_OPTION_NONE, wait_params},
#endif
	{"/idr_callback_rejection", test_idr_callback_rejection, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL},
#if CHIAKI_LIB_ENABLE_FFMPEG_DECODER
	{"/idr_rejected_by_ffmpeg", test_idr_rejected_by_ffmpeg, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL},
#endif
	{"/loss_accounting", test_loss_accounting, NULL, NULL, MUNIT_TEST_OPTION_NONE, loss_params},
	{"/callback_rejection", test_callback_rejection, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL},
	{"/healthy_ordered", test_healthy_ordered, NULL, NULL, MUNIT_TEST_OPTION_NONE, healthy_params},
	{"/absent_index_not_recounted_after_malformed", test_absent_index_not_recounted_after_malformed, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL},
#if CHIAKI_LIB_ENABLE_FFMPEG_DECODER
	{"/loss_advances_decoder_pts", test_loss_advances_decoder_pts, NULL, NULL, MUNIT_TEST_OPTION_NONE, pts_params},
#endif
	{NULL, NULL, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL},
};
int main(int argc, char **argv)
{
	MunitSuite suite = {"/videoreceiver", tests, NULL, 1, MUNIT_SUITE_OPTION_NONE};
	return munit_suite_main(&suite, NULL, argc, argv);
}
