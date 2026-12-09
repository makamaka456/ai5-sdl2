/* Copyright (C) 2026 ai5-sdl2 contributors
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "nulib.h"
#include "nulib/little_endian.h"
#include "ai5/mes.h"

#include "asset.h"
#include "audio.h"
#include "game.h"
#include "gfx.h"
#include "ini.h"
#include "input.h"
#include "memory.h"
#include "vm.h"
#include "vm_private.h"
#include "ai5.h"
#include "encoding.h"
#include "gfx_private.h"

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

void nonomura_backlog_memory_names(bool on);
void nonomura_set_layout(unsigned var4_size, unsigned heap_off, unsigned args_off);
void k8_title_menu(struct param_list *params);
void k8_util_mesw(struct param_list *params);
void k8_util_map(struct param_list *params);
void k8_util_slot(struct param_list *params);
void k8_util_girls(struct param_list *params);
bool k8_util_effects(struct param_list *params);
void k8_effects_update(void);
void k8_mesw_update(void);
void k8_stmt_menu_group(void);
void k8_stmt_defmenu(void);
void nonomura_set_save_dir(const char *dir);
void nonomura_set_flag_size(unsigned size);
void nonomura_set_ax_surface(unsigned i);
void nonomura_use_kakyuusei2008_options(void);
void nonomura_read_save_file(const char *fmt, unsigned no, uint8_t *buf, size_t size);

static void (*nonomura_init_fn)(void);
static void (*nonomura_update_fn)(void);

/*
 * Default hero name "켄타로" (the original's default, also in the patched EXE
 * at 0x47d894 for the unused CName screen 0x437b20). The name field is at
 * heap + 2880 = 0x2fe0 (NAME.MES var16[0]), 11 bytes.
 *  - The Korean patch starts a new game with an empty name (Wine: empty box):
 *    fill it in when NAME.MES starts (its first statement is System[10]).
 *  - The saves shipped with the game (FLAG05/FLAG08, written by the unused
 *    developer script FLAGINI.MES) hold the untranslated Japanese default
 *    "けんたろう" in Shift-JIS: replace that exact value in Korean mode.
 */
#define NAME_OFF 0x2fe0
static const char name_kana[] = "\x82\xaf\x82\xf1\x82\xbd\x82\xeb\x82\xa4";
static const char name_ko[] = "\xc4\xcb\xc5\xb8\xb7\xce";

static void k8_default_name(bool fill_empty)
{
	uint8_t *p = memory_raw + NAME_OFF;
	if (!text_encoding_is_cp949())
		return;
	bool kana = !memcmp(p, name_kana, 10) && !p[10];
	if (!kana && !(fill_empty && !p[0]))
		return;
	memset(p, 0, 11);
	memcpy(p, name_ko, 6);
}

/*
 * System[10](mode[, color]) = show the back buffer. AI5WIN.exe 0x42a860 calls
 * the present function 0x42a8b0(mode, color, fill) with fill = 1 whenever the
 * script gives two or more parameters (a third one is not read; the
 * parameter count at +0x4bbf4 is the same one System[12] 0x42b040 tests),
 * else with color 0 and no fill. Modes 0 and 1 fill with the color, mode 2
 * never does.
 * nonomura_present fills only for mode 0 with two parameters (or a nonzero
 * third one), so LIBLARY sub 28(1) "hide the screen" = [10](1,0) faded to the
 * back buffer, which still held the screen before the last [10] (the girl who
 * had just faded out), instead of to black: she came back for a moment
 * between two scenes (phone recordings, 2026-12-08).
 */
/*
 * System.function[12](n) (AI5WIN.exe 0x42b040 -> 0x42b070 -> 0x43e910): the
 * wait counts ticks of the script timer thread (0x43ea00, one tick every
 * 15 ms) up to n / 3, so a wait is about 5n ms, not n ms as in Nonomura
 * Byouin (the ELF logo in START.MES runs its .ax during [12](1200) = 6 s).
 * Shift skips it (the original), Ctrl too (the launcher's skip button).
 * Without an argument it waits for a click (Nonomura's handler).
 */
static void (*nonomura_wait_fn)(struct param_list *params);
static void kakyuusei2008_wait(struct param_list *params)
{
	if (params->nr_params == 0) {
		nonomura_wait_fn(params);
		return;
	}
	unsigned ticks = vm_expr_param(params, 0) / 3;
	vm_timer_t timer = vm_timer_create();
	vm_timer_t target = timer + ticks * 15;
	while (timer < target && !input_down(INPUT_CTRL) && !input_down(INPUT_SHIFT)) {
		vm_peek();
		vm_timer_tick(&timer, min(target - timer, 8));
	}
}

static void (*nonomura_sys10_fn)(struct param_list *params);
static void kakyuusei2008_sys10(struct param_list *params)
{
	if (!strcasecmp(mem_mes_name(), "NAME.MES"))
		k8_default_name(true);
	if (params->nr_params >= 2) {
		uint32_t mode = params->params[0].type == MES_PARAM_EXPRESSION
			? params->params[0].val : 0;
		if (params->nr_params < 3)
			params->nr_params = 3;
		params->params[2].type = MES_PARAM_EXPRESSION;
		params->params[2].val = mode <= 1;
	}
	nonomura_sys10_fn(params);
}

/*
 * Voice archives (AI5WIN.exe 0x409161): names starting with 'm' come from
 * tina1.arc when INI [Voice] TINA is not 0 (the default 1), else from
 * tina2.arc; the others from voice.arc (the INI's archive).
 */
bool asset_set_voice2_archive(const char *name);
static void k8_voice_archives(void)
{
	const char *t = config_ini_get("Voice", "TINA");
	asset_set_voice2_archive(!t || atoi(t) ? "ELFIMAGE/tina1.arc" : "ELFIMAGE/tina2.arc");
}

/*
 * System.function[7] (voice). The scripts only queue the voice with mode 2;
 * the message window starts it when its wait begins (AI5WIN.exe 0x434b66:
 * System[7](3)), so the queue lives here, not in nonomura.c. The other modes
 * (0 play now, 1 stop, 4 playing?) are those of Nonomura Byouin.
 */
void k8_kr_picture(const char *name, unsigned dst);
static void (*nonomura_load_image_fn)(struct param_list *params);
static void kakyuusei2008_load_image(struct param_list *params)
{
	nonomura_load_image_fn(params);
	if (params->nr_params > 0 && params->params[0].type == MES_PARAM_STRING)
		k8_kr_picture(params->params[0].str, mem_get_sysvar16(mes_sysvar16_dst_surface));
}

static void (*nonomura_voice_fn)(struct param_list *params);
static char voice_queued[STRING_PARAM_SIZE];
static bool voice_pending;

/*
 * The voice of each message is kept at the tail of its backlog entry
 * (VOICE_TAIL .. +23) so that replay mode can play it again (the ▷ button).
 */
#define VOICE_TAIL (MEMORY_BACKLOG_DATA_SIZE - 24)
uint8_t *nonomura_backlog_newest(unsigned *index);
uint8_t *nonomura_backlog_data(unsigned i);

static void voice_play_file(const char *name)
{
	const char *on = config_ini_get("Voice", "IsVoice");
	if (on && !atoi(on))
		return;
	const char *v = config_ini_get("Voice", "Volume");
	int n = v ? atoi(v) : 10;
	audio_voice_stop(0);
	audio_set_volume(AUDIO_CH_VOICE0, n >= 10 ? AUDIO_VOLUME_MAX : n <= 0 ? AUDIO_VOLUME_MIN
			: (int)(2000.f * log10f((float)n / 10)));
	audio_voice_play(name, 0);
}

// replay mode: play the voice kept with backlog entry i again
void k8_voice_replay(unsigned i)
{
	uint8_t *e = nonomura_backlog_data(i);
	if (getenv("K8_DEBUG_MES"))
		NOTICE("voice replay of entry %u: '%s'", i, e ? (const char *)e + VOICE_TAIL : "");
	if (e && e[VOICE_TAIL])
		voice_play_file((const char *)e + VOICE_TAIL);
}

bool k8_voice_play_pending(void)
{
	// the voice name goes into the newest backlog entry (empty if none)
	unsigned idx;
	uint8_t *e = nonomura_backlog_newest(&idx);
	memset(e + VOICE_TAIL, 0, 24);
	if (voice_pending && strlen(voice_queued) < 24 && strlen((char *)e + 1) < VOICE_TAIL - 4)
		strcpy((char *)e + VOICE_TAIL, voice_queued);
	if (getenv("K8_DEBUG_MES"))
		NOTICE("voice kept in entry %u: '%s' text '%.20s'", idx, (char *)e + VOICE_TAIL, (char *)e + 1);
	if (!(mem_get_sysvar16(mes_sysvar16_flags) & 0x100) || !voice_pending)
		return false;
	voice_pending = false;
	audio_voice_stop(0);
	const char *on = config_ini_get("Voice", "IsVoice");
	if (on && !atoi(on))
		return false;
	voice_play_file(voice_queued);
	return true;
}

static void kakyuusei2008_voice(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 1:
		voice_pending = false;
		break;
	case 2:
		snprintf(voice_queued, sizeof(voice_queued), "%s", vm_string_param(params, 1));
		voice_pending = true;
		return;
	case 3:
		k8_voice_play_pending();
		return;
	case 5:
		mem_set_var32(18, voice_pending);
		return;
	}
	nonomura_voice_fn(params);
}

static void kakyuusei2008_update(void)
{
	k8_voice_archives();
	// the girls' memory scenes (SCENE_*.MES, started from the title without
	// a loaded game) print the hero's name from an empty field otherwise
	k8_default_name(!strncasecmp(mem_mes_name(), "SCENE_", 6));
	// test: K8_DEBUG_VOICE=1 turns the voices on (a direct start skips the
	// script that sets System.flags & 0x100)
	if (getenv("K8_DEBUG_VOICE"))
		mem_set_sysvar16(mes_sysvar16_flags, mem_get_sysvar16(mes_sysvar16_flags) | 0x100);
	// test: K8_DEBUG_PICDUMP="smp1koma.mmo:9:/tmp/out.bmp" loads that picture
	// into the surface like the script does (so the Korean patches apply),
	// saves the surface as a BMP file and ends the game
	const char *dump = getenv("K8_DEBUG_PICDUMP");
	if (dump) {
		char name[64], path[256];
		unsigned surf;
		if (sscanf(dump, "%63[^:]:%u:%255s", name, &surf, path) == 3) {
			struct param_list params = { .nr_params = 1 };
			params.params[0].type = MES_PARAM_STRING;
			snprintf(params.params[0].str, sizeof(params.params[0].str), "%s", name);
			mem_set_sysvar16(mes_sysvar16_dst_surface, surf);
			kakyuusei2008_load_image(&params);
			SDL_SaveBMP(gfx_get_surface(surf), path);
		}
		exit(0);
	}
	nonomura_update_fn();
	k8_effects_update();
	k8_mesw_update();
}
static void (*nonomura_mem_init_fn)(void);
static void (*nonomura_util_fn)(struct param_list *params);
static void (*nonomura_savedata_fn)(struct param_list *params);

#define FLAG_SIZE 0x3000
#define VAR16_OFF 0x2084
#define VAR32_OFF 0x20ec

/*
 * System.function[4] (AI5WIN.exe vtable 0x47dff4 +0x1c, 0x4293a0).
 * (13, slot, "letters"): read save slot FLAG<slot> into a scratch buffer and
 * copy single variables from it (0x4298d5): "X" -> var16[X - 'A'],
 * "_X" -> var32[X - 'A']. The title uses "HTE": var16[7] = month*100+day,
 * var16[19] = hour*100+minute, var16[4] = weekday of the in-game clock.
 */
static void kakyuusei2008_savedata(struct param_list *params)
{
	if (vm_expr_param(params, 0) != 13) {
		nonomura_savedata_fn(params);
		return;
	}
	unsigned slot = vm_expr_param(params, 1);
	const char *s = params->nr_params > 2 && params->params[2].type == MES_PARAM_STRING
		? params->params[2].str : "";
	uint8_t *buf = xcalloc(1, FLAG_SIZE);
	nonomura_read_save_file("FLAG%02u", slot, buf, FLAG_SIZE);
	for (; *s; s++) {
		if (*s == '_' && s[1] >= 'A' && s[1] <= 'Z') {
			s++;
			mem_set_var32(*s - 'A', le_get32(buf, VAR32_OFF + (*s - 'A') * 4));
		} else if (*s >= 'A' && *s <= 'Z') {
			mem_set_var16(*s - 'A', le_get16(buf, VAR16_OFF + (*s - 'A') * 2));
		} else {
			break;
		}
	}
	free(buf);
}

/*
 * AI5WIN.exe 0x407c70: var4 is 0x2000 bytes like Hana to Hebi, so var16 is at
 * 0x2084, System.var16 at 0x20b8 (the scripts use up to System.var16[299]),
 * the heap (sysvar16[0]) at 0x24a0. [DispEffect] IsPlay: 2 turns the screen
 * effects (flag 0x2000) off, any other value leaves them on.
 */
static void kakyuusei2008_mem_init(void)
{
	nonomura_set_layout(0x2000, 0x24a0, 0x4000);
	nonomura_set_save_dir("ELFIMAGE/save");
	nonomura_set_flag_size(FLAG_SIZE);
	nonomura_set_ax_surface(8);
	nonomura_backlog_memory_names(true);
	nonomura_use_kakyuusei2008_options();
	nonomura_mem_init_fn();
	uint16_t flags = mem_get_sysvar16(mes_sysvar16_flags) | 0x2000;
	const char *play = config_ini_get("DispEffect", "IsPlay");
	if (play && atoi(play) == 2)
		flags &= ~0x2000;
	mem_set_sysvar16(mes_sysvar16_flags, flags);
}

/*
 * Work areas (AI5WIN.exe 0x407c70 sets sysvar32[1..7] to separate buffers).
 * The scripts load the map at ccd_offset: MPC at +0, CCD at +0xfa00, EVE at
 * +0xfa00+17000; unset (0) they would overwrite the running script.
 */
static void (*nonomura_mem_restore_fn)(void);

static void kakyuusei2008_mem_restore(void)
{
	nonomura_mem_restore_fn();
	mem_set_sysvar32(mes_sysvar32_ccd_offset, 0x480000);
	mem_set_sysvar32(mes_sysvar32_eve_offset, 0x4c0000);
	mem_set_sysvar32(mes_sysvar32_a6_offset, 0x4e0000);
	mem_set_sysvar32(mes_sysvar32_map_data, offsetof(struct memory, map_data));
	// test: K8_DEBUG_VOICE=1 turns the voices on (a direct start skips the
	// script that sets System.flags & 0x100)
	// test: K8_DEBUG_VAR16="12:9000,7:301" sets var16 values (12 = money / 100)
	for (const char *e = getenv("K8_DEBUG_VAR16"); e && *e; ) {
		unsigned i = strtoul(e, (char**)&e, 10), v = 0;
		if (*e == ':')
			v = strtoul(e + 1, (char**)&e, 10);
		if (i < 26)
			mem_set_var16(i, v);
		while (*e && *e != ',')
			e++;
		if (*e == ',')
			e++;
	}
	// test: K8_DEBUG_VAR4="104:1,1545:1" sets var4 bytes, K8_DEBUG_SYSVAR16="200:120"
	// sets System.var16 values (the girls' affection is System.var16[200..212])
	for (int pass = 0; pass < 2; pass++) {
		for (const char *e = getenv(pass ? "K8_DEBUG_SYSVAR16" : "K8_DEBUG_VAR4"); e && *e; ) {
			unsigned i = strtoul(e, (char**)&e, 10), v = 0;
			if (*e == ':')
				v = strtoul(e + 1, (char**)&e, 10);
			if (pass)
				mem_set_sysvar16(i, v);
			else
				mem_set_var4(i, v);
			while (*e && *e != ',')
				e++;
			if (*e == ',')
				e++;
		}
	}
}

static void kakyuusei2008_init(void)
{
	// sound effects have their own archive (se.arc), unlike Nonomura Byouin
	asset_effect_is_bgm = false;
	nonomura_init_fn();
	k8_voice_archives();
}

/*
 * Util dispatch (AI5WIN.exe 0x4144e0). Screens made by the EXE itself are
 * handled here, the rest goes to the Nonomura Byouin handler for now.
 */
static void kakyuusei2008_util(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 1: k8_util_mesw(params); break;
	case 6: k8_util_map(params); break;
	case 1000: k8_title_menu(params); break;
	case 1200: k8_util_slot(params); break;
	case 1210: k8_util_girls(params); break;
	case 1100:
		// AI5WIN.exe 0x4162e0 / 0x416540: show surface p2 (640x400) on the
		// screen with an 8x8 dissolve (simplified)
		gfx_copy_progressive(0, 0, 640, 400, vm_expr_param(params, 2), 0, 0, 0);
		break;
	default:
		if (!k8_util_effects(params))
			nonomura_util_fn(params);
		break;
	}
}

__attribute__((constructor))
static void kakyuusei2008_register(void)
{
	game_kakyuusei2008 = game_nonomura;
	struct game *g = &game_kakyuusei2008;
	g->id = GAME_KAKYUUSEI2008;
	// the game is 640x400 (the original window is 640x480 with 40px black bars)
	g->view.w = 640;
	g->view.h = 400;
	nonomura_init_fn = game_nonomura.init;
	g->init = kakyuusei2008_init;
	nonomura_update_fn = game_nonomura.update;
	g->update = kakyuusei2008_update;
	nonomura_mem_init_fn = game_nonomura.mem_init;
	g->mem_init = kakyuusei2008_mem_init;
	nonomura_mem_restore_fn = game_nonomura.mem_restore;
	g->mem_restore = kakyuusei2008_mem_restore;
	nonomura_load_image_fn = game_nonomura.sys[9];
	g->sys[9] = kakyuusei2008_load_image;
	nonomura_voice_fn = game_nonomura.sys[7];
	g->sys[7] = kakyuusei2008_voice;
	nonomura_wait_fn = game_nonomura.sys[12];
	g->sys[12] = kakyuusei2008_wait;
	nonomura_sys10_fn = game_nonomura.sys[10];
	g->sys[10] = kakyuusei2008_sys10;
	g->var4_size = 0x2000;
	g->mem16_size = 0x4000 + VM_MAX_ARGS * 4;
	nonomura_util_fn = game_nonomura.util[0];
	nonomura_savedata_fn = game_nonomura.sys[4];
	g->sys[4] = kakyuusei2008_savedata;
	for (unsigned i = 0; i < GAME_MAX_UTIL; i++)
		g->util[i] = kakyuusei2008_util;
	// menu groups: OP_0x1B(n) starts list n, defmenu adds to it
	g->stmt_op[0x1b] = k8_stmt_menu_group;
	g->stmt_op[0x10] = k8_stmt_defmenu;

	// the animation sheets (*AN.MMO, up to 2016x864 / 640x1800), the title
	// menu parts (menu.mmo 672x1024) and the name entry parts are bigger
	// than Nonomura Byouin's
	// (surface 3 holds albump.mmo, the CG mode album, 656x504)
	if (g->surface_sizes[3].w < 656)
		g->surface_sizes[3].w = 656;
	if (g->surface_sizes[3].h < 504)
		g->surface_sizes[3].h = 504;
	for (unsigned i = 0; i < 20; i++) {
		if (g->surface_sizes[i].w && (i == 1 || i == 8 || i == 9)) {
			g->surface_sizes[i].w = 2048;
			g->surface_sizes[i].h = 1800;
		}
	}
}
