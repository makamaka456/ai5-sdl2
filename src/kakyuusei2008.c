/* Copyright (C) 2026 ai5-sdl2 contributors
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include <string.h>

#include "asset.h"
#include "game.h"

/*
 * Kakyuusei, 2008 Windows release (AI5WIN.exe built 2008-07-18).
 *
 * Same script format and System function table as Nonomura Byouin
 * (verified from the EXE, docs/analysis-kakyuusei2008-ko.md), so the game
 * starts from a copy of game_nonomura and replaces what differs:
 *   - pictures are .MMO (libai5 src/cg/mmo.c)
 *   - the screens drawn by the EXE itself (title, name entry, calendar, ...)
 *   - the map (Util 6, same sub-commands as System 17 of the 1998 release)
 *
 * The copy is made before main() so that the tables of nonomura.c stay the
 * only place where shared behavior lives.
 */
struct game game_kakyuusei2008;

static void (*nonomura_init_fn)(void);

static void kakyuusei2008_init(void)
{
	// sound effects have their own archive (se.arc), unlike Nonomura Byouin
	asset_effect_is_bgm = false;
	nonomura_init_fn();
}

__attribute__((constructor))
static void kakyuusei2008_register(void)
{
	game_kakyuusei2008 = game_nonomura;
	struct game *g = &game_kakyuusei2008;
	g->id = GAME_KAKYUUSEI2008;
	nonomura_init_fn = game_nonomura.init;
	g->init = kakyuusei2008_init;

	// the animation sheets (*AN.MMO, up to 2016x864 / 640x1800) and the name
	// entry parts are bigger than Nonomura Byouin's
	for (unsigned i = 0; i < 20; i++) {
		if (g->surface_sizes[i].w) {
			if (i == 1 || i == 8 || i == 9) {
				g->surface_sizes[i].w = 2048;
				g->surface_sizes[i].h = 1800;
			}
		}
	}
}
