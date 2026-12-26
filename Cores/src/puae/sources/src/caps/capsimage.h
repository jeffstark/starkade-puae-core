/* SPDX-License-Identifier: BSD-3-Clause
 *
 * Minimal declarations for Starkade's built-in IPF reader (ipf_caps.c).
 *
 * Written from scratch: it declares only the names PUAE's caps.c uses, so that file compiles unchanged. It replaces
 * the header that ships in PUAE's caps folder, and the structs here hold only the fields caps.c reads, so this is
 * NOT binary compatible with the SPS capsimg library and must never be used to call it.
 */
#ifndef CAPS_CAPSIMAGE_H
#define CAPS_CAPSIMAGE_H

#include <stdint.h>

typedef uint8_t  CapsUByte;
typedef int32_t  CapsLong;
typedef uint32_t CapsULong;

/* CAPSLockTrack flags. Only DENVAR and TYPE change what ipf_caps.c returns; the rest are accepted and ignored. */
#define DI_LOCK_INDEX    (1L<<0)
#define DI_LOCK_ALIGN    (1L<<1)
#define DI_LOCK_DENVAR   (1L<<2)   /* fill timebuf on variable-density tracks */
#define DI_LOCK_DENAUTO  (1L<<3)
#define DI_LOCK_DENNOISE (1L<<4)
#define DI_LOCK_NOISE    (1L<<5)
#define DI_LOCK_NOISEREV (1L<<6)
#define DI_LOCK_MEMREF   (1L<<7)
#define DI_LOCK_UPDATEFD (1L<<8)
#define DI_LOCK_TYPE     (1L<<9)   /* the caller's struct is the type named in its .type field */

#define CTIT_FLAG_FLAKEY (1UL<<31) /* the track has weak bits: lock it again for fresh random data */
#define CTIT_MASK_TYPE   0xff

struct CapsDateTimeExt {
	CapsULong year, month, day, hour, min, sec, tick;
};

struct CapsVersionInfo {
	CapsULong type, release, revision, flag;
};

struct CapsImageInfo {
	CapsULong type;                                         /* ciitFDD */
	CapsULong release, revision;
	CapsULong mincylinder, maxcylinder, minhead, maxhead;
	struct CapsDateTimeExt crdt;
	CapsULong platform[4];
};

struct CapsTrackInfo;                                       /* only the T1 layout below is supported */

struct CapsTrackInfoT1 {
	CapsULong type;        /* in: 1. out: ctit* | CTIT_FLAG_FLAKEY */
	CapsULong cylinder, head;
	CapsULong sectorcnt, sectorsize;
	CapsUByte *trackbuf;   /* MFM cells, first cell in bit 7; valid until the next lock on this image */
	CapsULong tracklen;    /* bytes */
	CapsULong timelen;     /* entries in timebuf: one per track byte, or 0 for a constant-density track */
	CapsULong *timebuf;    /* cell length per byte, 1000 = nominal 2 us */
	CapsLong overlap;      /* byte position of the write splice */
};

enum { ciitNA = 0, ciitFDD };
enum { ctitNA = 0, ctitNoise, ctitAuto, ctitVar };
enum { imgeOk = 0, imgeUnsupported, imgeGeneric, imgeOutOfRange, imgeReadOnly, imgeOpen, imgeType, imgeShort,
       imgeTrackHeader, imgeTrackStream, imgeTrackData, imgeDensityHeader, imgeDensityStream, imgeDensityData,
       imgeIncompatible, imgeUnsupportedType };

#ifdef __cplusplus
extern "C" {
#endif

CapsLong CAPSInit(void);
CapsLong CAPSExit(void);
CapsLong CAPSAddImage(void);
CapsLong CAPSRemImage(CapsLong id);
CapsLong CAPSLockImage(CapsLong id, char *name);
CapsLong CAPSLockImageMemory(CapsLong id, CapsUByte *buffer, CapsULong length, CapsULong flag);
CapsLong CAPSUnlockImage(CapsLong id);
CapsLong CAPSLoadImage(CapsLong id, CapsULong flag);
CapsLong CAPSGetImageInfo(struct CapsImageInfo *pi, CapsLong id);
CapsLong CAPSLockTrack(struct CapsTrackInfo *pi, CapsLong id, CapsULong cylinder, CapsULong head, CapsULong flag);
CapsLong CAPSUnlockAllTracks(CapsLong id);
CapsLong CAPSGetVersionInfo(struct CapsVersionInfo *pi, CapsULong flag);

#ifdef __cplusplus
}
#endif

#endif
