/* Copyright (C) 2026 ai5-sdl2 contributors
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include <stdio.h>
#include <string.h>

#include "nulib.h"
#include "nulib/little_endian.h"
#include "ai5/mes.h"

#include "asset.h"
#include "game.h"
#include "map.h"
#include "memory.h"
#include "vm.h"
#include "vm_private.h"

/*
 * Kakyuusei (2008): the map, Util(6, n, ...) (AI5WIN.exe 0x415390 for
 * 24..26, 0x420d40 for the rest). The sub-commands are those of System.Map
 * of the 1998 release (src/kakyuusei.c) with the same numbers:
 *   0 load tile map   1 spawn sprite   2 load tiles   4 sprite scripts
 *   5 set script      6 place sprites  7 sprite state 8 / 9 run sprites
 *   10 / 11 draw      12 location mode 13 location    14 move   15 path
 *   16 stop path      17 pathing?      20 rewind       21 skip path
 * and new ones for the picture files:
 *   24 (pal, which)   palette file, 25 (dat, which) 8-bit sheet,
 *   26 (n)            palette "<sheet name without its last letter>N.pal"
 *                     (the time of day variants of machin_N.dat / floor_N.dat)
 */

static char last_sheet[64];

static const char *str_arg(struct param_list *params, unsigned i)
{
	if (i < params->nr_params && params->params[i].type == MES_PARAM_STRING)
		return params->params[i].str;
	return "";
}

static unsigned num_arg(struct param_list *params, unsigned i)
{
	return i < params->nr_params ? vm_expr_param(params, i) : 0;
}

static void run_sprites_and_redraw(void)
{
	map_debug_teleport();
	map_exec_sprites();
	map_load_tiles();
	map_place_sprites();
	map_draw_tiles();
}

void k8_util_map(struct param_list *params)
{
	map_k2008 = true;
	switch (num_arg(params, 1)) {
	case 0:
		// AI5WIN.exe 0x421110: the EXE sets the view itself (the 1998 scripts
		// wrote it to System.map_data): scroll 0,0, 40x25 tiles, camera 20,12
		le_put32(memory.map_data, 4, 0);
		le_put32(memory.map_data, 8, 0);
		le_put32(memory.map_data, 28, 40);
		le_put32(memory.map_data, 32, 25);
		le_put32(memory.map_data, 36, 20);
		le_put32(memory.map_data, 40, 12);
		map_load_tilemap();
		map_debug_teleport_arm();
		break;
	case 1: map_spawn_sprite(num_arg(params, 2), num_arg(params, 3), num_arg(params, 4)); break;
	case 2: map_load_tiles(); break;
	case 4: map_load_sprite_scripts(); break;
	case 5: map_set_sprite_script(num_arg(params, 2), num_arg(params, 3)); break;
	case 6: map_place_sprites(); break;
	case 7: map_set_sprite_state(num_arg(params, 2), num_arg(params, 3)); break;
	case 8: run_sprites_and_redraw(); break;
	case 9: map_exec_sprites(); break;
	case 10:
	case 11: map_draw_tiles(); break;
	case 12: map_set_location_mode(num_arg(params, 2)); break;
	case 13: map_get_location(); break;
	case 14: map_move_sprite(num_arg(params, 2), num_arg(params, 3)); break;
	case 15: map_path_sprite(num_arg(params, 2), num_arg(params, 3), num_arg(params, 4)); break;
	case 16: map_stop_pathing(); break;
	case 17: map_get_pathing(); break;
	case 20: map_rewind_sprite_pos(num_arg(params, 2), num_arg(params, 3)); break;
	case 21: map_skip_pathing(num_arg(params, 2)); break;
	case 24: map_load_pal_2008(str_arg(params, 2), num_arg(params, 3)); break;
	case 25: {
		const char *name = str_arg(params, 2);
		if (num_arg(params, 3) == 0)
			snprintf(last_sheet, sizeof(last_sheet), "%s", name);
		map_load_dat_2008(name, num_arg(params, 3));
		break;
	}
	case 26: {
		char name[96];
		snprintf(name, sizeof(name), "%s", last_sheet);
		char *dot = strrchr(name, '.');
		if (dot)
			*dot = '\0';
		size_t len = strlen(name);
		if (len)
			name[len - 1] = '\0';
		char full[128];
		snprintf(full, sizeof(full), "%s%u.pal", name, num_arg(params, 2));
		map_load_pal_2008(full, 0);
		break;
	}
	default:
		WARNING("kakyuusei2008: Util(6,%u) not implemented", num_arg(params, 1));
		break;
	}
}
