/* cue.cpp: .cue sheets with their .bin files, as the Redump project keeps GD-ROMs: "REM SINGLE-DENSITY AREA" (from sector 0)
 * and "REM HIGH-DENSITY AREA" (from sector 45000), a file for each track, INDEX 01 after the pause that the file begins with.
 * The files may also hold several tracks. What is missing or wrong is said in the log and on the screen (disc_error). */
#include "imgread/common.h"
#ifdef TARGET_PANDORY
#include "pandory/pandory.h"
#include <strings.h>

string OS_dirname(string file);

/* a word, or what is between quotes; moves s on */
static string word(const char*& s)
{
	string w;
	while (*s == ' ' || *s == '\t') s++;
	if (*s == '"') { for (s++; *s && *s != '"'; s++) w += *s; if (*s) s++; }
	else for (; *s && *s != ' ' && *s != '\t'; s++) w += *s;
	return w;
}

Disc* cue_parse(const wchar* path)
{
	const size_t len = strlen(path);
	if (len < 4 || strcasecmp(path + len - 4, ".cue")) return 0;
	FILE* f = fopen(path, "r");
	if (!f) { disc_error("cannot open the .cue file"); return 0; }

	Disc* disc = new Disc();
	const string dir = OS_dirname(path);
	string name, wrong;
	core_file* bin = 0;                 /* opened again for each track: a track closes its own */
	u32 at = 150, frames = 0, size = 0; /* FAD at which the file starts; its length, and that of a sector */
	bool gd = false, audio = false, fresh = false;
	char row[1024];
	while (wrong.empty() && fgets(row, sizeof(row), f))
	{
		row[strcspn(row, "\r\n")] = 0;
		const char* s = row;
		if (!strncmp(s, "\xEF\xBB\xBF", 3)) s += 3;
		const string k = word(s);
		if (!strcasecmp(k.c_str(), "REM"))
		{
			if (strcasecmp(word(s).c_str(), "HIGH-DENSITY")) continue;
			if (at + frames > 45150) wrong = "the first area is too long";
			at = 45150; frames = 0; gd = true;
		}
		else if (!strcasecmp(k.c_str(), "FILE"))
		{
			at += frames;
			name = word(s);
			for (size_t i = 0; i < name.size(); i++) if (name[i] == '\\') name[i] = '/';
			fresh = true; frames = 0;
		}
		else if (!strcasecmp(k.c_str(), "TRACK"))
		{
			word(s);
			const string t = word(s);
			audio = !strcasecmp(t.c_str(), "AUDIO");
			size = audio ? 2352 : t.size() > 4 ? atoi(t.c_str() + t.size() - 4) : 0;
			if (size != 2352 && size != 2048 && size != 2336) wrong = "track type " + t + " is not known";
		}
		else if (!strcasecmp(k.c_str(), "INDEX") && atoi(word(s).c_str()) == 1)
		{
			u32 m, sec, fr;
			if (sscanf(word(s).c_str(), "%u:%u:%u", &m, &sec, &fr) != 3 || !size) { wrong = "an INDEX line is damaged"; break; }
			bin = core_fopen((dir + name).c_str());
			if (!bin) { wrong = "missing: " + name; break; }
			if (fresh) { frames = core_fsize(bin) / size; fresh = false; }
			const u32 index = (m * 60 + sec) * 75 + fr;
			Track t;
			t.CTRL = audio ? 0 : 4;
			t.StartFAD = at + index;
			t.file = new RawTrackFile(bin, index * size, t.StartFAD, size);
			disc->tracks.push_back(t);
			if (index >= frames) wrong = "empty or cut off: " + name;
		}
	}
	fclose(f);
	if (wrong.empty() && disc->tracks.size() < (gd ? 3u : 1u)) wrong = "tracks are missing in the .cue file";
	if (!wrong.empty()) { disc_error(wrong.c_str()); delete disc; return 0; }
	const u32 end = at + frames;
	if (gd) disc->FillGDSession();
	else
	{
		Session ses;
		ses.FirstTrack = 1; ses.StartFAD = disc->tracks[0].StartFAD;
		disc->sessions.push_back(ses);
		disc->type = CdRom_XA;
		disc->LeadOut.StartFAD = disc->EndFAD = end;
	}
	for (size_t i = 0; i < disc->tracks.size(); i++)
		printf("cue: track %d, %s, FAD %u\n", (int)i + 1, disc->tracks[i].CTRL ? "data" : "audio", disc->tracks[i].StartFAD);
	return disc;
}
#endif
