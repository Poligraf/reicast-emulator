/* disc_set.h: which files are discs of one game. "Shenmue (USA) (Disc 2)" is disc 2 of "Shenmue (USA) ()". Shared by the ports of Reicast and Flycastrophe. */
#pragma once
#include <cctype>
#include <string>
#include <strings.h>

/* the disc's number (1-9), 0 if the name has none; rest = the name without it */
static inline int disc_number(const std::string& name, std::string& rest)
{
	static const char* const words[] = { "disc", "disk", "cd" };
	for (size_t i = 0; i < name.size(); i++)
		for (const char* w : words)
		{
			const size_t n = std::string(w).size();
			if ((i && isalnum((unsigned char)name[i - 1])) || strncasecmp(name.c_str() + i, w, n)) continue;
			size_t at = i + n;
			while (at < name.size() && (name[at] == ' ' || name[at] == '_' || name[at] == '-')) at++;
			if (at >= name.size() || name[at] < '1' || name[at] > '9' || (at + 1 < name.size() && isalnum((unsigned char)name[at + 1]))) continue;
			rest = name.substr(0, i) + name.substr(at + 1);
			return name[at] - '0';
		}
	rest = name;
	return 0;
}

/* a and b are different discs of one game */
static inline bool disc_sibling(const std::string& a, const std::string& b)
{
	std::string x, y;
	const int i = disc_number(a, x), j = disc_number(b, y);
	return i && j && i != j && !strcasecmp(x.c_str(), y.c_str());
}
