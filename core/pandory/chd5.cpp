/* chd5.cpp: CHD images up to version 5, with deps/libchdr. (imgread/chd.cpp with deps/chdr ends at version 4 and unpacks a hunk
 * again for each of its sectors.) From flycast v1.0, core/imgread/chd.cpp, GPLv2. */
#include "imgread/common.h"
#ifdef TARGET_PANDORY
#define core_file chdr_core_file         /* coreio has the same name */
#include <libchdr/chd.h>
#undef core_file
#include <strings.h>

static const u32 kFrame = 2352 + 96, kTrackPadding = 4;

struct Chd5Disc : Disc
{
	chd_file* chd;
	FILE* fp;
	struct Hunk { u8* mem; u32 number; } hunks[2];   /* data and audio: music plays while a game loads */
	u32 per_hunk;

	Chd5Disc() : chd(0), fp(0), per_hunk(0) { memset(hunks, 0, sizeof(hunks)); }
	~Chd5Disc()
	{
		for (int i = 0; i < 2; i++) delete[] hunks[i].mem;
		if (chd) chd_close(chd);
		if (fp) fclose(fp);
	}
	bool open(const char* file);
};

struct Chd5Track : TrackFile
{
	Chd5Disc* disc;
	s32 offset;
	u32 fmt;
	bool audio, swap;

	Chd5Track(Chd5Disc* disc, s32 offset, u32 fmt, bool audio, bool swap) : disc(disc), offset(offset), fmt(fmt), audio(audio), swap(swap) {}

	virtual void Read(u32 FAD, u8* dst, SectorFormat* sector_type, u8* subcode, SubcodeFormat* subcode_type)
	{
		const u32 frame = FAD + offset, number = frame / disc->per_hunk;
		Chd5Disc::Hunk& h = disc->hunks[audio];
		if (h.number != number)
		{
			const chd_error err = chd_read(disc->chd, number, h.mem);
			h.number = number;
			if (err != CHDERR_NONE)
			{
				printf("chd: block %u is damaged: %s\n", number, chd_error_string(err));
				memset(h.mem, 0, disc->per_hunk * kFrame);
			}
		}
		const u8* src = h.mem + frame % disc->per_hunk * kFrame;
		if (swap)
			for (u32 i = 0; i < fmt; i += 2) { dst[i] = src[i + 1]; dst[i + 1] = src[i]; }
		else memcpy(dst, src, fmt);
		*sector_type = fmt == 2352 ? SECFMT_2352 : SECFMT_2048_MODE1;
		*subcode_type = SUBFMT_NONE;
	}
};

bool Chd5Disc::open(const char* file)
{
	fp = fopen(file, "rb");
	if (!fp) { printf("chd: cannot open %s: %s\n", file, strerror(errno)); return false; }
	chd_error err = chd_open_file(fp, CHD_OPEN_READ, 0, &chd);
	if (err != CHDERR_NONE) { printf("chd: %s: %s\n", file, chd_error_string(err)); chd = 0; return false; }
	const chd_header* head = chd_get_header(chd);
	per_hunk = head->hunkbytes / kFrame;
	if (!per_hunk || head->hunkbytes % kFrame) { printf("chd: not a disc (hunks of %u bytes)\n", head->hunkbytes); return false; }
	for (int i = 0; i < 2; i++) { hunks[i].mem = new u8[head->hunkbytes]; hunks[i].number = ~0u; }

	u32 total_frames = 150, frame = 0;
	for (;;)
	{
		static const u32 tags[4] = { CDROM_TRACK_METADATA2_TAG, CDROM_TRACK_METADATA_TAG, GDROM_OLD_METADATA_TAG, GDROM_TRACK_METADATA_TAG };
		char text[512], type[64] = "", subtype[32] = "NONE", pgtype[32], pgsub[32];
		int number = -1, frames = 0, pad = 0, pregap = 0, postgap = 0, t;
		u32 len;
		for (t = 0; t < 4; t++) if (chd_get_metadata(chd, tags[t], tracks.size(), text, sizeof(text) - 1, &len, 0, 0) == CHDERR_NONE) break;
		if (t == 4) break;
		text[std::min(len, (u32)sizeof(text) - 1)] = 0;
		if (t == 0) sscanf(text, "TRACK:%d TYPE:%63s SUBTYPE:%31s FRAMES:%d PREGAP:%d PGTYPE:%31s PGSUB:%31s POSTGAP:%d", &number, type, subtype, &frames, &pregap, pgtype, pgsub, &postgap);
		else if (t == 1) sscanf(text, "TRACK:%d TYPE:%63s SUBTYPE:%31s FRAMES:%d", &number, type, subtype, &frames);
		else sscanf(text, "TRACK:%d TYPE:%63s SUBTYPE:%31s FRAMES:%d PAD:%d PREGAP:%d PGTYPE:%31s PGSUB:%31s POSTGAP:%d", &number, type, subtype, &frames, &pad, &pregap, pgtype, pgsub, &postgap);
		printf("chd: %s\n", text);
		const bool audio = !strcmp(type, "AUDIO"), raw = !strcmp(type, "MODE1_RAW");
		if (number != (int)tracks.size() + 1 || (!audio && !raw && strcmp(type, "MODE1")) || strcmp(subtype, "NONE") || pregap || postgap || frames <= 0)
		{
			printf("chd: a track like this is not supported\n");
			return false;
		}
		Track track;
		track.StartFAD = total_frames;
		total_frames += frames;
		track.EndFAD = total_frames - 1;
		track.ADDR = 0;
		track.CTRL = audio ? 0 : 4;
		track.file = new Chd5Track(this, (s32)(frame - track.StartFAD), audio || raw ? 2352 : 2048, audio, audio && head->version >= 5);
		frame += (frames + kTrackPadding - 1) / kTrackPadding * kTrackPadding;
		tracks.push_back(track);
	}
	if (tracks.size() < 3) { printf("chd: %u tracks: not a GD-ROM\n", (u32)tracks.size()); return false; }
	if (total_frames != 549300) printf("chd: %u frames, a GD-ROM has 549300\n", total_frames);
	FillGDSession();
	return true;
}

Disc* chd_parse(const wchar* file)
{
	const char* ext = strrchr(file, '.');
	if (!ext || strcasecmp(ext, ".chd")) return 0;
	Chd5Disc* d = new Chd5Disc();
	if (d->open(file)) return d;
	delete d;
	return 0;
}
#endif
