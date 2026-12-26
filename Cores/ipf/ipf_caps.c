/* SPDX-License-Identifier: BSD-3-Clause
 *
 * IPF floppy image reader for PUAE that needs no SPS capsimg library.
 *
 * The decoder (everything above "CAPS-style API") is a C port of MAME's src/lib/formats/ipf_dsk.cpp, whose header
 * reads:
 *     license:BSD-3-Clause
 *     copyright-holders:Olivier Galibert
 * The API at the bottom gives PUAE's caps.c the functions it calls. Nothing here comes from the SPS library.
 *
 * Copyright (c) Olivier Galibert
 * C port and track conversion for Starkade, 2026.
 *
 * Redistribution and use in source and binary forms, with or without modification, are permitted provided that the
 * following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice, this list of conditions and the
 *    following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright notice, this list of conditions and the
 *    following disclaimer in the documentation and/or other materials provided with the distribution.
 * 3. Neither the name of the copyright holder nor the names of its contributors may be used to endorse or promote
 *    products derived from this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES,
 * INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
 * DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
 * SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
 * SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
 * WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE
 * USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "capsimage.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* One track cell: a kind in the top bits, its length in nanoseconds below. */
#define MG_MASK   0xf0000000u
#define TIME_MASK 0x0fffffffu
#define MG_N      0x10000000u   /* weak: reads differently on every revolution */
#define MG_0      0x40000000u
#define MG_1      0x50000000u   /* flux transition */

#define MAX_TRACKS  1001
#define MAX_CELLS   256000      /* 32000 bytes, the smallest track buffer among PUAE's callers (zfile.c) */
#define NOISE_CELLS 100000      /* a 200 ms revolution of 2 us cells */

struct track_info {
	uint32_t cylinder, head, type;
	uint32_t size_cells, index_cells, block_count;
	bool info_set;
	const uint8_t *data;
	uint32_t data_size;
};

struct ipf_image {
	uint8_t *file;
	struct track_info tinfos[MAX_TRACKS];
	uint32_t release, revision, encoder_type;
	uint32_t min_cylinder, max_cylinder, min_head, max_head;
	uint32_t credit_day, credit_time, platform[4];
	/* The last locked track. */
	uint32_t cells[MAX_CELLS + 8];
	uint8_t trackbuf[MAX_CELLS / 8 + 1];
	CapsULong timebuf[MAX_CELLS / 8 + 1];
};

static uint32_t get_u32be(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
}

static uint32_t rb(const uint8_t **p, int count)
{
	uint32_t v = 0;
	for (int i = 0; i < count; i++)
		v = (v << 8) | *(*p)++;
	return v;
}

static uint32_t crc32r(const uint8_t *data, uint32_t size)
{
	uint32_t crc = 0xffffffff;
	for (uint32_t i = 0; i != size; i++) {
		crc ^= data[i];
		for (int j = 0; j < 8; j++)
			crc = crc & 1 ? (crc >> 1) ^ 0xedb88320 : crc >> 1;
	}
	return ~crc;
}

static bool parse_info(struct ipf_image *im, const uint8_t *info)
{
	if (get_u32be(info + 12) != 1)
		return false;
	im->encoder_type = get_u32be(info + 16); /* 1 for CAPS, 2 for SPS */
	if (im->encoder_type != 1 && im->encoder_type != 2)
		return false;
	if (get_u32be(info + 20) != 1)
		return false; /* only encoder revision 1 is defined */
	im->release = get_u32be(info + 24);
	im->revision = get_u32be(info + 28);
	im->min_cylinder = get_u32be(info + 36);
	im->max_cylinder = get_u32be(info + 40);
	im->min_head = get_u32be(info + 44);
	im->max_head = get_u32be(info + 48);
	im->credit_day = get_u32be(info + 52);  /* year*1e4 + month*1e2 + day */
	im->credit_time = get_u32be(info + 56); /* hour*1e7 + min*1e5 + sec*1e3 + msec */
	for (int i = 0; i < 4; i++)
		im->platform[i] = get_u32be(info + 60 + 4 * i);
	return true;
}

static struct track_info *get_index(struct ipf_image *im, uint32_t idx)
{
	return idx < MAX_TRACKS ? &im->tinfos[idx] : NULL;
}

static bool parse_imge(struct ipf_image *im, const uint8_t *imge)
{
	struct track_info *t = get_index(im, get_u32be(imge + 64));
	if (!t)
		return false;

	t->info_set = true;
	t->cylinder = get_u32be(imge + 12);
	if (t->cylinder < im->min_cylinder || t->cylinder > im->max_cylinder)
		return false;
	t->head = get_u32be(imge + 16);
	if (t->head < im->min_head || t->head > im->max_head)
		return false;
	t->type = get_u32be(imge + 20);
	if (get_u32be(imge + 24) != 1) /* signal type: 2 us cells, no other value is valid */
		return false;
	t->index_cells = get_u32be(imge + 36);
	t->size_cells = get_u32be(imge + 48);
	t->block_count = get_u32be(imge + 52);
	if (get_u32be(imge + 56) != 0) /* encoder process, always 0 */
		return false;
	return true;
}

static bool parse_data(struct ipf_image *im, const uint8_t *data, uint32_t *pos, uint32_t max_extra_size)
{
	struct track_info *t = get_index(im, get_u32be(data + 24));
	if (!t)
		return false;

	t->data = data + 28;
	t->data_size = get_u32be(data + 12);
	if (t->data_size > max_extra_size)
		return false;
	if (crc32r(t->data, t->data_size) != get_u32be(data + 20))
		return false;
	*pos += t->data_size;
	return true;
}

static bool scan_all_tags(struct ipf_image *im, uint8_t *data, uint32_t size)
{
	uint32_t pos = 0;
	while (pos != size) {
		if (size - pos < 12)
			return false;
		uint8_t *tag = &data[pos];
		uint32_t tsize = get_u32be(tag + 4);
		if (tsize < 12 || size - pos < tsize)
			return false;
		uint32_t crc = get_u32be(tag + 8);
		tag[8] = tag[9] = tag[10] = tag[11] = 0;
		if (crc32r(tag, tsize) != crc)
			return false;
		pos += tsize;

		switch (get_u32be(tag)) {
		case 0x43415053: /* CAPS */
			if (tsize != 12)
				return false;
			break;
		case 0x494e464f: /* INFO */
			if (tsize != 96 || !parse_info(im, tag))
				return false;
			break;
		case 0x494d4745: /* IMGE */
			if (tsize != 80 || !parse_imge(im, tag))
				return false;
			break;
		case 0x44415441: /* DATA */
			if (tsize != 28 || !parse_data(im, tag, &pos, size - pos))
				return false;
			break;
		default: /* TRCK, CTEX, CTEI...: nothing needed for decoding */
			break;
		}
	}
	return true;
}

static void rotate(uint32_t *track, uint32_t offset, uint32_t size)
{
	uint32_t done = 0;
	for (uint32_t bpos = 0; done < size; bpos++) {
		uint32_t pos = bpos;
		uint32_t hold = track[pos];
		for (;;) {
			uint32_t npos = pos + offset;
			if (npos >= size)
				npos -= size;
			if (npos == bpos)
				break;
			track[pos] = track[npos];
			pos = npos;
			done++;
		}
		track[pos] = hold;
		done++;
	}
}

static void timing_set(uint32_t *track, uint32_t start, uint32_t end, uint32_t time)
{
	for (uint32_t i = start; i < end; i++)
		track[i] = (track[i] & MG_MASK) | time;
}

/* The track types are fixed density layouts (Copylock and friends); the file stores no timing of its own. */
static bool generate_timings(const struct track_info *t, uint32_t size_cells, uint32_t *track, const uint32_t *data_pos, const uint32_t *gap_pos)
{
	uint32_t n = t->block_count;
	timing_set(track, 0, size_cells, 2000);

	switch (t->type) {
	case 2:
		break;

	case 3:
		if (n >= 5)
			timing_set(track, gap_pos[3], gap_pos[4], 1890);
		if (n >= 6)
			timing_set(track, gap_pos[4], gap_pos[5], 1990);
		if (n >= 7)
			timing_set(track, gap_pos[5], gap_pos[6], 2090);
		break;

	case 4:
		timing_set(track, gap_pos[n - 1], size_cells, 1890);
		timing_set(track, data_pos[0], gap_pos[0], 1890);
		if (n >= 2)
			timing_set(track, gap_pos[0], gap_pos[1], 1990);
		if (n >= 3)
			timing_set(track, gap_pos[1], gap_pos[2], 2090);
		break;

	case 5:
		if (n >= 6)
			timing_set(track, data_pos[5], gap_pos[5], 2100);
		break;

	case 6:
		if (n >= 2)
			timing_set(track, data_pos[1], gap_pos[1], 2200);
		if (n >= 3)
			timing_set(track, data_pos[2], gap_pos[2], 1800);
		break;

	case 7:
		if (n >= 2)
			timing_set(track, data_pos[1], gap_pos[1], 2100);
		break;

	case 8:
		if (n >= 2)
			timing_set(track, data_pos[1], gap_pos[1], 2200);
		if (n >= 3)
			timing_set(track, data_pos[2], gap_pos[2], 2100);
		if (n >= 5)
			timing_set(track, data_pos[4], gap_pos[4], 1900);
		if (n >= 6)
			timing_set(track, data_pos[5], gap_pos[5], 1800);
		if (n >= 7)
			timing_set(track, data_pos[6], gap_pos[6], 1700);
		break;

	case 9: {
		/* Speed key, reused from block 0's gap pattern/value field */
		uint32_t mask = get_u32be(t->data + 24);
		for (uint32_t i = 1; i < n; i++)
			timing_set(track, data_pos[i], gap_pos[i], i <= 32 && (mask & (1u << (i - 1))) ? 1900 : 2100);
		break;
	}

	default:
		return false;
	}
	return true;
}

static void track_write_raw(uint32_t **tpos, const uint8_t *data, uint32_t cells, bool *context)
{
	uint32_t *p = *tpos;
	for (uint32_t i = 0; i != cells; i++)
		*p++ = data[i >> 3] & (0x80 >> (i & 7)) ? MG_1 : MG_0;
	if (cells)
		*context = p[-1] == MG_1;
	*tpos = p;
}

/* start_offset is negative for a backward gap pattern, which is laid out to end on the gap's last cell. */
static void track_write_mfm(uint32_t **tpos, const uint8_t *data, int64_t start_offset, uint32_t patlen, uint32_t cells, bool *context)
{
	uint32_t *p = *tpos;
	int64_t len = (int64_t)patlen * 2;
	uint32_t pos = (uint32_t)((start_offset % len + len) % len);
	for (uint32_t i = 0; i != cells; i++) {
		bool bit = data[pos >> 4] & (0x80 >> ((pos >> 1) & 7));
		if (pos & 1) {
			*p++ = bit ? MG_1 : MG_0;
			*context = bit;
		} else
			*p++ = *context || bit ? MG_0 : MG_1;
		if (++pos == len)
			pos = 0;
	}
	*tpos = p;
}

static bool generate_block_data(const uint8_t *data, const uint8_t *dlimit, uint32_t *tpos, uint32_t *tlimit, bool dmb, bool raw, bool *context)
{
	for (;;) {
		if (data >= dlimit)
			return false;
		uint8_t val = *data++;
		if ((val >> 5) > dlimit - data)
			return false;
		uint32_t param = rb(&data, val >> 5);
		uint64_t tleft = tlimit - tpos;
		uint64_t bitcount = dmb ? (uint64_t)param : (uint64_t)param * 8;
		uint64_t bytecount = (bitcount + 7) / 8;
		switch (val & 0x1f) {
		case 0: /* End of description */
			return !tleft;

		case 1: /* Sync mark, unencoded cells */
			if (raw || bitcount > tleft || bytecount > (uint64_t)(dlimit - data))
				return false;
			track_write_raw(&tpos, data, (uint32_t)bitcount, context);
			data += bytecount;
			break;

		case 2: /* MFM-decoded data bytes */
		case 3: /* MFM-decoded gap bytes */
			if (raw || 2 * bitcount > tleft || bytecount > (uint64_t)(dlimit - data))
				return false;
			if (bitcount)
				track_write_mfm(&tpos, data, 0, (uint32_t)bitcount, (uint32_t)(2 * bitcount), context);
			data += bytecount;
			break;

		case 4: /* Raw cell bits, size in bytes regardless of the data size mode */
			if (!raw)
				return false;
			bitcount = (uint64_t)param * 8;
			bytecount = param;
			if (bitcount > tleft || bytecount > (uint64_t)(dlimit - data))
				return false;
			track_write_raw(&tpos, data, (uint32_t)bitcount, context);
			data += bytecount;
			break;

		case 5: /* Weak bytes */
			if (raw || 2 * bitcount > tleft)
				return false;
			for (uint64_t i = 0; i != 2 * bitcount; i++)
				*tpos++ = MG_N;
			*context = false;
			break;

		default:
			return false;
		}
	}
}

static void generate_block_gap_0(uint32_t gap_cells, uint8_t pattern, uint32_t *spos, uint32_t ipos, uint32_t *tpos, bool *context)
{
	*spos = ipos >= 16 && ipos <= gap_cells && gap_cells - ipos >= 16 ? ipos : gap_cells >> 1;
	track_write_mfm(&tpos, &pattern, 0, 8, *spos, context);
	uint32_t delta = 0;
	if (gap_cells & 1) {
		*tpos++ = MG_0;
		delta++;
	}
	track_write_mfm(&tpos, &pattern, (int64_t)*spos + delta - gap_cells, 8, gap_cells - *spos - delta, context);
}

static bool gap_description_to_reserved_size(const uint8_t **pdata, const uint8_t *dlimit, uint32_t *res_size)
{
	const uint8_t *data = *pdata;
	*res_size = 0;
	for (;;) {
		if (data >= dlimit)
			return false;
		uint8_t val = *data++;
		if ((val >> 5) > dlimit - data)
			return false;
		uint32_t param = rb(&data, val >> 5);
		switch (val & 0x1f) {
		case 0:
			*pdata = data;
			return true;
		case 1:
			*res_size += param * 2;
			break;
		case 2:
			if ((param + 7) / 8 > (uint64_t)(dlimit - data))
				return false;
			data += (param + 7) / 8;
			break;
		default:
			return false;
		}
	}
}

static bool generate_gap_from_description(const uint8_t **pdata, const uint8_t *dlimit, uint32_t *tpos, uint32_t size, bool pre, bool *context)
{
	const uint8_t *data = *pdata, *data1 = data;
	uint32_t res_size;
	if (!gap_description_to_reserved_size(&data1, dlimit, &res_size))
		return false;
	if (res_size > size)
		return false;

	uint8_t pattern[16];
	memset(pattern, 0, sizeof(pattern));
	uint32_t pattern_size = 0;

	uint32_t pos = 0, block_size = 0;
	for (;;) {
		uint8_t val = *data++;
		uint32_t param = rb(&data, val >> 5);
		switch (val & 0x1f) {
		case 0:
			*pdata = data;
			return size == pos;

		case 1:
			if (block_size)
				return false;
			block_size = param * 2;
			pattern_size = 0;
			break;

		case 2:
			pattern_size = param;
			if (!pattern_size || pattern_size > sizeof(pattern) * 8)
				return false;

			memcpy(pattern, data, (pattern_size + 7) / 8);
			data += (pattern_size + 7) / 8;
			if (pre) {
				/* The last data sample of a forward gap stream is the loop point */
				if (data < dlimit && !(*data & 0x1f))
					block_size = size - pos;
				else if (!block_size)
					block_size = pattern_size;
				if (block_size > size - pos)
					return false;
				track_write_mfm(&tpos, pattern, 0, pattern_size, block_size, context);
			} else {
				if (pos == 0 && block_size && res_size != size)
					block_size = size - (res_size - block_size);
				if (!block_size)
					block_size = size - res_size;
				if (block_size > size - pos)
					return false;
				track_write_mfm(&tpos, pattern, -(int64_t)block_size, pattern_size, block_size, context);
			}
			pos += block_size;
			block_size = 0;
			break;
		}
	}
}

/* Whether the index falls far enough inside a gap for the write splice to sit on it. */
static bool index_in_gap(uint32_t ipos, uint32_t gap_cells)
{
	return ipos >= 16 && gap_cells > 16 && ipos < gap_cells - 16;
}

static bool generate_block_gap_3(uint32_t gap_cells, uint32_t *spos, uint32_t ipos, const uint8_t *data, const uint8_t *dlimit, uint32_t *tpos, bool *context)
{
	uint32_t presize, postsize;
	const uint8_t *data1 = data;
	if (!gap_description_to_reserved_size(&data1, dlimit, &presize))
		return false;
	if (!gap_description_to_reserved_size(&data1, dlimit, &postsize))
		return false;

	uint32_t delta = gap_cells & 1;
	uint32_t usable = gap_cells - delta;

	if ((uint64_t)presize + postsize > usable) {
		/* Trim both gap streams evenly */
		uint32_t rem = presize + postsize - usable;
		uint32_t rem0 = rem >> 1, rem1 = rem - rem0;
		if (presize < rem0) {
			rem1 += rem0 - presize;
			rem0 = presize;
		}
		if (postsize < rem1) {
			rem0 += rem1 - postsize;
			rem1 = postsize;
		}
		presize -= rem0;
		postsize -= rem1;
	}

	if (index_in_gap(ipos, gap_cells)) {
		/* Keep the index splice within the region the descriptions can fill */
		*spos = ipos;
		if (*spos < presize)
			*spos = presize;
		if (*spos > usable - postsize)
			*spos = usable - postsize;
	} else
		*spos = presize + (usable - presize - postsize) / 2;

	if (!generate_gap_from_description(&data, dlimit, tpos, *spos, true, context))
		return false;
	if (delta)
		tpos[*spos] = MG_0;

	return generate_gap_from_description(&data, dlimit, tpos + *spos + delta, gap_cells - *spos - delta, false, context);
}

static bool generate_block_gap(uint32_t gap_type, uint32_t gap_cells, uint8_t pattern, uint32_t *spos, uint32_t ipos, const uint8_t *data, const uint8_t *dlimit, uint32_t *tpos, bool *context)
{
	switch (gap_type) {
	case 0:
		generate_block_gap_0(gap_cells, pattern, spos, ipos, tpos, context);
		return true;
	case 1:
		*spos = index_in_gap(ipos, gap_cells) ? ipos : 0;
		return generate_gap_from_description(&data, dlimit, tpos, gap_cells, true, context);
	case 2:
		*spos = index_in_gap(ipos, gap_cells) ? ipos : gap_cells;
		return generate_gap_from_description(&data, dlimit, tpos, gap_cells, false, context);
	default:
		return generate_block_gap_3(gap_cells, spos, ipos, data, dlimit, tpos, context);
	}
}

/* Block descriptor, 32 bytes:
 * +0  data cells, +4 gap cells (a gap under 8 cells is dropped)
 * +8  gap description offset (gap types 1-3)
 * +16 block encoder: 1 = MFM, 2 = raw cells
 * +20 flags: bits 0-1 = gap type, bit 2 = data sizes in bits instead of bytes (SPS encoder only)
 * +24 type 0 gap pattern (8 bits) / speed mask on block 0 of a type 9 track
 * +28 data description offset */
static bool generate_block(const struct ipf_image *im, const struct track_info *t, uint32_t idx, uint32_t ipos, uint32_t *track, uint32_t *pos, uint32_t *dpos, uint32_t *gpos, uint32_t *spos, bool *context)
{
	const uint8_t *data = t->data;
	const uint8_t *data_end = t->data + t->data_size;
	const uint8_t *thead = data + 32 * idx;
	uint32_t data_cells = get_u32be(thead);
	uint32_t gap_cells = get_u32be(thead + 4);
	if (gap_cells < 8)
		gap_cells = 0;

	uint32_t encoder = get_u32be(thead + 16);
	if (encoder != 1 && encoder != 2)
		return false;

	uint32_t flags = im->encoder_type == 1 ? 0 : get_u32be(thead + 20);
	uint32_t gap_type = flags & 3;
	uint32_t data_off = get_u32be(thead + 28);
	uint32_t gap_off = gap_type ? get_u32be(thead + 8) : 0;

	/* The caller sized the track from these same descriptors, so both regions fit. */
	*dpos = *pos;
	*gpos = *dpos + data_cells;
	*pos = *gpos + gap_cells;
	if (data_off > t->data_size || gap_off > t->data_size)
		return false;
	if (!generate_block_data(data + data_off, data_end, track + *dpos, track + *gpos, (flags & 4) != 0, encoder == 2, context))
		return false;
	if (!generate_block_gap(gap_type, gap_cells, get_u32be(thead + 24), spos, ipos > *gpos ? ipos - *gpos : 0, data + gap_off, data_end, track + *gpos, context))
		return false;
	*spos += *gpos;
	return true;
}

/* Decodes one track into cells, index first. *splice is the cell where the track was closed when it was written. */
static bool generate_track(const struct ipf_image *im, const struct track_info *t, uint32_t *track, uint32_t *size, uint32_t *splice)
{
	uint32_t n = t->block_count;
	if (!t->data || !n || n > t->data_size / 32)
		return false;

	/* Too small gaps are dropped, which changes the total track size, so the header's size is not used. */
	uint64_t total = 0;
	for (uint32_t i = 0; i != n; i++) {
		uint32_t gap_cells = get_u32be(t->data + 32 * i + 4);
		total += (uint64_t)get_u32be(t->data + 32 * i) + (gap_cells < 8 ? 0 : gap_cells);
	}
	if (!total || total > MAX_CELLS || t->index_cells >= total)
		return false;
	uint32_t size_cells = (uint32_t)total;

	uint32_t *data_pos = malloc((2 * (size_t)n + 1) * sizeof(uint32_t));
	if (!data_pos)
		return false;
	uint32_t *gap_pos = data_pos + n + 1;

	bool context = false, ok = true;
	uint32_t pos = 0, spos = 0;
	for (uint32_t i = 0; ok && i != n; i++)
		ok = generate_block(im, t, i, i == n - 1 ? size_cells - t->index_cells : 0xffffffff, track, &pos, &data_pos[i], &gap_pos[i], &spos, &context);
	data_pos[n] = pos;
	ok = ok && generate_timings(t, size_cells, track, data_pos, gap_pos);
	free(data_pos);
	if (!ok)
		return false;

	if (t->index_cells)
		rotate(track, size_cells - t->index_cells, size_cells);
	*size = size_cells;
	*splice = (spos + t->index_cells) % size_cells;
	return true;
}

/* ---- CAPS-style API: the functions PUAE's caps.c calls ---- */

#define MAX_IMAGES 8
static struct {
	bool used;
	struct ipf_image *im;
} slots[MAX_IMAGES];

static bool valid(CapsLong id)
{
	return id >= 0 && id < MAX_IMAGES && slots[id].used;
}

/* Own generator, so weak bits do not disturb the emulator's random sequence. */
static uint32_t rnd(void)
{
	static uint32_t s = 0x2545f491;
	s ^= s << 13;
	s ^= s >> 17;
	s ^= s << 5;
	return s;
}

CapsLong CAPSInit(void)
{
	return imgeOk;
}

CapsLong CAPSExit(void)
{
	for (CapsLong id = 0; id < MAX_IMAGES; id++)
		CAPSRemImage(id);
	return imgeOk;
}

CapsLong CAPSAddImage(void)
{
	for (CapsLong id = 0; id < MAX_IMAGES; id++)
		if (!slots[id].used) {
			slots[id].used = true;
			return id;
		}
	return -1;
}

CapsLong CAPSRemImage(CapsLong id)
{
	if (!valid(id))
		return -1;
	CAPSUnlockImage(id);
	slots[id].used = false;
	return id;
}

CapsLong CAPSUnlockImage(CapsLong id)
{
	if (!valid(id) || !slots[id].im)
		return imgeOutOfRange;
	free(slots[id].im->file);
	free(slots[id].im);
	slots[id].im = NULL;
	return imgeOk;
}

CapsLong CAPSLockImageMemory(CapsLong id, CapsUByte *buffer, CapsULong length, CapsULong flag)
{
	(void)flag;
	if (!valid(id))
		return imgeOutOfRange;
	CAPSUnlockImage(id);
	if (length < 12 || memcmp(buffer, "CAPS", 4))
		return imgeType;

	/* A private copy: the caller frees its buffer right away, and the tracks are decoded from it on demand. */
	struct ipf_image *im = calloc(1, sizeof(*im));
	if (im)
		im->file = malloc(length);
	if (!im || !im->file) {
		free(im);
		return imgeGeneric;
	}
	memcpy(im->file, buffer, length);
	if (!scan_all_tags(im, im->file, length)) {
		free(im->file);
		free(im);
		return imgeGeneric;
	}
	slots[id].im = im;
	return imgeOk;
}

CapsLong CAPSLockImage(CapsLong id, char *name)
{
	CapsLong res = imgeOpen;
	FILE *f = fopen(name, "rb");
	if (!f)
		return res;
	long length = fseek(f, 0, SEEK_END) ? -1 : ftell(f);
	uint8_t *buffer = length > 0 ? malloc(length) : NULL;
	rewind(f);
	if (buffer && fread(buffer, 1, length, f) == (size_t)length)
		res = CAPSLockImageMemory(id, buffer, (CapsULong)length, 0);
	free(buffer);
	fclose(f);
	return res;
}

CapsLong CAPSLoadImage(CapsLong id, CapsULong flag)
{
	(void)flag;
	return valid(id) && slots[id].im ? imgeOk : imgeOutOfRange; /* tracks are decoded when locked */
}

CapsLong CAPSGetImageInfo(struct CapsImageInfo *pi, CapsLong id)
{
	if (!valid(id) || !slots[id].im)
		return imgeOutOfRange;
	const struct ipf_image *im = slots[id].im;
	memset(pi, 0, sizeof(*pi));
	pi->type = ciitFDD;
	pi->release = im->release;
	pi->revision = im->revision;
	pi->mincylinder = im->min_cylinder;
	pi->maxcylinder = im->max_cylinder;
	pi->minhead = im->min_head;
	pi->maxhead = im->max_head;
	pi->crdt.year = im->credit_day / 10000;
	pi->crdt.month = im->credit_day / 100 % 100;
	pi->crdt.day = im->credit_day % 100;
	pi->crdt.hour = im->credit_time / 10000000;
	pi->crdt.min = im->credit_time / 100000 % 100;
	pi->crdt.sec = im->credit_time / 1000 % 100;
	pi->crdt.tick = im->credit_time % 1000;
	memcpy(pi->platform, im->platform, sizeof(pi->platform));
	return imgeOk;
}

CapsLong CAPSLockTrack(struct CapsTrackInfo *info, CapsLong id, CapsULong cylinder, CapsULong head, CapsULong flag)
{
	struct CapsTrackInfoT1 *pi = (struct CapsTrackInfoT1 *)info;
	if (!valid(id) || !slots[id].im)
		return imgeOutOfRange;
	if (!(flag & DI_LOCK_TYPE) || pi->type != 1)
		return imgeUnsupportedType;
	struct ipf_image *im = slots[id].im;

	const struct track_info *t = NULL;
	for (int i = 0; i < MAX_TRACKS && !t; i++)
		if (im->tinfos[i].info_set && im->tinfos[i].cylinder == cylinder && im->tinfos[i].head == head)
			t = &im->tinfos[i];

	uint32_t *cells = im->cells, size = 0, splice = 0;
	bool formatted = t && t->size_cells && t->type != 1;
	bool ok = formatted && generate_track(im, t, cells, &size, &splice);
	if (!ok) {
		/* A missing, unformatted or undecodable track still gets a full revolution of noise: PUAE divides by the
		   track length. */
		size = t && t->size_cells && t->size_cells <= MAX_CELLS ? t->size_cells : NOISE_CELLS;
		for (uint32_t i = 0; i < size; i++)
			cells[i] = MG_N | 2000;
	}

	/* caps.c takes the length in bytes. Stretch the track to a whole byte at the write splice, where a real disk
	   has garbage anyway, so data that crosses the index stays seamless. */
	uint32_t pad = -size & 7;
	if (pad) {
		memmove(cells + splice + pad, cells + splice, (size - splice) * sizeof(*cells));
		for (uint32_t i = 0; i < pad; i++)
			cells[splice + i] = MG_0 | (cells[splice + pad] & TIME_MASK);
		size += pad;
	}

	bool weak = false, var = false, prev = false, data = false;
	uint32_t run = 0;
	memset(im->trackbuf, 0, size / 8);
	for (uint32_t i = 0; i < size; i++) {
		uint32_t v = cells[i];
		bool bit;
		if ((v & MG_MASK) == MG_N) {
			/* Weak cells read as MFM-encoded random data: random raw cells could form a sync mark. */
			weak = true;
			if (!(run++ & 1)) {
				data = rnd() & 0x100;
				bit = !(prev || data);
			} else
				bit = prev = data;
		} else {
			bit = prev = (v & MG_MASK) == MG_1;
			run = 0;
		}
		if (bit)
			im->trackbuf[i >> 3] |= 0x80 >> (i & 7);
		if (!(i & 7)) {
			im->timebuf[i >> 3] = (v & TIME_MASK) / 2;
			var |= im->timebuf[i >> 3] != 1000;
		}
	}

	pi->type = (!ok ? ctitNoise : var ? ctitVar : ctitAuto) | (weak ? CTIT_FLAG_FLAKEY : 0);
	pi->cylinder = cylinder;
	pi->head = head;
	pi->sectorcnt = ok ? t->block_count : 0;
	pi->sectorsize = 0;
	pi->trackbuf = im->trackbuf;
	pi->tracklen = size / 8;
	pi->timelen = var && (flag & DI_LOCK_DENVAR) ? size / 8 : 0;
	pi->timebuf = im->timebuf;
	pi->overlap = ok ? (CapsLong)(splice / 8) : -1;
	return formatted && !ok ? imgeTrackData : imgeOk;
}

CapsLong CAPSUnlockAllTracks(CapsLong id)
{
	return valid(id) ? imgeOk : imgeOutOfRange;
}

CapsLong CAPSGetVersionInfo(struct CapsVersionInfo *pi, CapsULong flag)
{
	(void)flag;
	pi->type = 1;
	pi->release = 1;
	pi->revision = 0;
	pi->flag = DI_LOCK_DENVAR | DI_LOCK_TYPE;
	return imgeOk;
}
