/*
 * Packet pacing, repair transmission and the sender thread.
 */
#include "live_stream_internal.h"

#include "live_audio.h"
#include "live_pacing.h"
#include "live_pair.h"
#include "live_jpeg.h"
#include "live_repair.h"
#include "live_timing.h"
#include "live_wire.h"

#include <errno.h>
#include <string.h>

static void put32(u8 *p, u32 value)
{
	p[0] = (u8)value;
	p[1] = (u8)(value >> 8);
	p[2] = (u8)(value >> 16);
	p[3] = (u8)(value >> 24);
}

typedef struct {
	u64 totalDue;
	LiveVideoPacing video;
	bool firstPacket;
	bool gray_wide;
} PacketPacing;

/* Use stream.settings.spare wire time between fresh packets. A repair shares
 * the strict total clock with stream.audio and never advances the fresh video's
 * slot clock. */
static void repair_charge(u64 *due, u64 begin, u64 returned, u32 wire, int kind)
{
	pacing_charge(due, begin, returned, wire, (enum LivePacketKind)kind);
}

static void repair_report(u32 seq, u32 pts, u32 index, u64 begin, u64 returned)
{
	stream.runtime.packet_report.repair =
	    (LivePacketSample){.seq = seq,
			       .pts = pts,
			       .index = index,
			       .begin = begin,
			       .end = returned};
	stream.runtime.packet_report.flags |= 4;
}

static bool send_repair(u64 *total_due, u64 now, u64 next_fresh_due)
{
	struct live_repair_io io = {
	    .fd = stream.net.fd,
	    .target = &stream.net.target,
	    .session = stream.runtime.session,
	    .rate = stream.settings.rate,
	    .stopping = live_stream_stopped,
	    .capture_paused = live_stream_capture_paused,
	    .charge = repair_charge,
	    .report = repair_report,
	};
	bool sent = live_repair_tx_send(
	    &stream.repair_tx, &stream.repair_history,
	    stream.buffers.send_arena, sizeof stream.buffers.send_arena,
	    stream.settings.fps, total_due, now, next_fresh_due, &io);

	if (sent && stream.repair_tx.last_wire)
		stream.counters.video_wire_bytes += stream.repair_tx.last_wire;
	return sent;
}

static bool send_packet(PacketPacing *pacing, u64 deadline, const char *magic,
			u32 seq, u32 stamp, u32 sc, u32 total, u32 offset,
			const u8 *data, u32 len)
{
	bool usedGap = false;
	for (;;) {
		send_audio(&pacing->totalDue);
		u64 now = svcGetSystemTick();
		poll_frame_feedback(now);
		now = svcGetSystemTick();
		if (live_stream_stopped() || now > deadline) {
			live_timing_finish(live_stream_stopped()
					       ? TIMING_STOPPED
					       : TIMING_DEADLINE);
			return false;
		}
		u64 due = live_video_due(&pacing->video);
		if (!usedGap && stream.repair_tx.credit &&
		    pacing->totalDue < due && now < due &&
		    live_repair_next(&stream.repair_history, now)) {
			if (send_repair(&pacing->totalDue, now, due)) {
				usedGap = true;
				continue;
			}
			if (now < pacing->totalDue)
				due = pacing->totalDue;
		}
		if (due < pacing->totalDue)
			due = pacing->totalDue;
		if (now >= due)
			break;
		u64 wait = due - now;
		/* A sparse video pair must not keep a ready stream.audio batch
		 * waiting. */
		if (stream.settings.audio_enabled &&
		    wait > SYSCLOCK_ARM11 / 500)
			wait = SYSCLOCK_ARM11 / 500;
		pacing_sleep_until(now + wait);
	}
	/*
	 * Top-only tags (R15/R26..R28/R31/R32) carry one extra word: the
	 * lower-panel capture timestamp. The receiver requires it to be zero
	 * when the lower panel is absent, so the payload starts at byte 36.
	 */
	const u32 header =
	    stream.settings.old_model ? LIVE_SPLIT_HEADER : LIVE_MEDIA_HEADER;
#ifdef LIVE_SMALL_MEMORY
	u8 packet[LIVE_GRAY_WIDE_DATAGRAM_BYTES];
#else
	u8 packet[LIVE_CHUNK + LIVE_SPLIT_HEADER];
#endif
	memcpy(packet, magic, 4);
	put32(packet + 4, stream.runtime.session);
	put32(packet + 8, seq);
	put32(packet + 12, stamp);
	put32(packet + 16, sc);
	put32(packet + 20, total);
	put32(packet + 24, offset);
	put32(packet + 28, stream.settings.fps);
	if (header > LIVE_MEDIA_HEADER)
		put32(packet + LIVE_MEDIA_HEADER, 0); /* No lower screen. */
	memcpy(packet + header, data, len);
	u64 begin = svcGetSystemTick();
	int sent = sendto(stream.net.fd, packet, len + header, 0,
			  (struct sockaddr *)&stream.net.target,
			  sizeof stream.net.target);
	u64 returned = svcGetSystemTick();
	u32 us = (u32)((returned - begin) * 1000000 / SYSCLOCK_ARM11);
	live_timing_packet(begin, returned, sent == (int)(len + header));
	/* The capture worker samples this single-writer counter. */
	__atomic_store_n(&stream.counters.send_calls,
			 stream.counters.send_calls + 1, __ATOMIC_RELAXED);
	stream.counters.send_sum_us += us;
	if (us > stream.counters.send_max_us)
		stream.counters.send_max_us = us;
	pacing_charge(&pacing->totalDue, begin, returned, len + header + 28,
		      PACKET_VIDEO);
	live_video_charge(&pacing->video, begin, len + header + 28,
			  SYSCLOCK_ARM11);
	if (sent != (int)(len + header)) {
		stream.runtime.last_errno = errno;
		stream.counters.errors++;
		live_timing_finish(TIMING_SOCKET_ERROR);
		return false;
	}
	if (pacing->firstPacket) {
#ifdef LIVE_SMALL_MEMORY
		if (stream.settings.old_model)
			live_mark_top_sequence(stream.counters.top_started,
					       seq);
#endif
		stream.runtime.packet_report.first =
		    (LivePacketSample){seq, stamp, offset, begin, returned};
		stream.runtime.packet_report.flags |= 1;
		pacing->firstPacket = false;
	}
	stream.counters.video_wire_bytes += len + header + 28;
	return true;
}
struct tx_frame {
	u32 sizes[2];
	u32 seq;
	u32 stamp;
	u32 repeat;
	u64 queued;
	bool send_key;
	LiveRepairFrame *cached;
	u8 *sending[2];
};

static void sender_purge_pending(u64 now)
{
	while (stream.pending.count) {
		const LivePendingPair *head =
		    &stream.pending.slots[stream.pending.head];

		if (head->epoch != stream.settings.config_epoch ||
		    (head->r20 && !live_r20_recent(&stream.r20, now))) {
			live_stream_discard_pending(stream.pending.head,
						    TIMING_RECONFIGURED);
		} else if (live_pending_expired(head, now, SYSCLOCK_ARM11,
						stream.settings.fps)) {
			live_stream_discard_pending(stream.pending.head,
						    TIMING_TOO_OLD);
			stream.counters.expired++;
		} else {
			break;
		}
	}
}

/* Called with the pair stream.runtime.lock held. */
static bool sender_select_key(struct tx_frame *tx, u64 now)
{
	bool selective = stream.runtime.repair_peer_at &&
			 now - stream.runtime.repair_peer_at <
			     (u64)LIVE_PEER_LEASE_SECONDS * SYSCLOCK_ARM11;
	bool send_key =
	    stream.row.candidate &&
	    (selective
		 ? (stream.row.sends == 0 &&
		    stream.row.candidate->seq == tx->seq)
		 : (stream.row.sends < 3 &&
		    (u32)(tx->seq - stream.row.candidate->seq) < 0x80000000u));

	if (send_key &&
	    (svcGetSystemTick() - stream.row.last_key > SYSCLOCK_ARM11 / 4 ||
	     stream.row.candidate->length[0] + stream.row.candidate->length[1] >
		 live_stream_pair_budget(stream.settings.rate,
					 stream.settings.fps,
					 stream.settings.combined_fec,
					 stream.settings.quality_target))) {
		send_key = false;
		stream.row.sends = 3;
	}
	if (send_key) {
		tx->seq = stream.row.candidate->seq;
		tx->stamp = stream.row.candidate->stamp;
		tx->repeat = stream.row.sends++;
		if (tx->repeat)
			stream.row.repeats++;
	}
	return send_key;
}

/* Called with the pair stream.runtime.lock held. */
static void sender_copy_panels(struct tx_frame *tx, const LivePendingPair *pair,
			       bool send_key)
{
	static LiveRepairFrame single_frame;
	u64 reserved, until;

	for (unsigned sc = 0; sc < 2; sc++)
		tx->sizes[sc] = send_key ? stream.row.candidate->length[sc]
					 : pair->length[sc];
	reserved = svcGetSystemTick();
	until = reserved + (u64)SYSCLOCK_ARM11 * LIVE_REPAIR_HISTORY_MS / 1000;
	if (tx->sizes[0] && tx->sizes[1]) {
		tx->cached = live_repair_reserve(
		    &stream.repair_history, sizeof stream.buffers.send_arena,
		    tx->sizes[0], tx->sizes[1], tx->seq, tx->stamp,
		    stream.settings.fps, reserved, until);
	} else {
		/* A single-screen stream has no second panel, so it cannot
		 * share the two-panel repair arena; send it directly. */
		single_frame = (LiveRepairFrame){0};
		single_frame.top = tx->sizes[0];
		single_frame.bottom = tx->sizes[1];
		tx->cached = &single_frame;
	}
	if (tx->cached) {
		tx->sending[0] =
		    stream.buffers.send_arena +
		    (tx->sizes[0] && tx->sizes[1] ? tx->cached->offset : 0);
		tx->sending[1] = tx->sending[0] + tx->sizes[0];
	}
	for (unsigned sc = 0; tx->cached && sc < 2; sc++) {
		const u8 *panel = stream.buffers.pending_bytes + pair->offset +
				  (sc ? pair->length[0] : 0);

		memcpy(tx->sending[sc],
		       send_key ? row_anchor_panel(stream.row.candidate, sc)
				: panel,
		       tx->sizes[sc]);
	}
}

static bool sender_prepare(struct tx_frame *tx)
{
	bool ready;
	u64 now;

	memset(tx, 0, sizeof(*tx));
	LightLock_Lock(&stream.runtime.lock);
	now = svcGetSystemTick();
	sender_purge_pending(now);
	ready = stream.pending.count != 0;
	if (ready) {
		unsigned slot = stream.pending.head;
		const LivePendingPair *pair = &stream.pending.slots[slot];
		bool send_key;

		tx->seq = pair->seq;
		tx->stamp = pair->stamp;
		tx->queued = pair->queued;
		send_key = sender_select_key(tx, now);
		if (tx->seq == pair->seq) {
			live_timing_claim(slot);
		} else {
			live_timing_drop_pending(slot, TIMING_REPLACED);
			stream.counters.replaced++;
		}
		sender_copy_panels(tx, pair, send_key);
		live_pending_remove(&stream.pending, slot);
	}
	LightLock_Unlock(&stream.runtime.lock);
	return ready;
}

/*
 * Old 3DS top-only frame: one complete single-component JPEG per sequence.
 * Alternate data fragments between two XOR stripes. The receiver negotiates
 * 1336-byte fragments after the first ordinary R28 frames arrive.
 */
static bool send_top_frame(struct tx_frame *tx, PacketPacing *pacing,
			   u64 deadline, unsigned count, u8 *scratch)
{
	const u32 bytes = tx->sizes[0];
	if (!count || bytes < 4 || bytes > LIVE_GRAY_JPEG_MAX_BYTES)
		return false;
	const u8 *top = tx->sending[0];
	if (top[0] != 0xff || top[1] != 0xd8)
		return false;
	const unsigned chunk =
	    pacing->gray_wide ? LIVE_GRAY_WIDE_CHUNK : LIVE_CHUNK;
	const char *data_tag =
	    pacing->gray_wide ? LIVE_TAG_GRAY_WIDE_DATA : LIVE_TAG_GRAY_DATA;
	const char *parity_tag = pacing->gray_wide ? LIVE_TAG_GRAY_WIDE_PARITY
						   : LIVE_TAG_GRAY_PARITY;
	for (u32 i = 0; i < count; ++i) {
		u32 offset = i * chunk;
		u32 left = bytes - offset;
		if (!send_packet(pacing, deadline, data_tag, tx->seq, tx->stamp,
				 bytes, 0, i, top + offset,
				 left < chunk ? left : chunk))
			return false;
	}
	const unsigned active = live_parity_packets(count, LIVE_PARITY);
	unsigned stripe = count % active;
	for (unsigned i = 0; i < active; ++i) {
		const u8 *parity = live_top_parity(top, bytes, stripe,
						   LIVE_PARITY, chunk, scratch);
		if (!send_packet(pacing, deadline, parity_tag, tx->seq,
				 tx->stamp, bytes, 0, stripe, parity, chunk))
			return false;
		if (++stripe == active)
			stripe = 0;
	}
	return true;
}

static void sender_send_frame(struct tx_frame *tx, PacketPacing *pacing,
			      bool *sent_frame, u32 *last_sent_seq)
{
	u32 *sizes = tx->sizes;
	u32 seq = tx->seq, stamp = tx->stamp, repeat = tx->repeat;
	u64 queued = tx->queued;
	LiveRepairFrame *cached = tx->cached;
	u8 **sending = tx->sending;
	if (!cached) {
		stream.counters.expired++;
		live_timing_finish(TIMING_TOO_OLD);
		return;
	}
	u32 screenChunks[2] = {live_data_packets(sizes[0]),
			       live_data_packets(sizes[1])};
	const bool split = stream.settings.old_model;
#ifdef LIVE_SMALL_MEMORY
	pacing->gray_wide =
	    split && stream.gray_wide_ack &&
	    live_gray_wide_fits_mtu(
		__atomic_load_n(&stream.net.local_mtu, __ATOMIC_RELAXED)) &&
	    svcGetSystemTick() - stream.gray_wide_ack <
		(u64)LIVE_GRAY_WIDE_LEASE_SECONDS * SYSCLOCK_ARM11;
#endif
	const bool shared =
	    split || (stream.settings.combined_fec && sizes[0] && sizes[1]);
	u32 dataCount = shared ? live_data_packets(sizes[0] + sizes[1])
			       : screenChunks[0] + screenChunks[1];
	if (pacing->gray_wide)
		dataCount = live_gray_wide_packets(sizes[0]);
	const unsigned stripes_to_send =
	    split ? live_parity_packets(dataCount, LIVE_PARITY)
		  : LIVE_PAIR_PARITY;
	u32 wire =
	    shared ? live_combined_wire(sizes[0] + sizes[1])
		   : live_screen_wire(sizes[0]) + live_screen_wire(sizes[1]);
	if (split) {
		u32 chunk =
		    pacing->gray_wide ? LIVE_GRAY_WIDE_CHUNK : LIVE_CHUNK;
		wire = sizes[0] + stripes_to_send * chunk +
		       (dataCount + stripes_to_send) * (LIVE_SPLIT_HEADER + 28);
	}
	stream.repair_tx.credit =
	    shared && !split
		? live_repair_allowance(
		      live_av_video_rate(stream.settings.rate,
					 stream.settings.audio_enabled),
		      stream.settings.fps, wire)
		: 0;
	/* Pace parity with data across the frame period, including shorter
	 * JPEGs that would otherwise reach the link in a short burst. */
	u32 paced_packets = split ? dataCount + stripes_to_send : dataCount;
	live_video_slot(&pacing->video, queued, wire, paced_packets,
			stream.settings.fps,
			live_av_video_rate(stream.settings.rate,
					   stream.settings.audio_enabled));
	if (split) {
		pacing->video.rate = stream.settings.rate;
		pacing->video.peak = stream.settings.rate;
	}
#ifdef LIVE_FRAME_TIMING
	u32 parityCount =
	    shared ? live_parity_packets(dataCount, stripes_to_send)
		   : live_parity_packets(screenChunks[0], LIVE_PARITY) +
			 live_parity_packets(screenChunks[1], LIVE_PARITY);
	live_timing_plan(dataCount, dataCount + parityCount);
#endif
	u64 begin = svcGetSystemTick(),
	    deadline = live_video_deadline(
		begin, SYSCLOCK_ARM11, wire,
		live_av_video_rate(stream.settings.rate,
				   stream.settings.audio_enabled),
		stream.settings.quality_target != 0);
	if (begin - queued > SYSCLOCK_ARM11 / stream.settings.fps * 2) {
		stream.counters.expired++;
		live_timing_finish(TIMING_TOO_OLD);
		return;
	}
	pacing->firstPacket = true;
	u8 parity[LIVE_PAIR_PARITY][LIVE_CHUNK];
	bool ok = true;
	if (!split)
		memset(parity, 0, sizeof parity);
	if (split) {
		ok = send_top_frame(tx, pacing, deadline, dataCount,
				    (u8 *)parity);
	} else if (shared) {
		u8 fragment[LIVE_CHUNK];
		u32 count = dataCount;
		/* Shift repeated keys by a third so the same
		 * short Wi-Fi fade need not erase the same
		 * offsets on each pass. */
		u32 index = repeat * count / 3;
		for (u32 step = 0; ok && step < count; step++) {
			u32 len =
			    live_pair_fragment(fragment, sending[0], sizes[0],
					       sending[1], sizes[1], index);
			u8 *stripe = parity[index % LIVE_PAIR_PARITY];
			for (u32 j = 0; j < len; j++)
				stripe[j] ^= fragment[j];
			ok = send_packet(pacing, deadline, LIVE_TAG_PAIR_DATA,
					 seq, stamp, sizes[0], sizes[1], index,
					 fragment, len);
			if (++index == count)
				index = 0;
		}
		for (unsigned order = 0; order < stripes_to_send && ok;
		     order++) {
			unsigned stripe = (count + order) % LIVE_PAIR_PARITY;
			if (stripe >= count)
				continue;
			ok = send_packet(pacing, deadline, LIVE_TAG_PAIR_PARITY,
					 seq, stamp, sizes[0], sizes[1], stripe,
					 parity[stripe], LIVE_CHUNK);
		}
	} else {
		for (u32 off = 0; ok && (off < sizes[0] || off < sizes[1]);
		     off += LIVE_CHUNK)
			for (unsigned sc = 0; sc < 2 && ok; sc++) {
				if (off >= sizes[sc])
					continue;
				u32 len = sizes[sc] - off > LIVE_CHUNK
					      ? LIVE_CHUNK
					      : sizes[sc] - off;
				u8 *stripe =
				    parity[sc * LIVE_PARITY +
					   off / LIVE_CHUNK % LIVE_PARITY];
				for (u32 j = 0; j < len; j++)
					stripe[j] ^= sending[sc][off + j];
				ok = send_packet(pacing, deadline,
						 LIVE_TAG_SINGLE_DATA, seq,
						 stamp, sc, sizes[sc], off,
						 sending[sc] + off, len);
			}
		for (unsigned stripe = 0; stripe < LIVE_PARITY && ok; stripe++)
			for (unsigned sc = 0; sc < 2 && ok; sc++) {
				if (stripe >= screenChunks[sc])
					continue;
				ok = send_packet(
				    pacing, deadline, LIVE_TAG_SINGLE_PARITY,
				    seq, stamp, sc, sizes[sc], stripe,
				    parity[sc * LIVE_PARITY + stripe],
				    LIVE_CHUNK);
			}
	}
	stream.runtime.send_active_ticks += svcGetSystemTick() - begin;
	cached->complete = ok && shared && !split;
	if (ok) {
#ifdef LIVE_SMALL_MEMORY
		if (split)
			live_mark_top_sequence(stream.counters.top_completed,
					       seq);
#endif
		if (!*sent_frame || *last_sent_seq != seq) {
			if (sizes[0])
				stream.counters.frames[0]++;
			if (sizes[1])
				stream.counters.frames[1]++;
		}
		*sent_frame = true;
		*last_sent_seq = seq;
		live_timing_finish(TIMING_SENT);
	} else
		stream.counters.expired++;
}

void sender(void *unused)
{
	(void)unused;
	PacketPacing pacing = {.totalDue = svcGetSystemTick()};
	bool sentFrame = false;
	u32 lastSentSeq = 0;
	while (!live_stream_stopped()) {
#ifdef LIVE_SMALL_MEMORY
		/* Include empty-queue control polls on the capture worker's
		 * core. */
		u32 turn = __atomic_load_n(&stream.counters.sender_turns,
					   __ATOMIC_RELAXED);
		__atomic_store_n(&stream.counters.sender_turns, turn + 1,
				 __ATOMIC_RELAXED);
#endif
		control(&pacing.totalDue);
		if (!stream.net.media_ready || live_stream_capture_paused()) {
			svcSleepThread(10000000);
			continue;
		}
		send_audio(&pacing.totalDue);
		struct tx_frame tx;

		if (!sender_prepare(&tx)) {
			/* A one-shot signal survives publication between the
			 * empty queue check and this wait. Poll peer controls
			 * every 10 ms. */
			if (stream.settings.old_model)
				LightEvent_WaitTimeout(
				    &stream.runtime.sender_wake, 10000000);
			else if (!send_repair(&pacing.totalDue,
					      svcGetSystemTick(), 0))
				svcSleepThread(500000);
			continue;
		}
		sender_send_frame(&tx, &pacing, &sentFrame, &lastSentSeq);
	}
	/* Only this worker owns the active network endpoint. Report the end
	 * before it exits, while the original nonblocking socket is still open.
	 * A duplicate costs 40 IPv4 bytes and is safe for the receiver. */
	if (stream.net.media_ready && stream.net.fd >= 0) {
		u8 end[12] = {'R', '3', '3', 'E'};
		put32(end + 4, stream.runtime.session);
		put32(end + 8, 1);
		for (unsigned i = 0; i < 2; ++i)
			sendto(stream.net.fd, end, sizeof end, 0,
			       (struct sockaddr *)&stream.net.target,
			       sizeof stream.net.target);
	}
}
