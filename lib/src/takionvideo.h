// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

#ifndef CHIAKI_TAKIONVIDEO_H
#define CHIAKI_TAKIONVIDEO_H

#include <chiaki/takion.h>

typedef struct
{
	uint8_t base_type;
	uint8_t *buf;
	size_t buf_size;
	ChiakiTakionAVPacket packet;
} TakionAVPacketEntry;

static inline void takion_video_note_completion(ChiakiTakion *takion, const ChiakiTakionAVPacket *packet)
{
	takion->video_queue_fec_remaining = 0;
	if(!packet->video_frame_complete || !packet->is_video || packet->is_haptics || !packet->data_size
		|| !packet->units_in_frame_fec || packet->units_in_frame_fec >= packet->units_in_frame_total
		|| packet->unit_index >= packet->units_in_frame_total)
		return;
	uint16_t remaining = packet->units_in_frame_total - packet->unit_index - 1;
	if(remaining > packet->units_in_frame_fec)
		return;
	takion->video_queue_fec_frame = packet->frame_index;
	takion->video_queue_fec_end = (ChiakiSeqNum16)(packet->packet_index + 1 + remaining);
	takion->video_queue_fec_remaining = remaining;
}

// Keep the ordinary reorder deadline for missing source packets. Advance
// across absent parity only once the next picture is ready in full, and
// dispatch buffered parity in sequence so it still contributes to statistics.
static inline bool takion_video_skip_unused_fec(ChiakiTakion *takion, ChiakiReorderQueue *queue)
{
	uint16_t remaining = takion->video_queue_fec_remaining;
	if(!remaining || remaining >= queue->count
		|| queue->seq_num_add(queue->begin, remaining) != takion->video_queue_fec_end)
		return false;

	uint64_t seq;
	void *user;
	if(!chiaki_reorder_queue_peek(queue, remaining, &seq, &user))
		return false;
	const ChiakiTakionAVPacket *next = &((TakionAVPacketEntry *)user)->packet;
	if(!next->is_video || next->is_haptics || next->packet_index != seq || next->unit_index != 0 || next->data_size < 2
		|| next->frame_index != (ChiakiSeqNum16)(takion->video_queue_fec_frame + 1)
		|| next->units_in_frame_total <= next->units_in_frame_fec)
		return false;

	uint16_t sources = next->units_in_frame_total - next->units_in_frame_fec;
	if(remaining + sources > queue->count)
		return false;
	for(uint16_t i = 1; i < sources; i++)
	{
		if(!chiaki_reorder_queue_peek(queue, remaining + i, &seq, &user))
			return false;
		const ChiakiTakionAVPacket *source = &((TakionAVPacketEntry *)user)->packet;
		if(!source->is_video || source->is_haptics || source->packet_index != seq || source->unit_index != i
			|| source->frame_index != next->frame_index || source->adaptive_stream_index != next->adaptive_stream_index
			|| source->units_in_frame_total != next->units_in_frame_total
			|| source->units_in_frame_fec != next->units_in_frame_fec || source->data_size < 2)
			return false;
	}

	for(uint16_t gap = 1; gap <= remaining; gap++)
	{
		if(!chiaki_reorder_queue_peek(queue, gap, &seq, &user))
			continue;
		if(gap < remaining)
		{
			const ChiakiTakionAVPacket *tail = &((TakionAVPacketEntry *)user)->packet;
			if(!tail->is_video || tail->is_haptics || tail->packet_index != seq || !tail->data_size
				|| tail->frame_index != takion->video_queue_fec_frame
				|| tail->units_in_frame_total <= tail->units_in_frame_fec
				|| tail->units_in_frame_total - tail->unit_index != remaining - gap
				|| tail->units_in_frame_fec < remaining - gap)
				return false;
		}
		queue->begin = seq;
		queue->count -= gap;
		takion->video_queue_fec_remaining = 0;
		return true;
	}
	return false;
}

#endif // CHIAKI_TAKIONVIDEO_H
