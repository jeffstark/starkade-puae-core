/* Offline check of ipf_caps.c: decodes every track of each IPF given, and on AmigaDOS tracks verifies the header and
 * data checksums of all 11 sectors read back from the MFM stream.
 *
 *   cc -O2 -Wall -o /tmp/ipftest ipftest.c ipf_caps.c && /tmp/ipftest disk.ipf ...
 *
 * Exit status is 1 if an image fails to load or a track fails to decode. */
#include "capsimage.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const uint8_t *buf;
static uint32_t bits;

static uint32_t long_at(uint32_t pos)
{
	uint32_t v = 0;
	for (int i = 0; i < 32; i++, pos++) {
		uint32_t p = pos % bits;
		v = v << 1 | ((buf[p >> 3] >> (7 - (p & 7))) & 1);
	}
	return v;
}

/* An AmigaDOS long: the odd bits, then the even bits, each as one MFM long. */
static uint32_t decode(uint32_t pos, uint32_t half)
{
	return (long_at(pos) & 0x55555555) << 1 | (long_at(pos + half) & 0x55555555);
}

static uint32_t checksum(uint32_t pos, int longs)
{
	uint32_t x = 0;
	for (int i = 0; i < longs; i++)
		x ^= long_at(pos + 32 * i);
	return x & 0x55555555;
}

/* Returns the sectors of this track with good checksums as a bit mask; *seen gets every sector header found. */
static uint32_t amigados(uint32_t track, uint32_t *seen)
{
	uint32_t good = 0;
	*seen = 0;
	for (uint32_t p = 0; p < bits; p++) {
		if (long_at(p) != 0x44894489)
			continue;
		uint32_t s = p + 32, info = decode(s, 32);
		uint32_t sector = (info >> 8) & 0xff;
		if (info >> 24 != 0xff || ((info >> 16) & 0xff) != track || sector >= 11)
			continue;
		*seen |= 1u << sector;
		if (checksum(s, 10) == decode(s + 320, 32) && checksum(s + 448, 256) == decode(s + 384, 32))
			good |= 1u << sector;
	}
	return good;
}

int main(int argc, char **argv)
{
	const CapsULong flags = DI_LOCK_DENVAR | DI_LOCK_DENNOISE | DI_LOCK_NOISE | DI_LOCK_UPDATEFD | DI_LOCK_TYPE;
	int failed = 0;
	CapsLong id = CAPSAddImage();

	for (int a = 1; a < argc; a++) {
		const char *name = strrchr(argv[a], '/') ? strrchr(argv[a], '/') + 1 : argv[a];
		struct CapsImageInfo ii;
		if (CAPSLockImage(id, argv[a]) != imgeOk || CAPSGetImageInfo(&ii, id) != imgeOk) {
			printf("FAIL %s: image did not load\n", name);
			failed = 1;
			continue;
		}
		int tracks = 0, errors = 0, dos = 0, partial = 0, other = 0, noise = 0, weak = 0, weak_changed = 0, var = 0;
		uint32_t min = ~0u, max = 0;
		for (uint32_t cyl = ii.mincylinder; cyl <= ii.maxcylinder; cyl++)
			for (uint32_t head = ii.minhead; head <= ii.maxhead; head++) {
				struct CapsTrackInfoT1 ti = { .type = 1 };
				CapsLong res = CAPSLockTrack((struct CapsTrackInfo *)&ti, id, cyl, head, flags);
				tracks++;
				if (res != imgeOk) {
					printf("  %s: track %u.%u did not decode (%d)\n", name, cyl, head, res);
					errors++;
					continue;
				}
				if ((ti.type & CTIT_MASK_TYPE) == ctitNoise) {
					noise++;
					continue;
				}
				buf = ti.trackbuf;
				bits = ti.tracklen * 8;
				if (bits < min) min = bits;
				if (bits > max) max = bits;
				if (ti.timelen)
					var++;
				uint32_t seen, good = amigados(cyl * 2 + head, &seen);
				if (good == 0x7ff)
					dos++;
				else if (seen) {
					printf("  %s: track %u.%u has AmigaDOS sectors %03x, checksums good on %03x\n", name, cyl, head, seen, good);
					partial++;
				} else
					other++;
				if (ti.type & CTIT_FLAG_FLAKEY) {
					uint8_t *first = malloc(ti.tracklen);
					memcpy(first, ti.trackbuf, ti.tracklen);
					ti.type = 1;
					CAPSLockTrack((struct CapsTrackInfo *)&ti, id, cyl, head, flags);
					weak++;
					weak_changed += memcmp(first, ti.trackbuf, ti.tracklen) != 0;
					free(first);
				}
			}
		printf("%s %s: %d tracks, %d decode errors | AmigaDOS: %d good (all 11 sectors), %d partial | %d other format, "
		       "%d unformatted | %d with weak bits (%d changed on relock), %d variable density | %u-%u bits\n",
		       errors ? "FAIL" : "ok  ", name, tracks, errors, dos, partial, other, noise, weak, weak_changed, var,
		       max ? min : 0, max);
		failed |= errors != 0;
		CAPSUnlockImage(id);
	}
	return failed;
}
