/* Offline check of the IPF reader inside the Hatari core (its src/floppies/ipf_dsk.c, compiled in below with
 * stand-ins for the emulator around it, so this tests the code the core runs).
 *
 * Every track of each IPF is read the way Hatari's disk controller gets it, as flux through the stream callbacks,
 * and searched for standard sectors: ID fields and data fields with their CRCs. Tracks with weak bits are read for
 * a second revolution, which must differ. Each track is also compared, cell for cell, with what ipf_caps.c (the
 * reader the Amiga core uses) makes of it.
 *
 * Build and run with sttest.sh. STTEST_DUMP=folder also writes each disk as a plain .st image (see dump_st), and
 * STTEST_VERBOSE=1 lists every ID field and data mark found.
 * Exit status is 1 if an image fails to load, the two readers disagree, or a missing track has sectors. */
#include "floppies/ipf_dsk.c"

#include "capsimage.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

EMULATION_DRIVE EmulationDrives[MAX_FLOPPYDRIVES];
struct mfm_stream MFM_STREAMS[MAX_FLOPPYDRIVES];

int FDC_GetFloppyDensity(uint8_t Drive) { return 1; }
bool File_DoesFileExtensionMatch(const char *name, const char *ext) { return false; }
uint8_t *File_Read(const char *name, long *size, const char *const exts[]) { return NULL; }
int Hatari_rand(void) { return rand(); }
void Log_AlertDlg(LOGTYPE type, const char *format, ...) {}
uint32_t Mem_ReadU32_BE(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
void MemorySnapShot_Store(void *data, int size) {}
void mfm_stream_reset(struct mfm_stream *s) { s->type.reset(s); }
void mfm_stream_setup(struct mfm_stream *s, unsigned int drive_rpm, unsigned int data_rpm) { memset(s, 0, sizeof(*s)); }

uint16_t mfm_stream_rnd16(uint32_t *seed)
{
	*seed = *seed * 1103515245 + 12345;
	return *seed >> 16;
}

void Log_Printf(LOGTYPE type, const char *format, ...)
{
	if (type > LOG_ERROR)
		return;
	va_list ap;
	va_start(ap, format);
	vprintf(format, ap);
	va_end(ap);
}

#define MAX_CELLS 400000

static uint8_t cells[2][MAX_CELLS]; /* one MFM cell per byte, for two revolutions */
static uint32_t ncells[2];

/* Reads one revolution of flux and turns it into cells with a clock that follows the track's speed, as a drive's
 * data separator does. The stream gives the time from the last flux of a revolution to the first of the next as
 * one interval, so a revolution is read from its second flux to the first flux of the next one, and then turned
 * back by the cells before that first flux (lead) to start at the index. */
static void read_revolution(int rev)
{
	struct mfm_stream *s = &MFM_STREAMS[0];
	struct ipf_stream *ips = &IPF_State[0].stream;
	static uint8_t seq[MAX_CELLS];
	static uint32_t lead;
	double clock = 2000;
	uint32_t n = 0;

	if (rev == 0)
		lead = (ipf_next_flux(s) + 1500) / 2000; /* a flux sits in the middle of its cell */
	do {
		int flux = ipf_next_flux(s);
		int len = (int)(flux / clock + 0.5);
		if (len < 1)
			len = 1;
		clock += (flux / (double)len - clock) * 0.05;
		for (int i = 1; i < len && n < MAX_CELLS; i++)
			seq[n++] = 0;
		if (n < MAX_CELLS)
			seq[n++] = 1;
	} while (ips->flux_idx != 1); /* 1 again: that was the first flux of the next revolution */
	for (uint32_t i = 0; i < n; i++)
		cells[rev][(lead + i) % n] = seq[i];
	ncells[rev] = n;
}

static const uint8_t *trk;
static uint32_t trk_len;

static uint32_t word_at(uint32_t pos, int bits)
{
	uint32_t v = 0;
	for (int i = 0; i < bits; i++)
		v = v << 1 | trk[(pos + i) % trk_len];
	return v;
}

static uint8_t byte_at(uint32_t pos)
{
	uint32_t w = word_at(pos, 16);
	uint8_t v = 0;
	for (int i = 0; i < 8; i++)
		v |= ((w >> (2 * i)) & 1) << i;
	return v;
}

/* CRC of a field that starts after the three A1 sync bytes. */
static uint16_t field_crc(uint32_t pos, uint32_t bytes)
{
	uint16_t crc = 0xcdb4;
	for (uint32_t i = 0; i < bytes; i++) {
		crc ^= byte_at(pos + 16 * i) << 8;
		for (int b = 0; b < 8; b++)
			crc = crc & 0x8000 ? crc << 1 ^ 0x1021 : crc << 1;
	}
	return crc;
}

struct track_stats {
	int ids, id_bad, data_good, data_bad, no_data, odd_size;
};

/* Every 512-byte sector with a good CRC, for STTEST_DUMP. */
static uint8_t disk[IPF_MAX_CYLINDER][IPF_MAX_HEAD][11][512];

static void scan_sectors(const uint8_t *cell, uint32_t len, uint32_t cyl, uint32_t head, struct track_stats *st)
{
	uint32_t data_limit = 0;
	int size = 0, sector = 0;
	bool want_data = false;

	memset(st, 0, sizeof(*st));
	trk = cell;
	trk_len = len;
	if (len < 1000)
		return;
	/* Two passes over the track minus one field, so a data field that starts before the index and belongs to an ID
	 * near the end is found, and nothing is counted twice. */
	for (uint32_t p = 0; p < len + 60 * 16; p++) {
		if (word_at(p + len - 15, 16) != 0x4489 || word_at(p + len - 47, 32) != 0x44894489)
			continue;
		uint8_t mark = byte_at(p + 1);
		if (mark == 0xfe && p < len) {
			if (want_data)
				st->no_data++;
			st->ids++;
			want_data = false;
			if (field_crc(p + 1, 7)) {
				st->id_bad++;
				continue;
			}
			if (getenv("STTEST_VERBOSE"))
				printf("      ID at cell %u: track %u side %u sector %u size %u\n", p + 1, byte_at(p + 17), byte_at(p + 33),
				       byte_at(p + 49), byte_at(p + 65));
			sector = byte_at(p + 1 + 16 * 3);
			size = 128 << (byte_at(p + 1 + 16 * 4) & 3);
			if (size != 512)
				st->odd_size++;
			want_data = true;
			data_limit = p + 60 * 16;
		} else if ((mark == 0xfb || mark == 0xf8) && want_data && p <= data_limit) {
			want_data = false;
			if (getenv("STTEST_VERBOSE"))
				printf("      data mark %02x at cell %u, CRC %s\n", mark, p + 1, field_crc(p + 1, 1 + size + 2) ? "bad" : "good");
			if (field_crc(p + 1, 1 + size + 2)) {
				st->data_bad++;
				continue;
			}
			st->data_good++;
			if (size == 512 && sector >= 1 && sector <= 11)
				for (int i = 0; i < 512; i++)
					disk[cyl][head][sector - 1][i] = byte_at(p + 17 + 16 * i);
		}
	}
	if (want_data)
		st->no_data++;
}

/* The same track from ipf_caps.c, compared with the cells read from Hatari's flux. Returns 0 when they match, 1 when
 * they do not, -1 when the track cannot be compared (weak bits, or no flux at all). ipf_caps.c pads a track to whole
 * bytes at the write splice, so the two are matched from both ends and may differ at the splice in between. */
static int compare_readers(CapsLong id, uint32_t cyl, uint32_t head, bool *variable, bool *weak)
{
	struct CapsTrackInfoT1 ti = { .type = 1 };
	const CapsULong flags = DI_LOCK_DENVAR | DI_LOCK_DENNOISE | DI_LOCK_NOISE | DI_LOCK_UPDATEFD | DI_LOCK_TYPE;

	if (CAPSLockTrack((struct CapsTrackInfo *)&ti, id, cyl, head, flags) != imgeOk)
		return 1;
	*variable = ti.timelen != 0;
	*weak = (ti.type & CTIT_FLAG_FLAKEY) != 0;
	if (*weak || (ti.type & CTIT_MASK_TYPE) == ctitNoise)
		return -1;
	uint32_t theirs = ti.tracklen * 8, mine = ncells[0], head_len = 0, tail_len = 0;
	if (theirs >= mine && theirs - mine <= 7) {
#define CAPS_CELL(i) ((ti.trackbuf[(i) >> 3] >> (7 - ((i) & 7))) & 1)
		while (head_len < mine && CAPS_CELL(head_len) == cells[0][head_len])
			head_len++;
		while (tail_len < mine && CAPS_CELL(theirs - 1 - tail_len) == cells[0][mine - 1 - tail_len])
			tail_len++;
	}
	if (getenv("STTEST_VERBOSE"))
		printf("    %u.%u: %u cells, ipf_caps.c %u, same for %u from the start and %u from the end\n", cyl, head, mine, theirs, head_len, tail_len);
	return head_len + tail_len < mine;
}

/* With STTEST_DUMP=folder: writes the disk as a plain .st image there (sectors only, so no copy protection), when
 * its boot sector describes one. The same game can then be started both ways to tell a reader fault from a game
 * that does not start by itself. */
static void dump_st(const char *name)
{
	const uint8_t *boot = disk[0][0][0];
	uint32_t total = boot[19] | boot[20] << 8, spt = boot[24] | boot[25] << 8, sides = boot[26] | boot[27] << 8;
	char path[1024];

	if (!getenv("STTEST_DUMP") || spt < 9 || spt > 11 || sides < 1 || sides > 2 || total > 84 * spt * sides)
		return;
	snprintf(path, sizeof(path), "%s/%.*s.st", getenv("STTEST_DUMP"), (int)strlen(name) - 4, name);
	FILE *f = fopen(path, "wb");
	if (!f)
		return;
	for (uint32_t i = 0; i < total; i++)
		fwrite(disk[i / spt / sides][i / spt % sides][i % spt], 1, 512, f);
	fclose(f);
}

int main(int argc, char **argv)
{
	int failed = 0;
	CapsLong id = CAPSAddImage();

	IPF_Init();
	for (int a = 1; a < argc; a++) {
		const char *name = strrchr(argv[a], '/') ? strrchr(argv[a], '/') + 1 : argv[a];
		FILE *f = fopen(argv[a], "rb");
		static uint8_t image[8 << 20];
		long size = f ? fread(image, 1, sizeof(image), f) : 0;
		if (f)
			fclose(f);
		if (size <= 0 || !IPF_Insert(0, image, size) || CAPSLockImageMemory(id, image, size, 0) != imgeOk) {
			printf("FAIL %s: image did not load\n", name);
			failed = 1;
			continue;
		}
		memset(disk, 0, sizeof(disk));
		int tracks = 0, standard[3] = { 0, 0, 0 }, other = 0, empty = 0, weak = 0, weak_changed = 0, variable = 0;
		int same = 0, differ = 0, absent = 0;
		struct track_stats sum = { 0 };
		uint32_t min = ~0u, max = 0;
		for (uint32_t cyl = 0; cyl < IPF_MAX_CYLINDER; cyl++)
			for (uint32_t head = 0; head < IPF_MAX_HEAD; head++) {
				struct track_stats st;
				bool is_variable = false, is_weak = false;
				bool present = IPF_State[0].decoder->tracks[cyl][head].valid;
				ipf_select_track(&MFM_STREAMS[0], cyl * 2 + head);
				read_revolution(0);
				if (!present) {
					/* Not in the image: Hatari must read it as an unformatted track. */
					read_revolution(1);
					scan_sectors(cells[0], ncells[0], cyl, head, &st);
					if (st.ids || (ncells[0] == ncells[1] && !memcmp(cells[0], cells[1], ncells[0]))) {
						printf("  %s: track %u.%u is not in the image but does not read as unformatted\n", name, cyl, head);
						differ++;
					}
					absent++;
					continue;
				}
				tracks++;
				int cmp = compare_readers(id, cyl, head, &is_variable, &is_weak);
				if (cmp > 0) {
					printf("  %s: track %u.%u differs from ipf_caps.c\n", name, cyl, head);
					differ++;
				}
				same += cmp == 0;
				variable += is_variable;
				if (is_weak) {
					read_revolution(1);
					weak++;
					weak_changed += ncells[0] != ncells[1] || memcmp(cells[0], cells[1], ncells[0]) != 0;
				}
				scan_sectors(cells[0], ncells[0], cyl, head, &st);
				if (!st.ids) {
					empty++;
					continue;
				}
				if (ncells[0] < min) min = ncells[0];
				if (ncells[0] > max) max = ncells[0];
				sum.ids += st.ids; sum.id_bad += st.id_bad; sum.data_good += st.data_good;
				sum.data_bad += st.data_bad; sum.no_data += st.no_data; sum.odd_size += st.odd_size;
				if (st.ids >= 9 && st.ids <= 11 && st.data_good == st.ids && !st.odd_size)
					standard[st.ids - 9]++;
				else {
					other++;
					printf("  %s: track %u.%u: %d IDs (%d bad CRC, %d not 512 bytes), data: %d good, %d bad CRC, %d missing%s%s\n",
					       name, cyl, head, st.ids, st.id_bad, st.odd_size, st.data_good, st.data_bad, st.no_data,
					       is_weak ? ", weak bits" : "", is_variable ? ", variable density" : "");
				}
			}
		printf("%s %s: %d tracks | all sectors good on %d (9 per track), %d (10), %d (11) | %d other tracks with sectors, "
		       "%d without, %d not in the image (read as unformatted) | sectors: %d IDs (%d bad CRC), data %d good, %d bad CRC, %d missing | %d with weak bits "
		       "(%d changed on the next revolution), %d variable density | %d tracks match ipf_caps.c, %d differ | %u-%u cells\n",
		       differ ? "FAIL" : "ok  ", name, tracks, standard[0], standard[1], standard[2], other, empty, absent,
		       sum.ids, sum.id_bad, sum.data_good, sum.data_bad, sum.no_data, weak, weak_changed, variable, same, differ,
		       max ? min : 0, max);
		failed |= differ != 0;
		dump_st(name);
		IPF_Eject(0);
		CAPSUnlockImage(id);
	}
	return failed;
}
