// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

#include <munit.h>
#include <chiaki/feedbacksender.h>
#include <chiaki/time.h>

#include "test_log.h"

#include <string.h>
#ifdef _WIN32
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <sys/select.h>
#include <sys/socket.h>
#endif

typedef struct feedback_test_t
{
	ChiakiTakion takion;
	ChiakiGKCrypt crypt;
	chiaki_socket_t peer;
	ChiakiFeedbackSender sender;
	bool sender_started;
} FeedbackTest;

typedef struct feedback_packet_t
{
	uint8_t buf[0xc + CHIAKI_FEEDBACK_HISTORY_PACKET_BUF_SIZE];
	size_t size;
	ChiakiSeqNum16 seq_num;
} FeedbackPacket;

static void *feedback_setup(const MunitParameter params[], void *user)
{
#ifdef _WIN32
	WSADATA wsa;
	munit_assert_int(WSAStartup(MAKEWORD(2, 2), &wsa), ==, 0);
#endif
	FeedbackTest *test = munit_calloc(1, sizeof(*test));
	test->takion.log = get_test_log();
	test->takion.version = 12;
	test->peer = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	test->takion.sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	munit_assert_false(CHIAKI_SOCKET_IS_INVALID(test->peer));
	munit_assert_false(CHIAKI_SOCKET_IS_INVALID(test->takion.sock));

	struct sockaddr_in addr = { 0 };
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	munit_assert_int(bind(test->peer, (struct sockaddr *)&addr, sizeof(addr)), ==, 0);
#ifdef _WIN32
	int addr_size = sizeof(addr);
#else
	socklen_t addr_size = sizeof(addr);
#endif
	munit_assert_int(getsockname(test->peer, (struct sockaddr *)&addr, &addr_size), ==, 0);
	munit_assert_int(connect(test->takion.sock, (struct sockaddr *)&addr, sizeof(addr)), ==, 0);

	// Fixed test keys only: packets never leave the loopback interface.
	const uint8_t handshake_key[16] = { 0 };
	const uint8_t ecdh_secret[32] = { 0 };
	munit_assert_int(chiaki_gkcrypt_init(&test->crypt, test->takion.log, 0, 2,
		handshake_key, ecdh_secret), ==, CHIAKI_ERR_SUCCESS);
	test->takion.gkcrypt_local = &test->crypt;
	munit_assert_int(chiaki_mutex_init(&test->takion.gkcrypt_local_mutex, true), ==, CHIAKI_ERR_SUCCESS);
	return test;
}

static void feedback_teardown(void *user)
{
	FeedbackTest *test = user;
	if(test->sender_started)
		chiaki_feedback_sender_fini(&test->sender);
	chiaki_mutex_fini(&test->takion.gkcrypt_local_mutex);
	chiaki_gkcrypt_fini(&test->crypt);
	CHIAKI_SOCKET_CLOSE(test->takion.sock);
	CHIAKI_SOCKET_CLOSE(test->peer);
	free(test);
#ifdef _WIN32
	WSACleanup();
#endif
}

static void start_sender(FeedbackTest *test, ChiakiSeqNum16 first_seq_num)
{
	munit_assert_int(chiaki_feedback_sender_init(&test->sender, &test->takion), ==, CHIAKI_ERR_SUCCESS);
	test->sender_started = true;
	chiaki_mutex_lock(&test->sender.state_mutex);
	test->sender.history_seq_num = first_seq_num;
	chiaki_mutex_unlock(&test->sender.state_mutex);
}

static FeedbackPacket receive_packet(FeedbackTest *test, uint8_t type)
{
	const uint64_t deadline = chiaki_time_now_monotonic_ms() + 5000;
	while(chiaki_time_now_monotonic_ms() < deadline)
	{
		fd_set set;
		FD_ZERO(&set);
		FD_SET(test->peer, &set);
		struct timeval timeout = { 0, 100000 };
		int ready = select((int)test->peer + 1, &set, NULL, NULL, &timeout);
		munit_assert_int(ready, >=, 0);
		if(!ready)
			continue;
		FeedbackPacket packet;
		int size = recv(test->peer, (CHIAKI_SOCKET_BUF_TYPE)packet.buf, sizeof(packet.buf), 0);
		munit_assert_int(size, >=, 0xc);
		if(packet.buf[0] != type)
			continue;
		packet.size = (size_t)size;
		packet.seq_num = ntohs(*((chiaki_unaligned_uint16_t *)(packet.buf + 1)));
		uint64_t key_pos = ntohl(*((chiaki_unaligned_uint32_t *)(packet.buf + 4)));
		munit_assert_int(chiaki_gkcrypt_decrypt(&test->crypt, key_pos + CHIAKI_GKCRYPT_BLOCK_SIZE,
			packet.buf + 0xc, packet.size - 0xc), ==, CHIAKI_ERR_SUCCESS);
		return packet;
	}
	munit_error("Timed out waiting for loopback feedback packet");
	return (FeedbackPacket){ 0 };
}

static void set_cross(FeedbackTest *test, bool pressed)
{
	ChiakiControllerState state;
	chiaki_controller_state_set_idle(&state);
	if(pressed)
		state.buttons = CHIAKI_CONTROLLER_BUTTON_CROSS;
	munit_assert_int(chiaki_feedback_sender_set_controller_state(&test->sender, &state), ==, CHIAKI_ERR_SUCCESS);
}

static MunitResult test_wire_counts(const MunitParameter params[], void *user)
{
	FeedbackTest *test = user;
	ChiakiFeedbackState state = { 0 };
	for(int version = 9; version <= 12; version += 3)
	{
		test->takion.version = version;
		munit_assert_int(chiaki_takion_send_feedback_state(&test->takion, 0x1234, &state), ==, CHIAKI_ERR_SUCCESS);
		FeedbackPacket packet = receive_packet(test, 6);
		munit_assert_uint16(packet.seq_num, ==, 0x1234);
		munit_assert_uint8(packet.buf[3], ==, 0); // one state, encoded as count - 1
	}
	uint8_t events[] = { 0x80, 0x88, 0, 0x80, 0x88, 0xff };
	for(uint8_t count = 1; count <= 2; count++)
	{
		munit_assert_int(chiaki_takion_send_feedback_history(&test->takion, 0x4321, count,
			events, count * 3), ==, CHIAKI_ERR_SUCCESS);
		FeedbackPacket packet = receive_packet(test, 1);
		munit_assert_uint8(packet.buf[3], ==, count - 1);
		munit_assert_size(packet.size, ==, 0xc + count * 3);
	}
	return MUNIT_OK;
}

static MunitResult test_duplicate_tail(const MunitParameter params[], void *user)
{
	FeedbackTest *test = user;
	start_sender(test, 0);
	set_cross(test, true);
	FeedbackPacket first = receive_packet(test, 1);
	for(int i = 0; i < 4; i++)
	{
		FeedbackPacket repeat = receive_packet(test, 1);
		munit_assert_uint16(repeat.seq_num, ==, first.seq_num);
		munit_assert_uint8(repeat.buf[3], ==, first.buf[3]);
		munit_assert_size(repeat.size, ==, first.size);
		munit_assert_memory_equal(first.size - 0xc, repeat.buf + 0xc, first.buf + 0xc);
	}
	return MUNIT_OK;
}

static MunitResult test_first_packet_lost(const MunitParameter params[], void *user)
{
	FeedbackTest *test = user;
	start_sender(test, 0);
	set_cross(test, true);
	(void)receive_packet(test, 1); // deliberately lose the original before the receiver applies it
	FeedbackPacket recovered = receive_packet(test, 1);
	munit_assert_uint16(recovered.seq_num, ==, 0);
	munit_assert_uint8(recovered.buf[3], ==, 0);
	static const uint8_t press[] = { 0x80, 0x88, 0xff };
	munit_assert_size(recovered.size, ==, 0xc + sizeof(press));
	munit_assert_memory_equal(sizeof(press), recovered.buf + 0xc, press);

	set_cross(test, false);
	FeedbackPacket release;
	do { release = receive_packet(test, 1); } while(release.seq_num == recovered.seq_num);
	munit_assert_uint16(release.seq_num, ==, 1); // retransmitting did not consume event numbers
	munit_assert_uint8(release.buf[3], ==, 1);
	static const uint8_t history[] = { 0x80, 0x88, 0, 0x80, 0x88, 0xff };
	munit_assert_size(release.size, ==, 0xc + sizeof(history));
	munit_assert_memory_equal(sizeof(history), release.buf + 0xc, history);
	return MUNIT_OK;
}

static MunitResult test_rapid_press_release(const MunitParameter params[], void *user)
{
	FeedbackTest *test = user;
	start_sender(test, 0);
	set_cross(test, true);
	set_cross(test, false);
	FeedbackPacket press = receive_packet(test, 1);
	FeedbackPacket release;
	do { release = receive_packet(test, 1); } while(release.seq_num == press.seq_num);
	munit_assert_uint16(press.seq_num, ==, 0);
	munit_assert_uint16(release.seq_num, ==, 1);
	munit_assert_uint8(press.buf[3], ==, 0);
	munit_assert_uint8(release.buf[3], ==, 1);
	static const uint8_t history[] = { 0x80, 0x88, 0, 0x80, 0x88, 0xff };
	munit_assert_size(release.size, ==, 0xc + sizeof(history));
	munit_assert_memory_equal(sizeof(history), release.buf + 0xc, history);
	return MUNIT_OK;
}

static MunitResult test_sequence_wrap(const MunitParameter params[], void *user)
{
	FeedbackTest *test = user;
	start_sender(test, UINT16_MAX);
	set_cross(test, true);
	FeedbackPacket press = receive_packet(test, 1);
	FeedbackPacket repeat = receive_packet(test, 1);
	munit_assert_uint16(press.seq_num, ==, UINT16_MAX);
	munit_assert_uint16(repeat.seq_num, ==, UINT16_MAX);
	set_cross(test, false);
	FeedbackPacket release;
	do { release = receive_packet(test, 1); } while(release.seq_num == press.seq_num);
	munit_assert_uint16(release.seq_num, ==, 0);
	munit_assert_uint8(release.buf[3], ==, 1);
	return MUNIT_OK;
}

MunitTest tests_feedback_sender[] = {
	{ "/wire_counts", test_wire_counts, feedback_setup, feedback_teardown, MUNIT_TEST_OPTION_NONE, NULL },
	{ "/duplicate_tail", test_duplicate_tail, feedback_setup, feedback_teardown, MUNIT_TEST_OPTION_NONE, NULL },
	{ "/first_packet_lost", test_first_packet_lost, feedback_setup, feedback_teardown, MUNIT_TEST_OPTION_NONE, NULL },
	{ "/rapid_press_release", test_rapid_press_release, feedback_setup, feedback_teardown, MUNIT_TEST_OPTION_NONE, NULL },
	{ "/sequence_wrap", test_sequence_wrap, feedback_setup, feedback_teardown, MUNIT_TEST_OPTION_NONE, NULL },
	{ NULL, NULL, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL }
};
