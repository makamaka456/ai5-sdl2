/* Copyright (C) 2026 ai5-sdl2 contributors
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "nulib.h"
#include "ai5/game.h"

#include "memory.h"

/*
 * AI5_OPEN_ALL (launcher setting, unset or "1" = on, "0" = off): the gallery
 * ("omake") screens show every entry as unlocked. The gallery scripts test
 * their "seen / cleared" flags with var4 reads, so while one of the listed
 * scripts runs those reads return 1. Nothing is written to the flags, so
 * saves and the common flag file are never changed.
 */

// val: the value the flags read as (0 = 1; some games test "== 9")
struct range { uint16_t first, count; uint8_t val; };

struct oa_game {
	enum ai5_game_id id;
	// scripts (upper case, without ".MES") during which the flags are forced;
	// a name ending in '*' matches by prefix, one starting with '*' by suffix
	const char *scripts[12];
	struct range ranges[10];
};

static const struct oa_game games[] = {
	// "40" = the hero's room: its computer menu lists the special scenes
	// (SPECIAL) only once one of them has been seen
	{ GAME_DOUKYUUSEI2,
		{ "START1", "GIRL", "SPECIAL", "MUSIC", "40", NULL },
		{ { 1876, 33 }, { 1978, 22 }, { 2001, 6 } } },
	{ GAME_AI_SHIMAI,
		{ "SI_00", "SI_00C", "SI_00D", "CG_MODE", "MUSIC_MODE", NULL },
		{ { 101, 175 }, { 200, 1 }, { 326, 24 }, { 1032, 60 }, { 1025, 1 }, { 1800, 112 }, { 1950, 16 }, { 2023, 1 } } },
	{ GAME_ISAKU,
		{ "START", "STARTSP", "VIDEO", "VIDEOSP", "VIDEO_A", NULL },
		{ { 130, 10 }, { 899, 52 }, { 982, 18 } } },
	{ GAME_DOUKYUUSEI,
		{ "START", "OMOIDE", "MUSIC", "*_Z", NULL },
		{ { 787, 1 }, { 1726, 135 }, { 1898, 2 } } },
	// Shuusaku: the title menu's scene viewer ("== 9" = the girl is cleared) and diaries
	{ GAME_SHUUSAKU,
		{ "OPEN", NULL },
		{ { 120, 10, 9 }, { 301, 8 } } },
	// YU-NO: the system menu's SP corner (CG / music) appears once 4003 is set
	{ GAME_YUNO,
		{ "MENU", NULL },
		{ { 4003, 1 } } },
	// Kakyuusei 2008: every flag the memory / CG scripts test
	{ GAME_KAKYUUSEI2008,
		{ "GIRLS", "*_M", "*_CG", NULL },
		{ { 100, 3900 } } },
};

// AI5_OPEN_ALL on (unset or not "0"), for games that open their galleries in C code
bool openall_enabled(void)
{
	const char *v = getenv("AI5_OPEN_ALL");
	return !v || *v != '0';
}

bool openall_active;
static const struct oa_game *cur;
static int enabled = -1;

static bool name_match(const char *pat, const char *name)
{
	size_t pl = strlen(pat), nl = strlen(name);
	if (pat[0] == '*')
		return nl >= pl - 1 && !strcmp(name + nl - (pl - 1), pat + 1);
	if (pat[pl - 1] == '*')
		return !strncmp(name, pat, pl - 1);
	return !strcmp(name, pat);
}

unsigned openall_forced(unsigned i)
{
	if (!cur)
		return 0;
	for (unsigned r = 0; r < ARRAY_SIZE(cur->ranges) && cur->ranges[r].count; r++) {
		if (i >= cur->ranges[r].first && i < cur->ranges[r].first + cur->ranges[r].count)
			return cur->ranges[r].val ? cur->ranges[r].val : 1;
	}
	return 0;
}

void openall_script(const char *mes_name)
{
	if (enabled < 0) {
		const char *v = getenv("AI5_OPEN_ALL");
		enabled = !v || *v != '0';
		for (unsigned i = 0; i < ARRAY_SIZE(games); i++) {
			if (games[i].id == ai5_target_game)
				cur = &games[i];
		}
	}
	openall_active = false;
	if (!enabled || !cur)
		return;
	char name[32];
	size_t n = 0;
	for (; mes_name[n] && mes_name[n] != '.' && n < sizeof(name) - 1; n++)
		name[n] = toupper((unsigned char)mes_name[n]);
	name[n] = 0;
	for (unsigned i = 0; i < ARRAY_SIZE(cur->scripts) && cur->scripts[i]; i++) {
		if (name_match(cur->scripts[i], name)) {
			openall_active = true;
			if (getenv("AI5_OPEN_ALL_LOG"))
				NOTICE("openall: forcing flags during %s", name);
			return;
		}
	}
}
