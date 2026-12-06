/* Copyright (C) 2026 ai5-sdl2 Korean port contributors
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, see <http://gnu.org/licenses/>.
 */

/*
 * 花と蛇 (Hana to Hebi, elf 2005) -- work in progress.
 *
 * Uses the Nonomura Byouin (2003) script format: MES files start with an
 * address table, subroutines are defined in LIBLARY.LIB, and there are
 * procedure arguments (arg[n]). Only the 2D mode (HH2D.exe) is targeted.
 */

#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <sys/stat.h>

#include "nulib.h"
#include "nulib/little_endian.h"
#include "nulib/file.h"
#include "savedata.h"
#include "ai5/arc.h"
#include "ai5/a6.h"
#include "ai5/cg.h"
#include "ai5/game.h"
#include "ai5/mes.h"

#include "ai5.h"
#include "asset.h"
#include "audio.h"
#include "encoding.h"
#include "game.h"
#include "gfx.h"
#include "gfx_private.h"
#include "memory.h"
#include "sys.h"
#include "vm.h"
#include "input.h"
#include "menu.h"
#include "cursor.h"
#include "vm_private.h"
#ifdef HAVE_FFMPEG
#include "movie.h"
#endif
#include "hanahebi_dic.h"

/*
 * Load a CG as a private copy. asset_cg_load() returns a CG shared with the
 * CG cache, which must not be modified (we shift positions and edit alpha).
 */
static struct cg *hh_cg_load(const char *name)
{
	struct cg *shared = asset_cg_load(name);
	if (!shared)
		return NULL;
	struct cg *cg;
	if (shared->palette) {
		cg = shared; // indexed CGs are not modified
		return cg;
	}
	cg = cg_alloc_direct(shared->metrics.w, shared->metrics.h);
	cg->metrics = shared->metrics;
	memcpy(cg->pixels, shared->pixels, shared->metrics.w * shared->metrics.h * 4);
	cg_free(shared);
	return cg;
}

// mem16 layout (from HH2D.exe)
#define MES_NAME_SIZE 0x80
#define VAR4_SIZE     0x2000
#define VAR4_OFF      MES_NAME_SIZE              // 0x0080
#define SV16_PTR_OFF  (VAR4_OFF + VAR4_SIZE)     // 0x2080
#define VAR16_OFF     (SV16_PTR_OFF + 4)         // 0x2084
#define SYSVAR16_OFF  (VAR16_OFF + 26 * 2)       // 0x20b8
#define VAR32_OFF     (SYSVAR16_OFF + 26 * 2)    // 0x20ec
#define SYSVAR32_OFF  (VAR32_OFF + 26 * 4)       // 0x2154
#define HEAP_OFF      (SYSVAR32_OFF + 26 * 4)    // 0x21bc
#define ARGS_OFF      0x4000
#define MEM16_SIZE    (ARGS_OFF + VM_MAX_ARGS * 4)
_Static_assert(SYSVAR16_OFF == 0x20b8);
_Static_assert(SYSVAR32_OFF == 0x2154);
_Static_assert(MEM16_SIZE <= MEMORY_MEM16_MAX_SIZE);

static uint32_t param_or(struct param_list *params, unsigned i, uint32_t def)
{
	if (i >= params->nr_params || params->params[i].type != MES_PARAM_EXPRESSION)
		return def;
	return params->params[i].val;
}

/*
 * A name parameter. Scripts pass "" plus a memory address (e.g. System.cg_offset,
 * filled by System.function[24](6)) when the name comes from a screen record.
 */
static const char *name_param(struct param_list *params, unsigned i, unsigned ptr_i)
{
	const char *s = "";
	if (i < params->nr_params && params->params[i].type == MES_PARAM_STRING)
		s = params->params[i].str;
	if (s[0] || ptr_i >= params->nr_params
			|| params->params[ptr_i].type != MES_PARAM_EXPRESSION)
		return s;
	uint32_t off = params->params[ptr_i].val;
	if (off >= sizeof(struct memory) - 32)
		return s;
	return (const char*)memory_raw + off;
}

// results of system calls are returned in var32[18] (mem16 + 0x2134)
static void set_result(uint32_t v)
{
	mem_set_var32(18, v);
}

// log each unknown system call once per distinct (function, first param)
static void log_unimplemented(const char *what, unsigned no, struct param_list *params)
{
	// log each distinct (what, no, first param) only once
	static uint32_t seen[1024];
	static unsigned nr_seen = 0;
	unsigned first = (params->nr_params && params->params[0].type == MES_PARAM_EXPRESSION)
		? params->params[0].val : 0xffff;
	uint32_t key = (what[0] << 24) ^ (no << 12) ^ (first & 0xfff);
	for (unsigned i = 0; i < nr_seen; i++) {
		if (seen[i] == key)
			return;
	}
	if (nr_seen < 1024)
		seen[nr_seen++] = key;
	string s = string_new("");
	for (unsigned i = 0; i < params->nr_params; i++) {
		if (i)
			s = string_concat_cstring(s, ",");
		if (params->params[i].type == MES_PARAM_STRING)
			s = string_concat_fmt(s, "\"%s\"", params->params[i].str);
		else
			s = string_concat_fmt(s, "%u", params->params[i].val);
	}
	WARNING("hanahebi: %s[%u](%s) not implemented", what, no, s);
	string_free(s);
}

static void msgwin_show(void);
static void msgwin_hide(void);
static void util_save_screen(unsigned mode);
static void util_system_menu(void);
static void util_free_training(struct param_list *params);
static void msgwin_compose(void);
static bool msgwin_visible;
static int msgwin_icon_state;
static void apply_volume(enum audio_channel ch, const char *section);
static bool setting_enabled(const char *section, const char *key);
static void util_minigame1(struct param_list *params);
static void util_minigame2(struct param_list *params);
static bool confirm(const char *question);
static void dic_popup(unsigned i);

#define MSGWIN_SURFACE 9
#define MSGWIN_Y       352
#define MSGWIN_H       128

/*
 * Dictionary words in the message window (Util 9000). HH2D.exe finds them
 * while drawing: a text statement that is exactly a dictionary word becomes
 * clickable. We do the same with the Korean words (hanahebi_dic.h).
 *   (9000, 0) clear, (9000, 1, x, y) -> var16[10] = 0x100 + word or 0xffff,
 *   (9000, 2, id, state) highlight on/off, (9000, 3, id) explanation popup.
 */
#define DIC_MAX_WORDS 16
#define DIC_MAX_CHARS 24
static struct {
	unsigned idx;
	unsigned nr;
	SDL_Rect r[DIC_MAX_CHARS];
} dic_words[DIC_MAX_WORDS];
static unsigned dic_nr_words;
static int dic_hover = -1;

static int dic_lookup(const char *utf8)
{
	if (*utf8 == ' ')
		utf8++;
	size_t len = strlen(utf8);
	if (!len)
		return -1;
	for (unsigned i = 0; i < HH_DIC_COUNT; i++) {
		const char *m = hh_dic[i].match;
		while (*m) {
			const char *end = strchr(m, '|');
			size_t n = end ? (size_t)(end - m) : strlen(m);
			bool prefix = n > 0 && m[n - 1] == '*';
			size_t wn = prefix ? n - 1 : n;
			if (wn && (prefix ? (len >= wn && !strncmp(utf8, m, wn)) : (len == wn && !strncmp(utf8, m, wn))))
				return i;
			if (!end)
				break;
			m = end + 1;
		}
	}
	return -1;
}

static void msgwin_draw_dic(SDL_Surface *ov, bool behind)
{
	for (unsigned w = 0; w < dic_nr_words; w++) {
		bool hot = (int)w == dic_hover;
		for (unsigned c = 0; c < dic_words[w].nr; c++) {
			SDL_Rect r = dic_words[w].r[c];
			r.y += MSGWIN_Y;
			if (behind) {
				// highlight goes under the text
				if (hot)
					SDL_CALL(SDL_FillRect, ov, &r, SDL_MapRGBA(ov->format, 50, 90, 200, 200));
				continue;
			}
			SDL_Rect u = { r.x, r.y + r.h - 1, r.w, 2 };
			SDL_CALL(SDL_FillRect, ov, &u, SDL_MapRGBA(ov->format, 120, 180, 255, 230));
		}
	}
}

static void util_scroll(struct param_list *params);
static void util_room(struct param_list *params);
static void util_ending_mode(unsigned last_tab);
static void util_scene_mode(unsigned last_tab);
static void util_cg_mode(void);
static void util_music_mode(unsigned current);
static void util_title_menu(unsigned menu);
static void util_backlog_view(void);
static void bl_add_text(const char *text);
static void work_text(int x, int y, const char *text);

/*
 * System.function[3]: .ax animations (HH2D.exe 0x41b170.. class, vtable 0x4a9940).
 *   .ax file (loaded into file_data with [8](0,"x.ax",off)):
 *     u32 offset[10][32] (stream bytecode, relative to file start),
 *     draw table at 0x500: {u32 type, sx, sy, w, h, dx, dy} (0x1c bytes)
 *   bytecode: 0 nop, 1 n wait n ticks, 2 n stall n, 3 restart, 4/0xff end,
 *     5 n/6 loop, 7 n/8 loop2, else u32 draw index.
 *   draw types: 0 copy from surface 7, 1 masked (0xff00) from surface 1,
 *     2 nothing, 3 copy from surface 1; always onto surface 0 (the screen).
 *   (0, g, s, off, obj) load, (1, g, s) run, (2) stop after wait, (3) end,
 *   (4, g, s) run and wait until done, (6) step, (7) end all, (8) stop all,
 *   (9) paused -> running, (10) wait for all.
 * Scripts only use 0+4 (door/tanuki/ef animations), 7, 8 and 9, so we
 * play streams blocking; nothing keeps running in the background.
 */
#define AX_STREAMS (10 * 32)
static struct {
	uint32_t file;   // offset of the .ax file in file_data
	uint32_t code;   // offset of the bytecode
	unsigned state, ip, wait, stall;
	unsigned loop_ip, loop_n, loop_n0, loop2_ip, loop2_n, loop2_n0;
} ax[AX_STREAMS];

static uint32_t ax_u32(uint32_t off)
{
	return off + 4 <= MEMORY_FILE_DATA_SIZE ? le_get32(memory.file_data, off) : 0xffffffff;
}

static void ax_draw(unsigned i, uint32_t idx)
{
	uint32_t e = ax[i].file + 0x500 + idx * 0x1c;
	if (e + 0x1c > MEMORY_FILE_DATA_SIZE)
		return;
	uint32_t type = ax_u32(e), sx = ax_u32(e + 4), sy = ax_u32(e + 8), w = ax_u32(e + 12),
		 h = ax_u32(e + 16), dx = ax_u32(e + 20), dy = ax_u32(e + 24);
	switch (type) {
	case 0: gfx_copy(sx, sy, w, h, 7, dx, dy, 0); break;
	case 1: gfx_copy_masked(sx, sy, w, h, 1, dx, dy, 0, 0x00ff00); break;
	case 2: return;
	default: gfx_copy(sx, sy, w, h, 1, dx, dy, 0); break;
	}
	gfx_dirty(0, dx, dy, w, h);
}

// one tick of a stream (HH2D.exe 0x41b3b0)
static void ax_step(unsigned i)
{
	if (ax[i].stall) {
		ax[i].stall--;
		return;
	}
	if (ax[i].wait) {
		if (ax[i].state == 1)
			ax[i].state = 0xff;
		else if (ax[i].state == 3)
			ax[i].state = 4;
		ax[i].wait--;
		return;
	}
	uint32_t at = ax[i].code + ax[i].ip;
	if (at >= MEMORY_FILE_DATA_SIZE) {
		ax[i].state = 0xff;
		return;
	}
	uint8_t op = memory.file_data[at];
	ax[i].ip++;
	switch (op) {
	case 0: break;
	case 1:
		if (ax[i].state == 1)
			ax[i].state = 0xff;
		else if (ax[i].state == 3)
			ax[i].state = 4;
		ax[i].wait = ax_u32(at + 1);
		ax[i].ip += 4;
		break;
	case 2: ax[i].stall = ax_u32(at + 1); ax[i].ip += 4; break;
	case 3: ax[i].ip = 0; break;
	case 4: case 0xff: ax[i].state = 0xff; break;
	case 5:
		ax[i].loop_n = ax[i].loop_n0 = ax_u32(at + 1);
		ax[i].ip += 4;
		ax[i].loop_ip = ax[i].ip;
		break;
	case 6:
		if (ax[i].loop_n0 == 0 || --ax[i].loop_n != 0)
			ax[i].ip = ax[i].loop_ip;
		break;
	case 7:
		ax[i].loop2_n = ax[i].loop2_n0 = ax_u32(at + 1);
		ax[i].ip += 4;
		ax[i].loop2_ip = ax[i].ip;
		break;
	case 8:
		if (ax[i].loop2_n0 == 0 || --ax[i].loop2_n != 0)
			ax[i].ip = ax[i].loop2_ip;
		break;
	default:
		ax[i].ip += 4;
		ax_draw(i, ax_u32(at + 1));
		break;
	}
}

static void ax_run(unsigned i)
{
	ax[i].state = 0;
	uint32_t last = vm_get_ticks();
	unsigned guard = 0;
	while (ax[i].state != 0xff && ax[i].state != 4 && guard++ < 100000) {
		bool fast = input_down(INPUT_CTRL);
		// one tick per 16ms (60 per second); Ctrl runs it through
		uint32_t now = vm_get_ticks();
		unsigned n = fast ? 1000 : (now - last) / 16;
		if (n) {
			last = now;
			while (n-- && ax[i].state != 0xff && ax[i].state != 4)
				ax_step(i);
		}
		vm_peek();
		vm_delay(4);
	}
	ax[i].state = 0xff;
}

static void hanahebi_ax(struct param_list *params)
{
	unsigned g = param_or(params, 1, 0), s = param_or(params, 2, 0);
	unsigned i = (g * 32 + s) % AX_STREAMS;
	switch (vm_expr_param(params, 0)) {
	case 0: {
		uint32_t off = param_or(params, 3, 0);
		memset(&ax[i], 0, sizeof(ax[i]));
		ax[i].file = off;
		ax[i].code = off + ax_u32(off + i * 4);
		ax[i].state = 0xff;
		break;
	}
	case 1: case 4: case 5:
		if (ax[i].code)
			ax_run(i);
		break;
	case 2: case 3:
		ax[i].state = 0xff;
		break;
	case 6: case 9: case 10:
		break;
	case 7: case 8:
		for (unsigned k = 0; k < AX_STREAMS; k++)
			ax[k].state = 0xff;
		break;
	default:
		log_unimplemented("System.function", 3, params);
	}
}

/*
 * System.function[28](2): only after system menu code 3 / replay menu code 1,
 * which our menus do not offer (HH2D.exe: VM vtable +0x74, not identified).
 */
static void hanahebi_sys28(struct param_list *params)
{
	if (vm_expr_param(params, 0) != 2)
		log_unimplemented("System.function", 28, params);
}

/*
 * Character sprites (Util 50, HH2D.exe 0x429xxx/0x42axxx).
 * Three slots: 0 = center, 1 = left (-160px), 2 = right (+160px).
 * Sprites are 32-bit CGs with alpha, drawn over the background in surface 1.
 */
#define NR_CHAR_SLOTS 3
#define BACK_SURFACE  15
#define PREV_SURFACE  16
#define WORK_SURFACE  17
#define FADE_SURFACE  18
// each slot has a body sprite and an optional expression (face) sprite
static struct cg *char_cg[NR_CHAR_SLOTS];
static struct cg *char_face[NR_CHAR_SLOTS];

static void char_unload_face(unsigned slot)
{
	if (slot < NR_CHAR_SLOTS && char_face[slot]) {
		cg_free(char_face[slot]);
		char_face[slot] = NULL;
	}
}

static void char_unload(unsigned slot)
{
	if (slot < NR_CHAR_SLOTS && char_cg[slot]) {
		cg_free(char_cg[slot]);
		char_cg[slot] = NULL;
	}
	char_unload_face(slot);
}

static struct cg *char_load_cg(const char *name, unsigned slot)
{
	if (slot >= NR_CHAR_SLOTS) {
		WARNING("Invalid character slot: %u", slot);
		return NULL;
	}
	struct cg *cg = hh_cg_load(name);
	if (!cg) {
		WARNING("Failed to load character CG \"%s\"", name);
		return NULL;
	}
	// expression pictures have no alpha: pure green (the mask color the
	// scripts use for them, System.var32[9] = 0xff00) is transparent
	if (cg->metrics.bpp != 32) {
		uint8_t *p = cg->pixels;
		for (unsigned i = 0; i < cg->metrics.w * cg->metrics.h; i++, p += 4) {
			if (p[0] == 0 && p[1] == 0xff && p[2] == 0)
				p[3] = 0;
		}
	}
	if (slot == 1)
		cg->metrics.x -= 160;
	else if (slot == 2)
		cg->metrics.x += 160;
	return cg;
}

static void char_load(const char *name, unsigned slot)
{
	struct cg *cg = char_load_cg(name, slot);
	if (!cg)
		return;
	char_unload(slot);
	char_cg[slot] = cg;
	mem_set_sysvar16(mes_sysvar16_cg_x, cg->metrics.x);
	mem_set_sysvar16(mes_sysvar16_cg_y, cg->metrics.y);
	mem_set_sysvar16(mes_sysvar16_cg_w, cg->metrics.w);
	mem_set_sysvar16(mes_sysvar16_cg_h, cg->metrics.h);
}

// crossfade the screen to the contents of `src`
static void crossfade_to(unsigned src)
{
	unsigned step = mem_get_var16(5);
	if (!step || step >= 64) {
		gfx_copy(0, 0, 640, 480, src, 0, 0, 0);
		return;
	}
	gfx_copy(0, 0, 640, 480, 0, 0, 0, FADE_SURFACE);
	vm_timer_t timer = vm_timer_create();
	for (unsigned a = step; a < 256; a += step) {
		if (input_down(INPUT_CTRL))
			break;
		gfx_copy(0, 0, 640, 480, FADE_SURFACE, 0, 0, 0);
		gfx_blend(0, 0, 640, 480, src, 0, 0, 0, a);
		vm_peek();
		vm_timer_tick(&timer, 16);
	}
	gfx_copy(0, 0, 640, 480, src, 0, 0, 0);
}

// redraw background (surface 1) + all characters, then show it
static void char_present(bool fade)
{
	gfx_copy(0, 0, 640, 480, 1, 0, 0, WORK_SURFACE);
	for (unsigned i = 0; i < NR_CHAR_SLOTS; i++) {
		if (char_cg[i])
			gfx_draw_cg(WORK_SURFACE, char_cg[i]);
		if (char_face[i])
			gfx_draw_cg(WORK_SURFACE, char_face[i]);
	}
	if (fade)
		crossfade_to(WORK_SURFACE);
	else
		gfx_copy(0, 0, 640, 480, WORK_SURFACE, 0, 0, 0);
	// keep the 2D back buffer in step: transitions (Util 2001) show it,
	// e.g. right after a load redraws the characters (LIBLARY sub 121)
	gfx_copy(0, 0, 640, 480, WORK_SURFACE, 0, 0, BACK_SURFACE);
}

static bool char_any(void)
{
	for (unsigned i = 0; i < NR_CHAR_SLOTS; i++) {
		if (char_cg[i])
			return true;
	}
	return false;
}

static void util_characters(struct param_list *params)
{
	unsigned op = param_or(params, 1, 0);
	if (getenv("AI5_LOG_CHARS") && (op == 1 || op == 18))
		NOTICE("Util50 %u %s slot %u", op, op == 1 ? name_param(params, 2, 4) : name_param(params, 3, 5),
				param_or(params, op == 1 ? 3 : 4, 0));
	switch (op) {
	case 0: // remove all
		for (unsigned i = 0; i < NR_CHAR_SLOTS; i++)
			char_unload(i);
		break;
	case 1: // load (1, name, slot)
		char_load(name_param(params, 2, 4), param_or(params, 3, 0));
		break;
	case 2: // remove (2, slot)
		char_unload(param_or(params, 2, 0));
		break;
	case 3: { // show (3, slot, fade) -- HH2D 0x429da0: background + that
		// slot; with fade = 1 background + all slots, faded in
		unsigned slot = param_or(params, 2, 0);
		if (param_or(params, 3, 0) == 1) {
			char_present(true);
			break;
		}
		gfx_copy(0, 0, 640, 480, 1, 0, 0, WORK_SURFACE);
		if (slot < NR_CHAR_SLOTS && char_cg[slot]) {
			gfx_draw_cg(WORK_SURFACE, char_cg[slot]);
			if (char_face[slot])
				gfx_draw_cg(WORK_SURFACE, char_face[slot]);
		}
		gfx_copy(0, 0, 640, 480, WORK_SURFACE, 0, 0, 0);
		gfx_copy(0, 0, 640, 480, WORK_SURFACE, 0, 0, BACK_SURFACE);
		break;
	}
	case 4: // redraw (4, _, fade)
		char_present(param_or(params, 3, 0) == 1);
		break;
	case 5: // draw the characters with a fade (HH2D 0x429ce0(1))
		char_present(true);
		break;
	case 6: // fade out the characters: the background alone (HH2D
		// 0x429ce0(0) -- the scripts then remove them with (50, 0);
		// FAS020 point 118: the two old men left the screen)
		gfx_copy(0, 0, 640, 480, 1, 0, 0, BACK_SURFACE);
		crossfade_to(BACK_SURFACE);
		break;
	case 8:
	case 9: // show (8, slot, fade)
		char_present(param_or(params, 3, 0) == 1);
		break;
	case 10:
	case 11: // draw the characters (HH2D 0x429a90 draws the slots only:
		// without characters the screen is left as it is)
		if (char_any())
			char_present(false);
		break;
	case 18: { // change expression (18, _, name, slot); only for Util 50 sprites
		unsigned slot = param_or(params, 4, 0);
		if (slot >= NR_CHAR_SLOTS || !char_cg[slot])
			break;
		struct cg *face = char_load_cg(name_param(params, 3, 5), slot);
		if (face) {
			char_unload_face(slot);
			char_face[slot] = face;
			char_present(false);
		}
		break;
	}
	case 12: case 14: case 22: // TODO: lip sync / face animation
		break;
	default:
		log_unimplemented("Util", 50, params);
	}
}

/*
 * Util 51: character sprites drawn onto the background (surface 1).
 *   (0/1, name, slot)  set sprite of slot and draw it
 *   (2, slot)          remove sprite; surface 1 is rebuilt from the clean
 *                      background in surface 2 plus the remaining sprites
 *   (3/4)              forget all sprites (no redraw)
 * The drawn rectangle is returned in var16[23..24] (left, top) and
 * var32[23..24] (right, bottom, inclusive) as in HH2D.exe.
 */
static struct cg *direct_cg[NR_CHAR_SLOTS];

static void direct_redraw(void)
{
	gfx_copy(0, 0, 640, 480, 2, 0, 0, 1);
	for (unsigned i = 0; i < NR_CHAR_SLOTS; i++) {
		if (direct_cg[i])
			gfx_draw_cg(1, direct_cg[i]);
	}
}

static void util_characters_direct(struct param_list *params)
{
	switch (param_or(params, 1, 0)) {
	case 0:
	case 1: {
		unsigned slot = param_or(params, 3, 0);
		struct cg *cg = char_load_cg(name_param(params, 2, 4), slot);
		if (!cg)
			break;
		if (direct_cg[slot]) {
			cg_free(direct_cg[slot]);
			direct_cg[slot] = cg;
			direct_redraw();
		} else {
			direct_cg[slot] = cg;
			gfx_draw_cg(1, cg);
		}
		mem_set_var16(23, cg->metrics.x);
		mem_set_var16(24, cg->metrics.y);
		// HH2D: var32[23..24] = right / bottom edge (inclusive)
		mem_set_var32(23, cg->metrics.x + cg->metrics.w - 1);
		mem_set_var32(24, cg->metrics.y + cg->metrics.h - 1);
		break;
	}
	case 2: {
		// (2, slot): remove one sprite; slot 3 = all of them (HH2D 0x429310).
		// Surface 1 is rebuilt from the background; the removed area is
		// returned in var16[23..24] / var32[23..24]
		unsigned slot = param_or(params, 2, 0);
		int x0 = 0xffff, y0 = 0xffff, x1 = 0, y1 = 0;
		bool any = false;
		for (unsigned i = 0; i < NR_CHAR_SLOTS; i++)
			any |= direct_cg[i] != NULL;
		if (!any)
			break; // the original does nothing without sprites
		for (unsigned i = 0; i < NR_CHAR_SLOTS; i++) {
			if (!direct_cg[i] || (slot != 3 && i != slot))
				continue;
			struct cg *cg = direct_cg[i];
			x0 = min(x0, cg->metrics.x);
			y0 = min(y0, cg->metrics.y);
			x1 = max(x1, cg->metrics.x + (int)cg->metrics.w);
			y1 = max(y1, cg->metrics.y + (int)cg->metrics.h);
			cg_free(cg);
			direct_cg[i] = NULL;
		}
		direct_redraw();
		mem_set_var16(23, x0);
		mem_set_var16(24, y0);
		mem_set_var32(23, x1 - 1);
		mem_set_var32(24, y1 - 1);
		break;
	}
	case 3:
	case 4:
		for (unsigned i = 0; i < NR_CHAR_SLOTS; i++) {
			if (direct_cg[i]) {
				cg_free(direct_cg[i]);
				direct_cg[i] = NULL;
			}
		}
		break;
	default:
		log_unimplemented("Util", 51, params);
	}
}

/*
 * Alpha planes. HH2D.exe surfaces keep an alpha channel (set by 32-bit CGs
 * and copied by graphics op 8). Our surfaces are 24-bit, so the alpha is kept
 * here and used when buttons are shown on the overlay.
 */
#define SURF_W 640
#define SURF_H 480
static uint8_t *alpha_plane[GFX_NR_SURFACES];

static uint8_t *alpha_get(unsigned i)
{
	if (i >= GFX_NR_SURFACES)
		return NULL;
	if (!alpha_plane[i]) {
		alpha_plane[i] = xmalloc(SURF_W * SURF_H);
		memset(alpha_plane[i], 255, SURF_W * SURF_H);
	}
	return alpha_plane[i];
}

static void alpha_clip(int *x, int *y, int *w, int *h)
{
	if (*x < 0) { *w += *x; *x = 0; }
	if (*y < 0) { *h += *y; *y = 0; }
	if (*x + *w > SURF_W) *w = SURF_W - *x;
	if (*y + *h > SURF_H) *h = SURF_H - *y;
}

static void alpha_copy(int sx, int sy, int w, int h, unsigned src, int dx, int dy, unsigned dst)
{
	uint8_t *s = alpha_get(src), *d = alpha_get(dst);
	if (!s || !d || w <= 0 || h <= 0)
		return;
	for (int row = 0; row < h; row++) {
		int ys = sy + row, yd = dy + row;
		if (ys < 0 || ys >= SURF_H || yd < 0 || yd >= SURF_H)
			continue;
		for (int col = 0; col < w; col++) {
			int xs = sx + col, xd = dx + col;
			if (xs < 0 || xs >= SURF_W || xd < 0 || xd >= SURF_W)
				continue;
			d[yd * SURF_W + xd] = s[ys * SURF_W + xs];
		}
	}
}

static void alpha_fill(int x, int y, int w, int h, unsigned i, uint8_t a)
{
	uint8_t *d = alpha_get(i);
	alpha_clip(&x, &y, &w, &h);
	if (!d || w <= 0 || h <= 0)
		return;
	for (int row = 0; row < h; row++)
		memset(d + (y + row) * SURF_W + x, a, w);
}

/*
 * Buttons (Util 200-203): rectangles copied from a surface and shown on top
 * of the screen (overlay 1) until removed. Used by choice menus.
 *   200(x, y, w, h, id)               define button
 *   201(id)                           remove
 *   202(x, y, w, h, src, _, _, id)    set image (from src surface at x,y)
 *   203(id)                           show
 */
#define NR_BUTTONS 32
static struct { bool defined, visible; int x, y, w, h; unsigned src; } buttons[NR_BUTTONS];

static void buttons_redraw(void)
{
	SDL_Surface *ov = gfx_get_overlay(1);
	SDL_CALL(SDL_FillRect, ov, NULL, SDL_MapRGBA(ov->format, 0, 0, 0, 0));
	bool any = false;
	uint32_t mask = mem_get_sysvar32(mes_sysvar32_mask_color);
	for (int i = 0; i < NR_BUTTONS; i++) {
		if (!buttons[i].defined || !buttons[i].visible)
			continue;
		SDL_Surface *src = gfx_get_surface(buttons[i].src);
		uint8_t *alpha = alpha_get(buttons[i].src);
		int x0 = buttons[i].x, y0 = buttons[i].y, w = buttons[i].w, h = buttons[i].h;
		alpha_clip(&x0, &y0, &w, &h);
		SDL_LockSurface(src);
		SDL_LockSurface(ov);
		for (int y = y0; y < y0 + h; y++) {
			uint8_t *sp = (uint8_t*)src->pixels + y * src->pitch + x0 * src->format->BytesPerPixel;
			uint32_t *dp = (uint32_t*)((uint8_t*)ov->pixels + y * ov->pitch) + x0;
			for (int x = x0; x < x0 + w; x++, sp += src->format->BytesPerPixel, dp++) {
				uint32_t px = 0;
				memcpy(&px, sp, src->format->BytesPerPixel);
				uint8_t r, g, b;
				SDL_GetRGB(px, src->format, &r, &g, &b);
				uint8_t a = alpha[y * SURF_W + x];
				uint32_t m = mask;
				if (r == ((m >> 16) & 0xff) && g == ((m >> 8) & 0xff) && b == (m & 0xff))
					a = 0;
				*dp = SDL_MapRGBA(ov->format, r, g, b, a);
			}
		}
		SDL_UnlockSurface(ov);
		SDL_UnlockSurface(src);
		any = true;
	}
	if (any)
		gfx_overlay_enable(1);
	else
		gfx_overlay_disable(1);
	gfx_screen_dirty();
}

static bool util_buttons(unsigned no, struct param_list *params)
{
	unsigned id;
	switch (no) {
	case 200:
		id = param_or(params, 5, 0);
		if (id >= NR_BUTTONS) return true;
		buttons[id].defined = true;
		buttons[id].visible = false;
		buttons[id].x = param_or(params, 1, 0);
		buttons[id].y = param_or(params, 2, 0);
		buttons[id].w = param_or(params, 3, 0);
		buttons[id].h = param_or(params, 4, 0);
		buttons[id].src = 5;
		return true;
	case 201:
		id = param_or(params, 1, 0);
		if (id < NR_BUTTONS && buttons[id].defined) {
			buttons[id].defined = false;
			buttons_redraw();
		}
		return true;
	case 202:
		id = param_or(params, 8, 0);
		if (id >= NR_BUTTONS) return true;
		buttons[id].defined = true;
		buttons[id].x = param_or(params, 1, 0);
		buttons[id].y = param_or(params, 2, 0);
		buttons[id].w = param_or(params, 3, 0);
		buttons[id].h = param_or(params, 4, 0);
		buttons[id].src = param_or(params, 5, 5);
		if (buttons[id].visible)
			buttons_redraw();
		return true;
	case 203:
		id = param_or(params, 1, 0);
		if (id < NR_BUTTONS && buttons[id].defined) {
			buttons[id].visible = true;
			buttons_redraw();
		}
		return true;
	}
	return false;
}

/*
 * Util(2000): choice dialog of the 2D version (HH2D.exe 0x409790 draws it
 * natively with sel.gcc). Entries are the defmenu entries. Result in var16[18]:
 * menu number + 1, or 0 when cancelled (right click -> system menu).
 * Our version draws simple translucent buttons on overlay 2.
 */
#define CHOICE_MAX   32

static const char *utf8_next(const char *s, int *ch)
{
	const uint8_t *p = (const uint8_t*)s;
	if (p[0] < 0x80) { *ch = p[0]; return s + 1; }
	if ((p[0] & 0xe0) == 0xc0 && p[1]) { *ch = ((p[0] & 0x1f) << 6) | (p[1] & 0x3f); return s + 2; }
	if ((p[0] & 0xf0) == 0xe0 && p[1] && p[2]) {
		*ch = ((p[0] & 0x0f) << 12) | ((p[1] & 0x3f) << 6) | (p[2] & 0x3f);
		return s + 3;
	}
	*ch = '?';
	return s + 1;
}

static unsigned text_width(const char *utf8)
{
	unsigned w = 0;
	while (*utf8) {
		int ch;
		utf8 = utf8_next(utf8, &ch);
		w += gfx_text_size_char(ch);
	}
	return w;
}

struct choice_layout {
	unsigned n, cols, rows;
	int x0, y0, w, h, step_x, step_y;
};

static void choice_rect(struct choice_layout *l, unsigned i, SDL_Rect *r)
{
	unsigned col = i / l->rows, row = i % l->rows;
	r->x = l->x0 + col * l->step_x;
	r->y = l->y0 + row * l->step_y;
	r->w = l->w;
	r->h = l->h;
}

/*
 * Buttons from sel.gcc (256x240): 4 rows of 60 px (normal, highlighted,
 * pressed, disabled); a button is [0,108) + n x [216,224) + [224,256) +
 * n x [216,224) + [108,216), like LIBLARY.LIB sub 37 builds them.
 */
static SDL_Surface *sel_parts = NULL;
static bool sel_tried = false;

static SDL_Surface *sel_load(void)
{
	if (sel_tried)
		return sel_parts;
	sel_tried = true;
	struct cg *cg = hh_cg_load("sel.gcc");
	if (!cg || cg->palette || cg->metrics.bpp == 8) {
		if (cg)
			cg_free(cg);
		return NULL;
	}
	SDL_Surface *tmp = SDL_CreateRGBSurfaceWithFormatFrom(cg->pixels, cg->metrics.w,
			cg->metrics.h, 32, cg->metrics.w * 4, SDL_PIXELFORMAT_RGBA32);
	// the CG is placed at y=1 in a 256x240 picture
	sel_parts = SDL_CreateRGBSurfaceWithFormat(0, 256, 240, 32, SDL_PIXELFORMAT_RGBA32);
	SDL_SetSurfaceBlendMode(tmp, SDL_BLENDMODE_NONE);
	SDL_Rect dst = { cg->metrics.x, cg->metrics.y, cg->metrics.w, cg->metrics.h };
	SDL_BlitSurface(tmp, NULL, sel_parts, &dst);
	SDL_FreeSurface(tmp);
	cg_free(cg);
	SDL_SetSurfaceBlendMode(sel_parts, SDL_BLENDMODE_BLEND);
	return sel_parts;
}

// width of a sel.gcc button holding `tw` pixels of text
static int sel_button_width(int tw)
{
	int n = 0;
	while (248 + 16 * n < tw + 120 && 248 + 16 * n < 620)
		n++;
	return 248 + 16 * n;
}

static void sel_draw_button(SDL_Surface *dst, int x, int y, int w, int state)
{
	SDL_Surface *p = sel_load();
	int n = (w - 248) / 16, sy = state * 60;
	SDL_Rect s, d;
#define PIECE(sx_, sw_) do { \
		s = (SDL_Rect){ sx_, sy, sw_, 60 }; d = (SDL_Rect){ x, y, sw_, 60 }; \
		SDL_BlitSurface(p, &s, dst, &d); x += sw_; } while (0)
	PIECE(0, 108);
	for (int i = 0; i < n; i++)
		PIECE(216, 8);
	PIECE(224, 32);
	for (int i = 0; i < n; i++)
		PIECE(216, 8);
	PIECE(108, 108);
#undef PIECE
}

static void choice_draw(struct choice_layout *l, const char **items, int hover)
{
	SDL_Surface *ov = gfx_get_overlay(2);
	SDL_CALL(SDL_FillRect, ov, NULL, SDL_MapRGBA(ov->format, 0, 0, 0, 0));
	gfx_fill(0, 0, 640, 480, WORK_SURFACE, 0);
	gfx_text_set_colors(0, 0xffffff);
	for (unsigned i = 0; i < l->n; i++) {
		SDL_Rect border;
		choice_rect(l, i, &border);
		if (l->h == 60 && sel_load()) {
			// original-style button from sel.gcc, text drawn on top
			sel_draw_button(ov, border.x, border.y, border.w, (int)i == hover ? 1 : 0);
			const char *text = items[i];
			int tx = border.x + (border.w - (int)text_width(text)) / 2;
			int ty = border.y + (60 - 22) / 2;
			while (*text) {
				int ch;
				text = utf8_next(text, &ch);
				tx += gfx_text_draw_glyph(tx, ty, WORK_SURFACE, ch);
			}
			SDL_Surface *ts = gfx_get_surface(WORK_SURFACE);
			SDL_CALL(SDL_SetColorKey, ts, SDL_TRUE, SDL_MapRGB(ts->format, 0, 0, 0));
			SDL_CALL(SDL_BlitSurface, ts, &border, ov, &border);
			SDL_CALL(SDL_SetColorKey, ts, SDL_FALSE, 0);
			continue;
		}
		SDL_Rect inner = { border.x + 3, border.y + 3, border.w - 6, border.h - 6 };
		bool hl = (int)i == hover;
		SDL_CALL(SDL_FillRect, ov, &border, SDL_MapRGBA(ov->format, hl ? 230 : 160, 30, 30, 230));
		SDL_CALL(SDL_FillRect, ov, &inner, SDL_MapRGBA(ov->format, hl ? 70 : 20, 20, 20, hl ? 220 : 180));
		const char *text = items[i];
		int tx = border.x + (border.w - (int)text_width(text)) / 2;
		int ty = border.y + (border.h - 22) / 2;
		while (*text) {
			int ch;
			text = utf8_next(text, &ch);
			tx += gfx_text_draw_glyph(tx, ty, WORK_SURFACE, ch);
		}
		SDL_Surface *ts = gfx_get_surface(WORK_SURFACE);
		SDL_CALL(SDL_SetColorKey, ts, SDL_TRUE, SDL_MapRGB(ts->format, 0, 0, 0));
		SDL_CALL(SDL_BlitSurface, ts, &inner, ov, &inner);
		SDL_CALL(SDL_SetColorKey, ts, SDL_FALSE, 0);
	}
	gfx_overlay_enable(2);
	gfx_screen_dirty();
}

// Show a list of buttons; returns the chosen index, or -1 if cancelled.
static int choice_run(const char **items, unsigned n)
{
	struct choice_layout l = { .n = n };
	gfx_text_set_size(20, 0);
	int tw = 0;
	for (unsigned i = 0; i < n; i++)
		tw = max(tw, (int)text_width(items[i]));
	if (n <= 7 && sel_load()) {
		// original-style buttons (sel.gcc), 60 px high
		l.cols = 1; l.rows = n;
		l.h = 60; l.step_y = 64;
		l.w = sel_button_width(tw);
	} else if (n <= 6) {
		l.cols = 1; l.rows = n;
		l.h = 56; l.step_y = 64;
		l.w = min(max(tw + 96, 320), 600);
	} else {
		l.cols = (n + 9) / 10; l.rows = (n + l.cols - 1) / l.cols;
		l.h = 36; l.step_y = 40;
		l.w = min(max(tw + 40, 180), 600 / (int)l.cols - 8);
	}
	l.step_x = l.w + 8;
	l.x0 = (640 - ((int)l.cols * l.step_x - 8)) / 2;
	l.y0 = (480 - ((int)l.rows * l.step_y - (l.step_y - l.h))) / 2;

	int hover = -1, last = -2, result = -1;
	input_wait_until_up(INPUT_ACTIVATE);
	while (true) {
		unsigned cx, cy;
		cursor_get_pos(&cx, &cy);
		for (unsigned i = 0; i < n; i++) {
			SDL_Rect r;
			choice_rect(&l, i, &r);
			if ((int)cx >= r.x && (int)cx < r.x + r.w && (int)cy >= r.y && (int)cy < r.y + r.h)
				hover = i;
		}
		if (input_down(INPUT_UP)) {
			hover = hover <= 0 ? (int)n - 1 : hover - 1;
			input_wait_until_up(INPUT_UP);
		} else if (input_down(INPUT_DOWN)) {
			hover = hover < 0 || hover >= (int)n - 1 ? 0 : hover + 1;
			input_wait_until_up(INPUT_DOWN);
		}
		if (hover != last) {
			choice_draw(&l, items, hover);
			last = hover;
		}
		if (input_down(INPUT_ACTIVATE)) {
			// the click may come with a mouse move: use the current position
			cursor_get_pos(&cx, &cy);
			for (unsigned i = 0; i < n; i++) {
				SDL_Rect r;
				choice_rect(&l, i, &r);
				if ((int)cx >= r.x && (int)cx < r.x + r.w && (int)cy >= r.y && (int)cy < r.y + r.h)
					hover = i;
			}
			if (hover >= 0) {
				input_wait_until_up(INPUT_ACTIVATE);
				result = hover;
				break;
			}
		}
		if (input_down(INPUT_CANCEL)) {
			input_wait_until_up(INPUT_CANCEL);
			result = -1;
			break;
		}
		vm_peek();
		vm_delay(16);
	}
	gfx_overlay_disable(2);
	gfx_screen_dirty();
	return result;
}

/*
 * Automatic play along the walkthrough (debugging):
 *   HH_DEBUG_CHOICE="FAS000=0,FAS060=2,..." picks the menu entry with that
 *   defmenu number when the current script is FAS000 etc. (other menus are
 *   left to the player / the random clicker).
 */
static int debug_choice(unsigned n)
{
	const char *spec = getenv("HH_DEBUG_CHOICE");
	if (!spec)
		return -1;
	char cur[32];
	snprintf(cur, sizeof(cur), "%s", mem_mes_name());
	char *dot = strchr(cur, '.');
	if (dot)
		*dot = '\0';
	for (const char *p = spec; *p; ) {
		const char *eq = strchr(p, '='), *end = strchr(p, ',');
		if (!end)
			end = p + strlen(p);
		if (eq && eq < end && (size_t)(eq - p) == strlen(cur) && !strncasecmp(p, cur, eq - p)) {
			unsigned want = atoi(eq + 1);
			for (unsigned i = 0; i < n; i++) {
				menu_get_no(i);
				if (mem_get_sysvar16(mes_sysvar16_menu_no) == want) {
					NOTICE("choice: %s -> menu %u", cur, want);
					return i;
				}
			}
		}
		p = *end ? end + 1 : end;
	}
	return -1;
}

static void util_choice(void)
{
	unsigned n = min(menu_count_entries(), CHOICE_MAX);
	if (!n) {
		mem_set_var16(18, 1);
		return;
	}
	string items[CHOICE_MAX];
	for (unsigned i = 0; i < n; i++) {
		uint32_t addr = memory.menu_entry_addresses[i];
		const char *t = (addr && addr + 1 < sizeof(struct memory)) ? mem_get_cstring(addr + 1) : "";
		items[i] = ai5_cstring_to_utf8(t ? t : "", 0);
	}
	int r = debug_choice(n);
	if (r < 0)
		r = choice_run((const char**)items, n);
	for (unsigned i = 0; i < n; i++)
		string_free(items[i]);
	unsigned result = 0;
	if (r >= 0) {
		menu_get_no(r);
		result = mem_get_sysvar16(mes_sysvar16_menu_no) + 1;
		// the next defmenu starts a new menu (cancel asks again with these)
		menu_reset();
	}
	mem_set_var16(18, result);
}

/*
 * 2D map (Util 1000-1100, HH2D.exe 0x401000-0x409000).
 * The original walks a node graph with pre-rendered views (F00_nnn_dd.map)
 * and returns the room whose door was clicked in var32[12] (Util 1001).
 * For now we offer a room list instead (rooms 1-21, labels from MAPPT.GCC).
 * Right click returns 100 (system menu).
 */
static const struct { unsigned id; const char *name; } map_rooms[] = {
	{  1, "큰 홀" },
	{  2, "홈 바" },
	{  3, "카와다의 방" },
	{  4, "시즈코의 방" },
	{  5, "케이코의 방" },
	{  6, "쿄코의 방" },
	{  7, "미츠코의 방" },
	{  8, "사요코의 방" },
	{  9, "모리타의 방" },
	{ 10, "요시자와의 방" },
	{ 11, "조직원의 방" },
	{ 12, "하자쿠라단의 방" },
	{ 13, "예배당" },
	{ 14, "욕실" },
	{ 15, "현관" },
	{ 16, "주방" },
	{ 17, "지하" },
	{ 18, "조교실" },
	{ 21, "???" },
};
// basement (FASUNDERMAP.MES: 19 -> FASmap18, 20 -> FASmap19, 21 upstairs)
static const struct { unsigned id; const char *name; } map_rooms_b[] = {
	{ 19, "스테타로의 방" },
	{ 20, "지하 조교실" },
	{ 22, "지하 감옥" },
	{ 21, "1층으로" },
};



/*
 * Pre-rendered map views: 1024-byte BGRx palette + 640x480 8-bit pixels.
 * Name: F<variant>_<node>_<dir 0-7>.map (B00 for the basement); falls back
 * to variant 00 when the variant has no own view.
 */
static bool map_draw_view(unsigned floor, unsigned variant, unsigned node, unsigned dir, unsigned dst)
{
	char name[32];
	struct archive_data *file = NULL;
	if (floor == 0 && variant) {
		snprintf(name, sizeof(name), "F%02u_%03u_%02u.MAP", variant, node, dir);
		file = asset_data_load(name);
	}
	if (!file) {
		snprintf(name, sizeof(name), "%c00_%03u_%02u.MAP", floor ? 'B' : 'F', node, dir);
		file = asset_data_load(name);
	}
	if (!file)
		return false;
	if (file->size < 1024 + 640 * 480) {
		archive_data_release(file);
		return false;
	}
	struct cg *cg = cg_alloc_direct(640, 480);
	const uint8_t *pal = file->data;
	const uint8_t *px = file->data + 1024;
	// rows are stored bottom-up (like a BMP): checked against HH2D.exe under
	// Wine (FAS014 point 104 after loading: wooden ceiling, red carpet,
	// "大広間" sign upright); the A00_*.A6 spot maps are stored the same way
	for (unsigned i = 0; i < 640 * 480; i++) {
		unsigned o = ((479 - i / 640) * 640 + i % 640) * 4;
		cg->pixels[o+0] = pal[px[i]*4+2];
		cg->pixels[o+1] = pal[px[i]*4+1];
		cg->pixels[o+2] = pal[px[i]*4+0];
		cg->pixels[o+3] = 255;
	}
	archive_data_release(file);
	gfx_draw_cg(dst, cg);
	cg_free(cg);
	return true;
}

/*
 * People standing in the corridors (Util 1022 node, id, ...; Util 1023 node,
 * id removes them). Meeting one returns its id (101..107) from Util 1001;
 * the original shows them on the walking map, we list them with the rooms.
 */
#define MAP_MAX_PEOPLE 16
static struct { unsigned node, id; } map_people[MAP_MAX_PEOPLE];
static unsigned map_nr_people = 0;

static void map_place_person(unsigned node, unsigned id)
{
	for (unsigned i = 0; i < map_nr_people; i++) {
		if (map_people[i].id == id) {
			map_people[i].node = node;
			return;
		}
	}
	if (map_nr_people < MAP_MAX_PEOPLE) {
		map_people[map_nr_people].node = node;
		map_people[map_nr_people].id = id;
		map_nr_people++;
	}
}

static void map_remove_person(unsigned id)
{
	for (unsigned i = 0; i < map_nr_people; i++) {
		if (map_people[i].id == id) {
			map_people[i] = map_people[--map_nr_people];
			return;
		}
	}
}

/*
 * Walking map (HH2D.exe 0x407f40). The house is a graph of points
 * (MAPF.TBL 1st floor, MAPB.TBL basement: u32 count + {u32 no, s32 next[4]},
 * -1 = none). Directions 0..3 (0 = +z, 1 = -x, 2 = -z, 3 = +x); the view
 * from a point is F00_<point>_<dir*2>.map, odd numbers are the half-turn
 * frames. Up = forward, down = back (facing the same way), right = dir - 1,
 * left = dir + 1. Walking forward into a door enters the room (the door
 * table below, HH2D.exe 0x4ef2c0). The direction is stored in var16[3] with
 * 1 and 3 swapped and the point in var16[15].
 *
 * The original also shows a floor plan to click rooms on (it then walks
 * there by itself); we offer the room list for that ([방 목록]).
 */
struct map_door { int node, room, dir; };
static const struct map_door map_doors[2][21] = {
	{
		{ 69,  1, 0 }, { 83,  2, 0 }, { 43,  3, 3 }, { 79,  4, 1 }, { 53,  5, 2 },
		{ 66,  6, 2 }, { 65,  7, 2 }, { 77,  8, 1 }, { 77,  9, 3 }, { 47, 10, 1 },
		{ 27, 11, 0 }, { 59, 12, 1 }, { 30, 13, 0 }, { 48, 14, 1 }, {  0, 15, 0 },
		{ 40, 16, 0 }, { 58, 17, 2 }, { 83, 18, 3 }, { 40, 21, 0 }, { 40, 21, 0 },
		{ 40, 21, 0 },
	},
	{
		{ 10, 19, 1 }, { 12, 20, 3 }, {  0, 21, 0 }, { 17, 22, 0 },
		{ -1 }, { -1 }, { -1 }, { -1 }, { -1 }, { -1 }, { -1 }, { -1 }, { -1 },
		{ -1 }, { -1 }, { -1 }, { -1 }, { -1 }, { -1 }, { -1 }, { -1 },
	},
};

#define MAP_MAX_NODES 128
static struct {
	bool loaded[2];
	int next[2][MAP_MAX_NODES][4];
	unsigned floor, node, dir;
	// examine spots: item table (Util 1019) and the spot areas of the view
	uint8_t itm[0x30 * 20];
	bool have_itm;
	struct archive_data *a6;
	unsigned a6_node, a6_dir, a6_floor;
} map;

/*
 * Examine spots (HH2D.exe 0x4014d0, 0x407560): A00_<point>_<dir*2>.A6 is a
 * 640x480 byte map of spots (0xff = none) for a view on the 1st floor.
 * FASmapbase_*syou.itm holds 20 layouts (var4[2097] = rand(20)) of 0x30
 * bytes: 0xff = spot not usable, 100 = nothing there, else an item number.
 * Spots need var4[1662] (byte 0x6fe) set. Clicking spot v returns 200 + v;
 * an item found for the first time sets var32[18] = 1 and var16[8] = item and
 * marks byte 0x3a0 + v - 1. Spot 22 returns 500.
 */
static void map_load_itm(unsigned n)
{
	struct archive_data *f = asset_data_load(n == 3 ? "FASmapbase_4syou.itm" : "FASmapbase_5~9syou.itm");
	if (!f)
		return;
	memset(map.itm, 0xff, sizeof(map.itm));
	memcpy(map.itm, f->data, min(f->size, sizeof(map.itm)));
	map.have_itm = true;
	archive_data_release(f);
}

static const uint8_t *map_spots(void)
{
	if (map.floor != 0)
		return NULL;
	if (map.a6 && map.a6_node == map.node && map.a6_dir == map.dir && map.a6_floor == map.floor)
		return map.a6->data;
	if (map.a6)
		archive_data_release(map.a6);
	char name[32];
	snprintf(name, sizeof(name), "A00_%03u_%02u.A6", map.node, map.dir * 2);
	map.a6 = asset_data_load(name);
	if (map.a6 && map.a6->size < 640 * 480) {
		archive_data_release(map.a6);
		map.a6 = NULL;
	}
	map.a6_node = map.node;
	map.a6_dir = map.dir;
	map.a6_floor = map.floor;
	return map.a6 ? map.a6->data : NULL;
}

static unsigned map_layout(void)
{
	return memory_raw[VAR4_OFF + 2097] % 20;
}

// spot number (1..) under x,y, or 0
static unsigned map_spot_at(unsigned x, unsigned y)
{
	const uint8_t *a = map_spots();
	if (!a || !map.have_itm || x >= 640 || y >= 480)
		return 0;
	if (!memory_raw[0x6fe] && !getenv("HH_DEBUG_SPOTS"))
		return 0;
	unsigned v = a[(479 - y) * 640 + x]; // stored bottom-up
	if (v == 0xff || v == 0 || v > 0x30)
		return 0;
	if (map.itm[map_layout() * 0x30 + v - 1] == 0xff)
		return 0;
	return v;
}

// is there an examine spot in the current view? (the magnifier on the panel)
static bool map_any_spot(void)
{
	const uint8_t *a = map_spots();
	if (!a || !map.have_itm || (!memory_raw[0x6fe] && !getenv("HH_DEBUG_SPOTS")))
		return false;
	bool seen[0x31] = {0};
	for (unsigned i = 0; i < 640 * 480; i += 7) {
		unsigned v = a[i];
		if (v == 0 || v > 0x30 || seen[v])
			continue;
		seen[v] = true;
		if (map.itm[map_layout() * 0x30 + v - 1] != 0xff)
			return true;
	}
	return false;
}

static unsigned map_examine(unsigned v)
{
	unsigned idx = v - 1;
	memory_raw[0x866] = 0;
	if (idx == 0x15)
		return 500;
	unsigned item = map.itm[map_layout() * 0x30 + idx];
	if (item != 100 && !memory_raw[0x3a0 + idx] && memory_raw[0x6fe] == 1) {
		mem_set_var32(18, 1);
		mem_set_var16(8, item);
		memory_raw[0x3a0 + idx] = 1;
	} else {
		mem_set_var32(18, 0);
	}
	return 200 + v;
}

static bool map_load_graph(unsigned floor)
{
	if (map.loaded[floor])
		return true;
	struct archive_data *f = asset_data_load(floor ? "MAPB.TBL" : "MAPF.TBL");
	if (!f)
		return false;
	for (unsigned i = 0; i < MAP_MAX_NODES; i++)
		for (unsigned d = 0; d < 4; d++)
			map.next[floor][i][d] = -1;
	unsigned n = f->size >= 4 ? le_get32(f->data, 0) : 0;
	for (unsigned i = 0; i < n && 4 + (i + 1) * 20 <= f->size; i++) {
		unsigned no = le_get32(f->data, 4 + i * 20);
		if (no >= MAP_MAX_NODES)
			continue;
		for (unsigned d = 0; d < 4; d++)
			map.next[floor][no][d] = (int32_t)le_get32(f->data, 4 + i * 20 + 4 + d * 4);
	}
	archive_data_release(f);
	map.loaded[floor] = true;
	return true;
}

// state from the script variables (after loading a save, etc.)
static void map_state_from_vars(void)
{
	unsigned d = mem_get_var16(3);
	if (d == 1) d = 3; else if (d == 3) d = 1;
	map.dir = d & 3;
	map.node = mem_get_var16(15) % MAP_MAX_NODES;
}

static void map_state_to_vars(void)
{
	unsigned d = map.dir;
	if (d == 1) d = 3; else if (d == 3) d = 1;
	mem_set_var16(3, d);
	mem_set_var16(15, map.node);
}

// the view variant: var4[2097] (+20 from chapter 5, 40 before chapter 4)
static unsigned map_variant(void)
{
	unsigned v = mem_get_var4(2097);
	unsigned ch = mem_get_var4(785);
	if (ch < 4)
		v = 40;
	else if (ch >= 5)
		v += 20;
	return v;
}

static bool map_show(unsigned frame)
{
	if (getenv("HH_DEBUG_UTIL"))
		NOTICE("map: floor %u node %u dir %u frame %u", map.floor, map.node, map.dir, frame);
	return map_draw_view(map.floor, map_variant(), map.node, frame, 0);
}

static const struct map_door *map_door_ahead(void)
{
	for (unsigned i = 0; i < 21; i++) {
		const struct map_door *d = &map_doors[map.floor][i];
		if (d->node < 0)
			break;
		if (d->node == (int)map.node && d->dir == (int)map.dir) {
			// room 18 (조교실) only once it is known (HH2D.exe 0x401350)
			if (d->room == 18 && !memory_raw[0x552])
				continue;
			return d;
		}
	}
	return NULL;
}

static const char *map_room_name(int room)
{
	if (map.floor) {
		for (unsigned i = 0; i < ARRAY_SIZE(map_rooms_b); i++) {
			if ((int)map_rooms_b[i].id == room)
				return map_rooms_b[i].name;
		}
	}
	for (unsigned i = 0; i < ARRAY_SIZE(map_rooms); i++) {
		if ((int)map_rooms[i].id == room)
			return map_rooms[i].name;
	}
	for (unsigned i = 0; i < ARRAY_SIZE(map_rooms_b); i++) {
		if ((int)map_rooms_b[i].id == room)
			return map_rooms_b[i].name;
	}
	return NULL;
}

// Util 1041 (4 wav names) sets other footsteps, Util 1042 restores these
static char map_steps[4][32];
static bool map_custom_steps = false;

/*
 * Footsteps (HH2D.exe 0x403170): one kind by floor, alternating left/right:
 * byte 0x708 == 1 -> hh_181(a), else byte 0x864 == 0 -> hh_179(a), else
 * hh_180(a); none if byte 0x709 != 0. Steps set with Util 1041 (0x864 == 0:
 * the 1st/2nd name, else the 3rd/4th) play instead.
 */
static void map_footstep(void)
{
	static unsigned n = 0;
	unsigned alt = n++ & 1;
	if (!setting_enabled("Se", "IsSe"))
		return;
	if (map_custom_steps) {
		// the original plays these on another channel as well; we have
		// three SE channels (0 script, 1 steps, 2 ambient): play instead
		audio_se_play(map_steps[(memory_raw[0x864] ? 2 : 0) + alt], 1);
		apply_volume(AUDIO_CH_SE(1), "Effect");
		return;
	}
	if (!memory_raw[0x709]) {
		const char *base = memory_raw[0x708] == 1 ? "hh_181" : !memory_raw[0x864] ? "hh_179" : "hh_180";
		char name[32];
		snprintf(name, sizeof(name), "%s%s.wav", base, alt ? "a" : "");
		audio_se_play(name, 1);
		apply_volume(AUDIO_CH_SE(1), "Effect");
	}
}

// time per step: AI5WIN.INI [OPTION] MSpeed=1 -> 256 ms, else 128 ms
static unsigned map_step_ms(void)
{
	const char *v = config_ini_get("OPTION", "MSpeed");
	return !v || atoi(v) == 1 ? 256 : 128;
}

/*
 * Ambient sounds on the map (HH2D.exe 0x402b10, Util 1036/1037/1039):
 * (1036, wav, itm) adds a sound with a volume table by point (0xff = not
 * heard, else the volume is (Volume - 9 - v) * 300 / 100 dB); the first
 * sound heard at the current point loops on SE channel 2.
 * (1037, wav) removes it, (1039, wav) mutes it, Util 1004 stops the sound.
 */
#define MAP_MAX_AMBIENT 8
static struct { char name[32]; uint8_t vol[MAP_MAX_NODES]; bool enabled; } map_amb[MAP_MAX_AMBIENT];
static unsigned map_nr_amb = 0;
static int map_amb_playing = -1;

static void map_ambient_stop(void)
{
	if (map_amb_playing >= 0)
		audio_se_stop(2);
	map_amb_playing = -1;
}

static void map_ambient_update(void)
{
	if (map.floor != 0) {
		map_ambient_stop();
		return;
	}
	for (unsigned i = 0; i < map_nr_amb; i++) {
		uint8_t v = map_amb[i].vol[map.node % MAP_MAX_NODES];
		if (!map_amb[i].enabled || v == 0xff)
			continue;
		if (!setting_enabled("Se", "IsSe"))
			break;
		const char *iv = config_ini_get("Effect", "Volume");
		int vol = ((iv ? atoi(iv) : 9) - 9 - (int)v) * 300;
		if (map_amb_playing != (int)i) {
			audio_se_play(map_amb[i].name, 2);
			map_amb_playing = i;
		}
		audio_set_volume(AUDIO_CH_SE(2), max(vol, AUDIO_VOLUME_MIN));
		return;
	}
	map_ambient_stop();
}

static int map_ambient_find(const char *name)
{
	for (unsigned i = 0; i < map_nr_amb; i++) {
		if (!strcasecmp(map_amb[i].name, name))
			return i;
	}
	return -1;
}

static void map_ambient_command(unsigned no, struct param_list *params)
{
	// the name is a string, or (when a load replays the screen records) the
	// address of "hh_036" without the extension
	char wav[64], itm[64];
	const char *n1 = name_param(params, 1, 1);
	if (!n1[0])
		return;
	if (strchr(n1, '.')) {
		snprintf(wav, sizeof(wav), "%.59s", n1);
		snprintf(itm, sizeof(itm), "%.59s", params->nr_params > 2
				&& params->params[2].type == MES_PARAM_STRING ? params->params[2].str : "");
	} else {
		snprintf(wav, sizeof(wav), "%.55s.wav", n1);
		snprintf(itm, sizeof(itm), "%.55s.itm", n1);
	}
	const char *name = wav;
	int i = map_ambient_find(name);
	switch (no) {
	case 1036: {
		if (i < 0) {
			if (map_nr_amb >= MAP_MAX_AMBIENT)
				return;
			i = map_nr_amb++;
		}
		snprintf(map_amb[i].name, sizeof(map_amb[i].name), "%.31s", name);
		memset(map_amb[i].vol, 0xff, sizeof(map_amb[i].vol));
		if (itm[0]) {
			struct archive_data *f = asset_data_load(itm);
			if (f) {
				memcpy(map_amb[i].vol, f->data, min(f->size, sizeof(map_amb[i].vol)));
				archive_data_release(f);
			}
		}
		map_amb[i].enabled = true;
		break;
	}
	case 1037:
		if (i < 0)
			return;
		if (map_amb_playing == i)
			map_ambient_stop();
		else if (map_amb_playing > i)
			map_amb_playing--;
		memory_raw[0x9e0 + i] = 0;
		map_amb[i] = map_amb[--map_nr_amb];
		if (map_amb_playing == (int)map_nr_amb)
			map_amb_playing = i;
		return;
	case 1039:
		if (i < 0)
			return;
		if (map_amb_playing == i)
			map_ambient_stop();
		map_amb[i].enabled = false;
		memory_raw[0x9e0 + i] = 1;
		return;
	case 1038: // enable again
		if (i < 0)
			return;
		map_amb[i].enabled = true;
		memory_raw[0x9e0 + i] = 0;
		return;
	}
}

static bool map_turn(int delta)
{
	unsigned old = map.dir;
	map.dir = (map.dir + 4 + delta) & 3;
	// half-turn frame between the two directions
	unsigned half = (delta < 0 ? map.dir : old) * 2 + 1;
	if (map_show(half)) {
		gfx_screen_dirty();
		vm_peek();
		vm_delay(70);
	}
	map_show(map.dir * 2);
	gfx_screen_dirty();
	return true;
}

// 1 = moved, 0 = blocked, -1 = walked into a door (room in *room)
static int map_step(bool back, int *room)
{
	if (!back) {
		const struct map_door *d = map_door_ahead();
		if (d) {
			*room = d->room;
			return -1;
		}
	}
	int next = map.next[map.floor][map.node][back ? (map.dir + 2) & 3 : map.dir];
	if (next < 0 || next >= MAP_MAX_NODES)
		return 0;
	map.node = next;
	map_footstep();
	map_ambient_update();
	map_show(map.dir * 2);
	gfx_screen_dirty();
	return 1;
}

/*
 * Mini floor plan: the plan pictures in mappt.gcc (1st floor around
 * (0,60)-(150,236), basement (148,168)-(248,240); red = corridors) with the
 * current point. POINT.PT / POINT2.PT give each point's x, z; fitted so that
 * the points lie on the red corridors.
 */
static struct { bool loaded; float x[MAP_MAX_NODES], z[MAP_MAX_NODES]; bool have[MAP_MAX_NODES]; } map_pts[2];
static SDL_Surface *map_plan;

static void map_load_points(unsigned floor)
{
	if (map_pts[floor].loaded)
		return;
	map_pts[floor].loaded = true;
	struct archive_data *f = asset_data_load(floor ? "POINT2.PT" : "POINT.PT");
	if (!f)
		return;
	unsigned n = f->size >= 4 ? le_get32(f->data, 0) : 0;
	for (unsigned i = 0; i < n && 4 + (i + 1) * 22 <= f->size; i++) {
		const uint8_t *e = f->data + 4 + i * 22;
		float x, z;
		memcpy(&x, e, 4);
		memcpy(&z, e + 8, 4);
		unsigned no = le_get16(e, 12);
		if (no < MAP_MAX_NODES) {
			map_pts[floor].x[no] = x;
			map_pts[floor].z[no] = z;
			map_pts[floor].have[no] = true;
		}
	}
	archive_data_release(f);
}

/*
 * Room areas of the floor plan (sub_map.a6, HH2D.exe 0x404aa0): 1-22 rooms,
 * 100-105 the move panel, 30/31 other buttons (not known; not used here).
 */
#define MAP_PLAN_X 392
#define MAP_PLAN_Y 3
static a6_array map_sub;
static bool map_sub_loaded;

static void map_sub_load(void)
{
	if (map_sub_loaded)
		return;
	map_sub_loaded = true;
	struct archive_data *f = asset_data_load("SUB_MAP.A6");
	if (!f)
		return;
	map_sub = a6_parse(f->data, f->size);
	archive_data_release(f);
}

static void map_draw_plan(SDL_Surface *ov, int hover_room)
{
	if (!map_plan) {
		struct cg *cg = hh_cg_load("mappt.gcc");
		if (!cg || cg->palette || cg->metrics.bpp == 8 || cg->metrics.w < 248 || cg->metrics.h < 240) {
			if (cg)
				cg_free(cg);
			return;
		}
		SDL_Surface *tmp = SDL_CreateRGBSurfaceWithFormatFrom(cg->pixels, cg->metrics.w,
				cg->metrics.h, 32, cg->metrics.w * 4, SDL_PIXELFORMAT_RGBA32);
		map_plan = SDL_CreateRGBSurfaceWithFormat(0, 248, 184, 32, SDL_PIXELFORMAT_RGBA32);
		SDL_SetSurfaceBlendMode(tmp, SDL_BLENDMODE_NONE);
		SDL_Rect src = { 0, 56, 248, 184 };
		SDL_BlitSurface(tmp, &src, map_plan, NULL);
		SDL_FreeSurface(tmp);
		cg_free(cg);
		// erase the Japanese floor labels (一階, 地下) and the arrow icon;
		// we write the floor name in Korean instead
		static const SDL_Rect erase[] = { { 100, 150, 44, 28 }, { 200, 150, 46, 28 }, { 0, 164, 26, 20 } };
		for (unsigned i = 0; i < ARRAY_SIZE(erase); i++)
			SDL_FillRect(map_plan, &erase[i], SDL_MapRGBA(map_plan->format, 0, 0, 0, 0));
		SDL_SetSurfaceBlendMode(map_plan, SDL_BLENDMODE_BLEND);
		SDL_SetSurfaceAlphaMod(map_plan, 220);
	}
	map_load_points(map.floor);
	// the whole plan (both floors) at the original's place: sub_map.a6 has
	// the room areas in screen coordinates for it (HH2D.exe draws mappt.gcc
	// from y 56 at (392, 3))
	SDL_Rect dst = { MAP_PLAN_X, MAP_PLAN_Y, 248, 184 };
	SDL_Rect bg = { dst.x - 2, dst.y - 2, dst.w + 2, dst.h + 4 };
	SDL_CALL(SDL_FillRect, ov, &bg, SDL_MapRGBA(ov->format, 0, 0, 0, 150));
	SDL_BlitSurface(map_plan, NULL, ov, &dst);
	// the room under the cursor
	if (hover_room > 0) {
		struct a6_entry *e;
		uint32_t c = SDL_MapRGBA(ov->format, 255, 230, 40, 110);
		vector_foreach_p(e, map_sub) {
			if ((int)e->id != hover_room)
				continue;
			SDL_Rect r = { e->x_left, e->y_top, e->x_right - e->x_left + 1, e->y_bot - e->y_top + 1 };
			SDL_CALL(SDL_FillRect, ov, &r, c);
		}
	}
	gfx_text_set_size(16, 0);
	work_text(dst.x + 104, dst.y + 154, "1층");
	work_text(dst.x + 204, dst.y + 154, "지하");
	gfx_text_set_size(18, 0);
	// point -> plan (least squares onto the red corridors; the basement
	// plan has z up)
	float ax = map.floor ? 3.01f : 2.4033f, bx = map.floor ? 214.7f : 72.04f;
	float az = map.floor ? -2.654f : 2.977f, bz = map.floor ? 111.44f : 111.35f;
	if (!map_pts[map.floor].have[map.node])
		return;
	int cx = dst.x + (int)(ax * map_pts[map.floor].x[map.node] + bx);
	int cy = dst.y + (int)(az * map_pts[map.floor].z[map.node] + bz);
	// dot + a short line in the facing direction (0 = +z, 1 = -x, 2 = -z, 3 = +x)
	static const int dx[4] = { 0, -1, 0, 1 }, dz[4] = { 1, 0, -1, 0 };
	int ddy = az < 0 ? -dz[map.dir] : dz[map.dir];
	uint32_t yellow = SDL_MapRGBA(ov->format, 255, 230, 40, 255);
	for (int k = 1; k <= 7; k++) {
		SDL_Rect r = { cx + dx[map.dir] * k - 1, cy + ddy * k - 1, 3, 3 };
		SDL_CALL(SDL_FillRect, ov, &r, yellow);
	}
	SDL_Rect dot = { cx - 3, cy - 3, 7, 7 };
	SDL_CALL(SDL_FillRect, ov, &dot, yellow);
}

// on-screen controls (overlay 2): the original's move panel from mappt.gcc
// (HH2D.exe 0x43d6c0): 160x84 at AI5WIN.INI [Ctrl] X/Y (default 248, 368).
// Each piece has 3 pictures (normal, hover, pressed).
enum { MW_NONE = -1, MW_FWD, MW_LEFT, MW_RIGHT, MW_LIST, MW_BACK, MW_PERSON, MW_NR };
static const struct { int x, y, w, h, sx, sy, step; } mw_pieces[MW_PERSON] = {
	[MW_FWD]   = { 0x2c, 0x00, 0x38, 0x1c, 0x180, 0x104, 0x1c },
	[MW_LEFT]  = { 0x00, 0x04, 0x2c, 0x44, 0x154, 0x038, 0x44 },
	[MW_RIGHT] = { 0x64, 0x04, 0x2c, 0x44, 0x154, 0x104, 0x44 },
	[MW_LIST]  = { 0x24, 0x14, 0x48, 0x20, 0x180, 0x0a4, 0x20 },
	[MW_BACK]  = { 0x24, 0x28, 0x48, 0x24, 0x180, 0x038, 0x24 },
};
static SDL_Surface *map_pt; // all of mappt.gcc
static int mw_pressed = MW_NONE;

static void mw_origin(int *x, int *y)
{
	const char *cx = config_ini_get("Ctrl", "X"), *cy = config_ini_get("Ctrl", "Y");
	*x = cx ? atoi(cx) : 248;
	*y = cy ? atoi(cy) : 368;
	if (*x < 0 || *x > 640 - 160)
		*x = 248;
	if (*y < 0 || *y > 480 - 84)
		*y = 368;
}

static SDL_Rect mw_rect(int id)
{
	if (id == MW_PERSON)
		return (SDL_Rect) { 8, 430, 190, 42 };
	int ox, oy;
	mw_origin(&ox, &oy);
	return (SDL_Rect) { ox + mw_pieces[id].x, oy + mw_pieces[id].y, mw_pieces[id].w, mw_pieces[id].h };
}

static bool map_pt_load(void)
{
	if (map_pt)
		return true;
	struct cg *cg = hh_cg_load("mappt.gcc");
	if (!cg || cg->palette || cg->metrics.bpp == 8 || cg->metrics.w < 0x1f0 || cg->metrics.h < 0x200) {
		if (cg)
			cg_free(cg);
		return false;
	}
	SDL_Surface *tmp = SDL_CreateRGBSurfaceWithFormatFrom(cg->pixels, cg->metrics.w,
			cg->metrics.h, 32, cg->metrics.w * 4, SDL_PIXELFORMAT_RGBA32);
	map_pt = SDL_ConvertSurfaceFormat(tmp, SDL_PIXELFORMAT_RGBA32, 0);
	SDL_FreeSurface(tmp);
	cg_free(cg);
	SDL_SetSurfaceBlendMode(map_pt, SDL_BLENDMODE_BLEND);
	return map_pt != NULL;
}

static int map_person_here(void)
{
	for (unsigned i = 0; i < map_nr_people; i++) {
		if (map_people[i].node == map.node)
			return i;
	}
	return -1;
}

static void mw_button(SDL_Surface *ov, int id, int hover, const char *label)
{
	SDL_Rect b = mw_rect(id);
	SDL_Rect in = { b.x + 2, b.y + 2, b.w - 4, b.h - 4 };
	SDL_CALL(SDL_FillRect, ov, &b, SDL_MapRGBA(ov->format, hover == id ? 240 : 170, 40, 40, 230));
	SDL_CALL(SDL_FillRect, ov, &in, SDL_MapRGBA(ov->format, hover == id ? 120 : 30, 10, 10, 200));
	work_text(b.x + (b.w - (int)text_width(label)) / 2, b.y + (b.h - 20) / 2, label);
}

static void mw_draw_panel(SDL_Surface *ov, int hover, bool spots)
{
	if (!map_pt_load()) {
		mw_button(ov, MW_FWD, hover, "▲");
		mw_button(ov, MW_BACK, hover, "▼");
		mw_button(ov, MW_LEFT, hover, "◀");
		mw_button(ov, MW_RIGHT, hover, "▶");
		mw_button(ov, MW_LIST, hover, "방");
		return;
	}
	for (int id = MW_FWD; id < MW_PERSON; id++) {
		int st = mw_pressed == id ? 2 : hover == id ? 1 : 0;
		SDL_Rect src = { mw_pieces[id].sx, mw_pieces[id].sy + st * mw_pieces[id].step,
			mw_pieces[id].w, mw_pieces[id].h };
		SDL_Rect dst = mw_rect(id);
		SDL_BlitSurface(map_pt, &src, ov, &dst);
	}
	// magnifier: yellow when something here can be examined
	int ox, oy;
	mw_origin(&ox, &oy);
	SDL_Rect src = { 0x1d8, 0x68 + (spots ? 1 : 0) * 0x1c, 0x18, 0x1c };
	SDL_Rect dst = { ox + 0x88, oy + 0x38, 0x18, 0x1c };
	SDL_BlitSurface(map_pt, &src, ov, &dst);
}

#define MW_SPOT 1000
#define MW_ROOM 2000
static int map_plan_room_at(unsigned x, unsigned y);

static void map_walk_draw(int hover)
{
	SDL_Surface *ov = gfx_get_overlay(2);
	SDL_CALL(SDL_FillRect, ov, NULL, SDL_MapRGBA(ov->format, 0, 0, 0, 0));
	// highlight the examine spot under the cursor
	const uint8_t *spots = map_spots();
	if (hover > MW_SPOT && spots) {
		unsigned v = hover - MW_SPOT;
		SDL_LockSurface(ov);
		uint32_t c = SDL_MapRGBA(ov->format, 255, 255, 255, 70);
		for (int y = 0; y < 480; y++) {
			const uint8_t *m = spots + (479 - y) * 640; // stored bottom-up
			uint32_t *d = (uint32_t*)((uint8_t*)ov->pixels + y * ov->pitch);
			for (int x = 0; x < 640; x++) {
				if (m[x] == v)
					d[x] = c;
			}
		}
		SDL_UnlockSurface(ov);
	}
	gfx_fill(0, 0, 640, 480, WORK_SURFACE, 0);
	gfx_text_set_colors(0, 0xffffff);
	gfx_text_set_size(18, 0);

	const struct map_door *d = map_door_ahead();
	bool fwd = d || map.next[map.floor][map.node][map.dir] >= 0;
	bool back = map.next[map.floor][map.node][(map.dir + 2) & 3] >= 0;
	(void)fwd; (void)back;
	mw_draw_panel(ov, hover, map_any_spot());
	map_draw_plan(ov, hover >= MW_ROOM ? hover - MW_ROOM : 0);
	if (map_person_here() >= 0)
		mw_button(ov, MW_PERSON, hover, "누군가 있다");

	// the room in front
	if (d) {
		const char *name = map_room_name(d->room);
		char text[64];
		snprintf(text, sizeof(text), "앞에 문: %s  (▲ 들어가기)", name ? name : "?");
		SDL_Rect r = { 8, 8, (int)text_width(text) + 20, 34 };
		SDL_CALL(SDL_FillRect, ov, &r, SDL_MapRGBA(ov->format, 0, 0, 0, 170));
		work_text(18, 15, text);
	}

	SDL_Surface *ts = gfx_get_surface(WORK_SURFACE);
	SDL_CALL(SDL_SetColorKey, ts, SDL_TRUE, SDL_MapRGB(ts->format, 0, 0, 0));
	SDL_CALL(SDL_BlitSurface, ts, NULL, ov, NULL);
	SDL_CALL(SDL_SetColorKey, ts, SDL_FALSE, 0);
	gfx_overlay_enable(2);
	gfx_screen_dirty();
}

static int map_walk_hit(unsigned x, unsigned y)
{
	// later pieces are drawn on top: test them first
	for (int i = MW_NR - 1; i >= 0; i--) {
		if (i == MW_PERSON && map_person_here() < 0)
			continue;
		SDL_Rect rr = mw_rect(i);
		const SDL_Rect *r = &rr;
		if ((int)x >= r->x && (int)x < r->x + r->w && (int)y >= r->y && (int)y < r->y + r->h)
			return i;
	}
	int room = map_plan_room_at(x, y);
	if (room > 0)
		return MW_ROOM + room;
	unsigned v = map_spot_at(x, y);
	if (v)
		return MW_SPOT + v;
	return MW_NONE;
}

// the room list (stands in for clicking a room on the floor plan)
static unsigned map_room_count(void)
{
	return map.floor ? ARRAY_SIZE(map_rooms_b) : ARRAY_SIZE(map_rooms);
}

static unsigned map_room_id(unsigned i)
{
	return map.floor ? map_rooms_b[i].id : map_rooms[i].id;
}

static const char *map_room_label(unsigned i)
{
	return map.floor ? map_rooms_b[i].name : map_rooms[i].name;
}

static int map_room_list(void)
{
	const char *items[ARRAY_SIZE(map_rooms)];
	unsigned n = map_room_count();
	for (unsigned i = 0; i < n; i++)
		items[i] = map_room_label(i);
	int r = choice_run(items, n);
	return r < 0 ? -1 : (int)map_room_id(r);
}

/*
 * debugging: HH_DEBUG_MAP_PATH=room prints the keys that walk from the
 * current spot to that room's door (U = up/forward, L = left, R = right),
 * e.g. to walk the same way in the original HH2D.exe
 */
/*
 * Shortest way from the current spot to a room's door on this floor (U =
 * forward, L = turn left, R = turn right). Returns the number of keys, -1 if
 * there is none.
 */
static int map_find_path(int room, char *keys, int max)
{
	static int prev[MAP_MAX_NODES * 4];
	static char how[MAP_MAX_NODES * 4];
	static int queue[MAP_MAX_NODES * 4];
	for (unsigned i = 0; i < MAP_MAX_NODES * 4; i++)
		prev[i] = -2;
	int start = map.node * 4 + map.dir, qh = 0, qt = 0, found = -1;
	prev[start] = -1;
	queue[qt++] = start;
	while (qh < qt && found < 0) {
		int st = queue[qh++], node = st / 4, dir = st % 4;
		for (unsigned i = 0; i < 21; i++) {
			const struct map_door *d = &map_doors[map.floor][i];
			if (d->node < 0)
				break;
			if (d->room == room && d->node == node && d->dir == dir)
				found = st;
		}
		int nx[3] = { -1, node * 4 + (dir + 1) % 4, node * 4 + (dir + 3) % 4 };
		char hw[3] = { 'U', 'L', 'R' };
		int fw = map.next[map.floor][node][dir];
		if (fw >= 0 && fw < MAP_MAX_NODES)
			nx[0] = fw * 4 + dir;
		for (int k = 0; k < 3; k++) {
			if (nx[k] < 0 || prev[nx[k]] != -2)
				continue;
			prev[nx[k]] = st;
			how[nx[k]] = hw[k];
			queue[qt++] = nx[k];
		}
	}
	if (found < 0)
		return -1;
	int n = 0;
	for (int st = found; prev[st] >= 0 && n < max - 1; st = prev[st])
		keys[n++] = how[st];
	for (int i = 0; i < n / 2; i++) {
		char t = keys[i]; keys[i] = keys[n - 1 - i]; keys[n - 1 - i] = t;
	}
	keys[n] = 0;
	return n;
}

static bool map_room_on_floor(int room, unsigned floor)
{
	for (unsigned i = 0; i < 21; i++) {
		if (map_doors[floor][i].node < 0)
			break;
		if (map_doors[floor][i].room == room)
			return true;
	}
	return false;
}

// room on the floor plan under (x, y), 0 = none (rooms that cannot be
// entered yet as in HH2D.exe 0x404aa0 / 0x407560)
static int map_plan_room_at(unsigned x, unsigned y)
{
	map_sub_load();
	struct a6_entry *e;
	vector_foreach_p(e, map_sub) {
		if (e->id < 1 || e->id > 22)
			continue;
		if (x < e->x_left || x > e->x_right || y < e->y_top || y > e->y_bot)
			continue;
		int room = e->id;
		if (room == 21 && memory_raw[0x391] == 1)
			room = 16;
		if (room == 18 && memory_raw[0x552] != 1)
			return 0;
		return room;
	}
	return 0;
}

/*
 * Clicked a room on the floor plan: walk to its door at 4x speed (HH2D.exe
 * 0x407150 with speed 2) and enter. A room on the other floor: walk to the
 * stairs first (the original then goes on by itself; here the script takes
 * over at the stairs).
 */
static int map_walk_to_room(int room)
{
	int target = room;
	if (!map_room_on_floor(room, map.floor))
		target = map.floor ? 21 : 17;
	char keys[512];
	int n = map_find_path(target, keys, sizeof(keys));
	if (n < 0) {
		WARNING("map: no way to room %d from point %u", target, map.node);
		return -1;
	}
	unsigned ms = map_step_ms() / 4;
	for (int i = 0; i < n; i++) {
		if (keys[i] == 'U') {
			// straight on (not into a door that may be ahead on the way)
			int next = map.next[map.floor][map.node][map.dir];
			if (next < 0 || next >= MAP_MAX_NODES)
				break;
			map.node = next;
			map_footstep();
			map_ambient_update();
			map_show(map.dir * 2);
			gfx_screen_dirty();
		} else
			map_turn(keys[i] == 'L' ? 1 : -1);
		map_walk_draw(MW_NONE);
		for (uint32_t t0 = SDL_GetTicks(); SDL_GetTicks() - t0 < ms && !input_down(INPUT_SHIFT); )
			vm_delay(8);
	}
	return target;
}

static void debug_map_path(void)
{
	const char *e = getenv("HH_DEBUG_MAP_PATH");
	if (!e || !map_load_graph(map.floor))
		return;
	int room = atoi(e);
	static int prev[MAP_MAX_NODES * 4];
	static char how[MAP_MAX_NODES * 4];
	static int queue[MAP_MAX_NODES * 4];
	for (unsigned i = 0; i < MAP_MAX_NODES * 4; i++)
		prev[i] = -2;
	int start = map.node * 4 + map.dir, qh = 0, qt = 0, found = -1;
	prev[start] = -1;
	queue[qt++] = start;
	while (qh < qt && found < 0) {
		int st = queue[qh++], node = st / 4, dir = st % 4;
		for (unsigned i = 0; i < 21; i++) {
			const struct map_door *d = &map_doors[map.floor][i];
			if (d->node < 0)
				break;
			if (d->room == room && d->node == node && d->dir == dir)
				found = st;
		}
		int nx[3] = { -1, node * 4 + (dir + 1) % 4, node * 4 + (dir + 3) % 4 };
		char hw[3] = { 'U', 'L', 'R' };
		int fw = map.next[map.floor][node][dir];
		if (fw >= 0 && fw < MAP_MAX_NODES)
			nx[0] = fw * 4 + dir;
		for (int k = 0; k < 3; k++) {
			if (nx[k] < 0 || prev[nx[k]] != -2)
				continue;
			prev[nx[k]] = st;
			how[nx[k]] = hw[k];
			queue[qt++] = nx[k];
		}
	}
	if (found < 0) {
		NOTICE("map path: room %d not found from node %u dir %u", room, map.node, map.dir);
		return;
	}
	char keys[512];
	int n = 0;
	for (int st = found; prev[st] >= 0 && n < 511; st = prev[st])
		keys[n++] = how[st];
	for (int i = 0; i < n / 2; i++) {
		char t = keys[i]; keys[i] = keys[n - 1 - i]; keys[n - 1 - i] = t;
	}
	keys[n] = 0;
	NOTICE("map path: node %u dir %u -> room %d: %s", map.node, map.dir, room, keys);
}

static void util_map_select_inner(void)
{
	map_state_from_vars();
	debug_map_path();
	// debugging: HH_MAP_START="point,dir" starts there once
	static bool start_used = false;
	const char *st = getenv("HH_MAP_START");
	if (st && !start_used) {
		unsigned n, d, f = map.floor;
		if (sscanf(st, "%u,%u,%u", &n, &d, &f) >= 2) {
			map.node = n % MAP_MAX_NODES;
			map.dir = d & 3;
			map.floor = f ? 1 : 0;
			map_load_graph(map.floor);
		}
		start_used = true;
	}
	// the table is loaded by Util 1019 (not again after loading a save)
	if (!map.have_itm)
		map_load_itm(0);
	// debugging (automatic play along the walkthrough): HH_DEBUG_ROUTE=1
	// visits the rooms of the current chapter (var4[785]) in the order of
	// the walkthrough, round and round; people in the corridor first.
	if (getenv("HH_DEBUG_ROUTE")) {
		static const uint8_t route[10][12] = {
			// 16 = kitchen (its menu leads to Onigen's room: HH_DEBUG_CHOICE
			// FASMAP16=0), 17 = stairs to the basement, 21 = the ??? door,
			// 20 = the basement training room (the walkthrough's 調教室)
			[1] = { 2, 9, 5, 1, 16 },
			[2] = { 14, 1, 9, 16, 21, 20, 18 },
			[3] = { 5, 9, 13, 3, 12, 19, 16, 16, 16, 16 },
			[4] = { 5, 9, 11, 2, 16, 14 },
			[5] = { 10, 11, 3, 16, 6, 5, 9 },
			[6] = { 14, 1, 20, 18, 1 },
			[7] = { 3, 5, 1, 8, 3 },
			[8] = { 13, 8, 19, 2, 16 },
			[9] = { 8, 8, 2 },
		};
		static unsigned pos[10];
		map_load_graph(map.floor);
		map_show(map.dir * 2);
		gfx_screen_dirty();
		unsigned ch = memory_raw[VAR4_OFF + 785];
		if (ch > 9)
			ch = 9;
		int room;
		static int last_person = -1;
		int person = map_nr_people ? (int)map_people[rand() % map_nr_people].id : -1;
		if (person >= 0 && person != last_person && rand() % 3 == 0) {
			room = last_person = person;
		} else {
			last_person = -1;
			unsigned len = 0;
			while (len < 12 && route[ch][len])
				len++;
			room = len ? route[ch][pos[ch] % len] : 1;
			// stuck (three rounds without a new chapter): mix in random rooms
			if (len && pos[ch] >= 3 * len && rand() % 2) {
				unsigned k = rand() % (map_room_count() + 4);
				room = k < map_room_count() ? (int)map_room_id(k) : (rand() % 2 ? 19 : 20);
			}
			static unsigned floor_tries;
			bool basement = room == 19 || room == 20 || room == 22;
			if (basement != (map.floor == 1) && floor_tries < 2) {
				// change floors first (may not be open yet: give up after 2 tries)
				room = map.floor == 1 ? 21 : 17;
				floor_tries++;
			} else {
				if (basement != (map.floor == 1))
					room = map.floor == 1 ? 21 : 1;
				floor_tries = 0;
				pos[ch]++;
			}
		}
		NOTICE("map: route ch %u -> %d", ch, room);
		mem_set_var32(12, room);
		return;
	}
	// debugging (automatic play): HH_DEBUG_MAP_RANDOM=1 picks a random room
	if (getenv("HH_DEBUG_MAP_RANDOM")) {
		map_load_graph(map.floor);
		map_show(map.dir * 2);
		gfx_screen_dirty();
		int r = rand() % (map_room_count() + 2);
		int room = r < (int)map_room_count() ? (int)map_room_id(r)
			: map_nr_people ? (int)map_people[rand() % map_nr_people].id : 1;
		NOTICE("map: random choice %d", room);
		mem_set_var32(12, room);
		return;
	}
	if (!map_load_graph(map.floor)) {
		// no graph: fall back to the room list
		int room = map_room_list();
		mem_set_var32(12, room < 0 ? 100 : room);
		return;
	}
	map_show(map.dir * 2);
	gfx_screen_dirty();
	map_ambient_update();

	int result = -1, hover = MW_NONE, last = -2;
	input_wait_until_up(INPUT_ACTIVATE);
	input_wait_until_up(INPUT_CANCEL);
	while (result < 0) {
		unsigned cx, cy;
		cursor_get_pos(&cx, &cy);
		hover = map_walk_hit(cx, cy);
		if (hover != last) {
			map_walk_draw(hover);
			last = hover;
		}
		int action = MW_NONE;
		if (input_down(INPUT_CANCEL)) {
			input_wait_until_up(INPUT_CANCEL);
			result = 100;
			break;
		} else if (input_down(INPUT_UP)) {
			action = MW_FWD;
		} else if (input_down(INPUT_DOWN)) {
			action = MW_BACK;
		} else if (input_down(INPUT_LEFT)) {
			action = MW_LEFT;
		} else if (input_down(INPUT_RIGHT)) {
			action = MW_RIGHT;
		} else if (input_down(INPUT_ACTIVATE)) {
			cursor_get_pos(&cx, &cy);
			action = map_walk_hit(cx, cy);
			input_wait_until_up(INPUT_ACTIVATE);
		}
		int room = 0;
		if (action >= MW_FWD && action < MW_PERSON) {
			// show the pressed picture for a moment (as the original does)
			mw_pressed = action;
			map_walk_draw(action);
			gfx_update();
			vm_delay(80);
			mw_pressed = MW_NONE;
		}
		switch (action) {
		case MW_FWD:
			if (map_step(false, &room) < 0)
				result = room;
			break;
		case MW_BACK:
			map_step(true, &room);
			break;
		case MW_LEFT:
			map_turn(1);
			break;
		case MW_RIGHT:
			map_turn(-1);
			break;
		case MW_LIST:
			gfx_overlay_disable(2);
			room = map_room_list();
			if (room > 0) {
				// stand at its door, as the original does after walking there
				for (unsigned f = 0; f < 2; f++) {
					for (unsigned i = 0; i < 21; i++) {
						if (map_doors[f][i].room == room && f == map.floor) {
							map.node = map_doors[f][i].node;
							map.dir = map_doors[f][i].dir;
							break;
						}
					}
				}
				result = room;
			}
			map_show(map.dir * 2);
			break;
		case MW_PERSON: {
			int i = map_person_here();
			if (i >= 0)
				result = map_people[i].id;
			break;
		}
		default:
			if (action >= MW_ROOM) {
				int r = map_walk_to_room(action - MW_ROOM);
				if (r > 0)
					result = r;
			} else if (action > MW_SPOT) {
				result = map_examine(action - MW_SPOT);
			}
			break;
		}
		if (action != MW_NONE && action < MW_SPOT && action >= 0) {
			last = -2;
			// keep moving while an arrow key is held: the original waits
			// MSpeed time per step (Shift: no wait)
			unsigned ms = action == MW_LEFT || action == MW_RIGHT ? 120 : map_step_ms();
			ms = ms > 80 ? ms - 80 : 0; // the pressed picture took 80 ms
			for (uint32_t t0 = SDL_GetTicks(); SDL_GetTicks() - t0 < ms && !input_down(INPUT_SHIFT); )
				vm_delay(8);
		}
		vm_peek();
		vm_delay(16);
	}
	gfx_overlay_disable(2);
	gfx_screen_dirty();
	map_state_to_vars();
	mem_set_var32(12, result);
}

/*
 * Map commands used by the scripts (HH2D.exe Util 1010-1018):
 *   1010/1011 1st floor / basement, 1012 n forward, 1013 n back,
 *   1014 n turn right, 1015 n turn left, 1017 (point, ?) go to a point,
 *   1018 (door index, ?) stand at a door.
 */
static bool screen_record_exists(uint16_t id);

static void map_view_to_screen(void)
{
	bool ok = map_draw_view(map.floor, map_variant(), map.node, map.dir * 2, BACK_SURFACE);
	if (getenv("HH_DEBUG_UTIL"))
		NOTICE("map view to screen: floor %u node %u dir %u: %s", map.floor, map.node, map.dir, ok ? "ok" : "none");
	if (ok)
		gfx_copy(0, 0, 640, 480, BACK_SURFACE, 0, 0, 0);
}

static void util_map_command(unsigned no, struct param_list *params)
{
	map_state_from_vars();
	int room;
	unsigned n = param_or(params, 1, 1);
	switch (no) {
	// HH2D jump table 0x425038: 1007 -> 0x405e70(1), 1008 -> 0x405e70(0);
	// FASMAPBASE takes the stairs with var4[2020] = 1; Util(1007), and
	// FASUNDERMAP comes back with var4[2020] = 0; Util(1008)
	case 1007: // into the basement
		map.floor = 1; map.node = 0; map.dir = 2;
		break;
	case 1008: // back on the 1st floor (at the basement stairs)
		map.floor = 0; map.node = 58; map.dir = 0;
		break;
	case 1010: map.floor = 0; break;
	case 1011: map.floor = 1; break;
	case 1012:
		map_load_graph(map.floor);
		for (unsigned i = 0; i < n; i++)
			map_step(false, &room);
		break;
	case 1013:
		map_load_graph(map.floor);
		for (unsigned i = 0; i < n; i++)
			map_step(true, &room);
		break;
	case 1014:
		for (unsigned i = 0; i < n; i++)
			map_turn(-1);
		break;
	case 1015:
		for (unsigned i = 0; i < n; i++)
			map_turn(1);
		break;
	case 1017:
		map.node = param_or(params, 1, 0) % MAP_MAX_NODES;
		break;
	case 1018: {
		unsigned i = param_or(params, 1, 0);
		if (i < 21 && map_doors[map.floor][i].node >= 0) {
			map.node = map_doors[map.floor][i].node;
			map.dir = map_doors[map.floor][i].dir;
		}
		break;
	}
	}
	// HH2D walks there (0x407310 -> 0x403f30, views drawn by 0x401980):
	// the corridor ends up on the screen, not in the background surface
	if (no == 1017 || no == 1018)
		map_view_to_screen();
	map_state_to_vars();
}

/*
 * Util 8000: tools (items).
 *   (8000, 1, tool, grade): "got a tool" (after Util 80(1) drew the grade).
 *     item_get.gcc: frame at (0,0,415,128), icons 92x92 at
 *     (tool * 92, 132 + grade * 92); tools: anal drill, zuiki, vibrator,
 *     riding whip, bamboo, candle, diuretic, enema; grades 2nd/1st/special.
 *   (8000, 0, ...) tool selection and (8000, 2) the tool list are screens of
 *   their own in HH2D.exe (item_sel.gcc) - not done yet.
 */
static const char *item_names[8] = { "애널 드릴", "토란 줄기", "바이브", "승마 채찍",
	"청죽", "양초", "이뇨제", "관장기" };
static const char *item_grades[3] = { "2급", "1급", "특급" };

/*
 * Tools owned (our own record: where HH2D.exe keeps them was not found).
 * Bit g of item_owned[t] = tool t of grade g. Saved next to the save slot as
 * SAVEHANAHEBI/ITEM%03u.dat; cleared at the title screen.
 */
static uint8_t item_owned[8];
static const char *save_path(const char *fmt, unsigned no);

/*
 * Scripts that called the current one (our own record, CALL%03u.dat: one
 * "name ip" line per frame, outermost first). A load restarts only the saved
 * script; without this, a save made inside a called scene (e.g. CHA_NYOU02
 * from the training menu) ended the game when that scene returned.
 */
static void calls_write(unsigned no)
{
	struct vm_resume_frame frames[VM_MAX_RESUME];
	unsigned n = vm_call_stack_export(frames, VM_MAX_RESUME);
	const char *path = save_path("CALL%03u.dat", no);
	if (!n) {
		remove(path);
		return;
	}
	FILE *f = file_open_utf8(path, "wb");
	if (!f)
		return;
	for (unsigned i = 0; i < n; i++)
		fprintf(f, "%s %u\n", frames[i].mes_name, frames[i].ip);
	fclose(f);
}

static void calls_read(unsigned no)
{
	struct vm_resume_frame frames[VM_MAX_RESUME];
	unsigned n = 0;
	FILE *f = file_open_utf8(save_path("CALL%03u.dat", no), "rb");
	if (f) {
		char name[32];
		unsigned ip;
		while (n < VM_MAX_RESUME && fscanf(f, "%31s %u", name, &ip) == 2) {
			snprintf(frames[n].mes_name, sizeof(frames[n].mes_name), "%s", name);
			frames[n].ip = ip;
			n++;
		}
		fclose(f);
	}
	vm_call_stack_set_resume(frames, n);
}

static void items_write(unsigned no)
{
	FILE *f = file_open_utf8(save_path("ITEM%03u.dat", no), "wb");
	if (f) {
		fwrite(item_owned, sizeof(item_owned), 1, f);
		fclose(f);
	}
	calls_write(no);
}

static void items_read(unsigned no)
{
	calls_read(no);
	memset(item_owned, 0, sizeof(item_owned));
	FILE *f = file_open_utf8(save_path("ITEM%03u.dat", no), "rb");
	if (f) {
		if (fread(item_owned, 1, sizeof(item_owned), f) != sizeof(item_owned))
			memset(item_owned, 0, sizeof(item_owned));
		fclose(f);
	}
}

// how to play the training mini games (the original only has a Japanese
// picture for this, in the free training screen)
static void minigame_help(void)
{
	const char *lines[] = {
		"[밧줄] 시작을 누르면 분홍 아이콘이 밧줄을 따라 움직입니다.",
		"아이콘이 매듭에 오면 클릭. 긴 매듭은 끝까지 누르고 있다 떼기.",
		"甲 좋음 · 乙 보통 · 丙 나쁨. 아이콘이 3번 지나가면 끝.",
		"[과녁] 몸에 나타난 과녁을 고리가 줄어드는 동안 클릭.",
		"과녁이 아닌 곳을 누르거나 놓치면 실패. 5번 하면 끝.",
		"중단 = 그만두기. 잘할수록 조교 경험치가 많이 오릅니다.",
		"닫기",
	};
	choice_run(lines, sizeof(lines) / sizeof(*lines));
}

/*
 * Util 8000(0, person, again): choose a tool for training. var32[8] =
 * tool * 3 + grade + 1, 25 breasts / 26 mouth (no tool), 513 = choose another person, 514 = end training,
 * 515 = right click (system menu; the script calls again with again = 1).
 */
static void util_item_select(unsigned person)
{
	// the mini game switch of the original screen, kept in var4[4250]
	// (the script stores var16[12] there): 0 = played, 1 = automatic
	bool mini_auto = mem_get_var4(4250) == 1;
again:;
	const char *items[8 * 3 + 6];
	int codes[8 * 3 + 6];
	char labels[8 * 3][48];
	unsigned n = 0;
	for (unsigned t = 0; t < 8; t++) {
		for (int g = 2; g >= 0; g--) {
			if (!(item_owned[t] & (1 << g)))
				continue;
			snprintf(labels[n], sizeof(labels[n]), "%s (%s)", item_names[t], item_grades[g]);
			items[n] = labels[n];
			codes[n++] = t * 3 + g + 1;
		}
	}
	// 25/26 need no tool (CHECK_*.MES: paizuri / fella scenes; the scripts
	// themselves refuse when the stage is too low). Chako has neither.
	if (person < 4) {
		items[n] = "가슴으로 조교 (파이즈리)";
		codes[n++] = 25;
		items[n] = "입으로 봉사 (펠라치오)";
		codes[n++] = 26;
	}
	items[n] = mini_auto ? "미니게임: 자동  (누르면 직접 하기로)" : "미니게임: 직접 하기  (누르면 자동으로)";
	codes[n++] = -1;
	items[n] = "미니게임 조작 설명";
	codes[n++] = -2;
	items[n] = "다른 상대 고르기";
	codes[n++] = 513;
	items[n] = "조교 끝내기";
	codes[n++] = 514;
	int r = choice_run(items, n);
	if (r >= 0 && codes[r] == -1) {
		mini_auto = !mini_auto;
		goto again;
	}
	if (r >= 0 && codes[r] == -2) {
		minigame_help();
		goto again;
	}
	mem_set_var32(8, r < 0 ? 515 : codes[r]);
	/*
	 * var16[12]: the training mini game, 1 = automatic (the scripts then
	 * give a score of 3: System.var16[200] = 3), 0 = played (Util 66/67,
	 * score 0..7 from the hit rate, HH2D.exe 0x42e6e0).
	 */
	mem_set_var16(12, mini_auto ? 1 : 0);
}

static void util_item_get(unsigned tool, unsigned grade)
{
	if (tool < 8 && grade < 3)
		item_owned[tool] |= 1 << grade;
	struct cg *cg = hh_cg_load("item_get.gcc");
	SDL_Surface *ov = gfx_get_overlay(2);
	SDL_CALL(SDL_FillRect, ov, NULL, SDL_MapRGBA(ov->format, 0, 0, 0, 120));
	const int px = 112, py = 176;
	if (cg && !cg->palette && cg->metrics.bpp != 8 && cg->metrics.h >= 408) {
		SDL_Surface *tmp = SDL_CreateRGBSurfaceWithFormatFrom(cg->pixels, cg->metrics.w,
				cg->metrics.h, 32, cg->metrics.w * 4, SDL_PIXELFORMAT_RGBA32);
		SDL_SetSurfaceBlendMode(tmp, SDL_BLENDMODE_BLEND);
		SDL_Rect fsrc = { 0, 0, 415, 128 }, fdst = { px, py, 415, 128 };
		SDL_BlitSurface(tmp, &fsrc, ov, &fdst);
		if (tool < 8 && grade < 3) {
			SDL_Rect isrc = { tool * 92, 132 + grade * 92, 92, 92 };
			SDL_Rect idst = { px + 20, py + 18, 92, 92 };
			SDL_BlitSurface(tmp, &isrc, ov, &idst);
		}
		SDL_FreeSurface(tmp);
	} else {
		SDL_Rect r = { px, py, 415, 128 };
		SDL_CALL(SDL_FillRect, ov, &r, SDL_MapRGBA(ov->format, 60, 0, 0, 230));
	}
	if (cg)
		cg_free(cg);

	gfx_fill(0, 0, 640, 480, WORK_SURFACE, 0);
	gfx_text_set_colors(0, 0xffffff);
	gfx_text_set_size(20, 0);
	char line[64];
	if (tool < 8)
		snprintf(line, sizeof(line), "%s (%s)", item_names[tool], grade < 3 ? item_grades[grade] : "?");
	else
		snprintf(line, sizeof(line), "도구 %u", tool);
	work_text(px + 130, py + 36, line);
	gfx_text_set_size(18, 0);
	work_text(px + 130, py + 74, "도구를 손에 넣었다.");
	SDL_Surface *ts = gfx_get_surface(WORK_SURFACE);
	SDL_Rect area = { px, py, 415, 128 };
	SDL_CALL(SDL_SetColorKey, ts, SDL_TRUE, SDL_MapRGB(ts->format, 0, 0, 0));
	SDL_CALL(SDL_BlitSurface, ts, &area, ov, &area);
	SDL_CALL(SDL_SetColorKey, ts, SDL_FALSE, 0);
	gfx_overlay_enable(2);
	gfx_screen_dirty();

	input_wait_until_up(INPUT_ACTIVATE);
	input_wait_until_up(INPUT_CANCEL);
	while (!input_down(INPUT_ACTIVATE) && !input_down(INPUT_CANCEL) && !input_down(INPUT_CTRL)) {
		vm_peek();
		vm_delay(16);
	}
	input_wait_until_up(INPUT_ACTIVATE);
	input_wait_until_up(INPUT_CANCEL);
	gfx_overlay_disable(2);
	gfx_screen_dirty();
}

/*
 * Util 61: choose who to train (HH2D.exe 0x42c690). var32[9] = 0 Shizuko,
 * 1 Keiko, 2 Kyoko, 3 Mitsuko, 4 Chako; 0xffff = [end training];
 * 5 = right click (the script opens the system menu and asks again).
 * Who is shown depends on story flags (bytes of the memory):
 *   0x516 == 1                       -> c_sel4.gcc: 0, 1, 2, 3
 *   else 0x4f0, 0x4f9, 0x4f4 == 1 and (0x553 == 1 or 0x526 == 1)
 *                                    -> c_sel3.gcc: 4, 2, 3
 *   else 0x4f0, 0x4f9, 0x4f4 == 1    -> c_sel2.gcc: 4, 2
 *   else 0x553 == 1                  -> c_sel2b.gcc: 4, 3
 *   else                             -> c_sel2.gcc (first figure): 4
 * A person can't be chosen when (a == 1 && b == 0) for one of her flag pairs.
 */
struct csel_person { unsigned char a1, b1, a2, b2; };
static const struct csel_person csel_flags[5] = {
	{ 0x61, 0xb7, 0x00, 0x00 }, // Shizuko (0x661/0x6b7)
	{ 0x62, 0xb8, 0x63, 0xb9 },
	{ 0x64, 0xba, 0x65, 0xbb },
	{ 0x66, 0xbc, 0x67, 0xbd },
	{ 0x00, 0x00, 0x00, 0x00 }, // Chako: always
};

static bool csel_enabled(unsigned who)
{
	const struct csel_person *f = &csel_flags[who];
	if (f->a1 && memory_raw[0x600 + f->a1] == 1 && memory_raw[0x600 + f->b1] == 0)
		return false;
	if (f->a2 && memory_raw[0x600 + f->a2] == 1 && memory_raw[0x600 + f->b2] == 0)
		return false;
	return true;
}

#define CSEL_BTN_X 523
#define CSEL_BTN_Y 431
#define CSEL_BTN_W 100
#define CSEL_BTN_H 34

static void util_choose_person(void)
{
	static const char *names[5] = { "시즈코", "케이코", "쿄코", "미츠코", "체코" };
	// debugging: HH_DEBUG_POKE="0x516:1,..." sets memory bytes first
	const char *poke = getenv("HH_DEBUG_POKE");
	if (poke) {
		char *buf = xstrdup(poke);
		for (char *t = strtok(buf, ","); t; t = strtok(NULL, ",")) {
			unsigned long a = strtoul(t, NULL, 0);
			char *c = strchr(t, ':');
			if (c && a < sizeof(struct memory))
				memory_raw[a] = strtoul(c + 1, NULL, 0);
		}
		free(buf);
	}
	const char *sheet;
	unsigned who[4], n;
	const uint8_t *m = memory_raw;
	bool three_ok = m[0x4f0] == 1 && m[0x4f9] == 1 && m[0x4f4] == 1;
	if (m[0x516] == 1) {
		sheet = "c_sel4.gcc"; n = 4;
		who[0] = 0; who[1] = 1; who[2] = 2; who[3] = 3;
	} else if (three_ok && (m[0x553] == 1 || m[0x526] == 1)) {
		sheet = "c_sel3.gcc"; n = 3;
		who[0] = 4; who[1] = 2; who[2] = 3;
	} else if (three_ok) {
		sheet = "c_sel2.gcc"; n = 2;
		who[0] = 4; who[1] = 2;
	} else if (m[0x553] == 1) {
		sheet = "c_sel2b.gcc"; n = 2;
		who[0] = 4; who[1] = 3;
	} else {
		sheet = "c_sel2.gcc"; n = 1;
		who[0] = 4;
	}

	// cut the figures out of the sheet (separated by transparent columns)
	struct cg *cg = hh_cg_load(sheet);
	SDL_Surface *fig[4] = {0};
	int fy = 0;
	if (cg && !cg->palette && cg->metrics.bpp != 8) {
		int w = cg->metrics.w, h = cg->metrics.h;
		fy = cg->metrics.y;
		unsigned k = 0;
		int start = -1;
		for (int x = 0; x <= w && k < n; x++) {
			bool opaque = false;
			if (x < w) {
				for (int y = 0; y < h; y += 3) {
					if (cg->pixels[(y * w + x) * 4 + 3]) {
						opaque = true;
						break;
					}
				}
			}
			if (opaque && start < 0)
				start = x;
			if (!opaque && start >= 0) {
				if (x - start > 40) {
					fig[k] = SDL_CreateRGBSurfaceWithFormat(0, x - start, h, 32, SDL_PIXELFORMAT_RGBA32);
					for (int y = 0; y < h; y++)
						memcpy((uint8_t*)fig[k]->pixels + y * fig[k]->pitch,
								cg->pixels + (y * w + start) * 4, (x - start) * 4);
					SDL_SetSurfaceBlendMode(fig[k], SDL_BLENDMODE_BLEND);
					k++;
				}
				start = -1;
			}
		}
	}
	if (cg)
		cg_free(cg);

	// spread the figures over the screen (they overlap like in the original)
	int fx[4], total = 0;
	for (unsigned i = 0; i < n; i++)
		total += fig[i] ? fig[i]->w : 200;
	int overlap = n > 1 ? max(0, (total - 600) / (int)(n - 1)) : 0;
	int x = n == 1 ? (640 - (fig[0] ? fig[0]->w : 200)) / 2 : 20 - (total - (n - 1) * overlap > 600 ? 0 : 0);
	if (n > 1)
		x = (640 - (total - (int)(n - 1) * overlap)) / 2;
	for (unsigned i = 0; i < n; i++) {
		fx[i] = x;
		x += (fig[i] ? fig[i]->w : 200) - overlap;
	}

	int hover = -2, last = -3, result = -1;
	input_wait_until_up(INPUT_ACTIVATE);
	input_wait_until_up(INPUT_CANCEL);
	while (result < 0) {
		unsigned cx, cy;
		cursor_get_pos(&cx, &cy);
		// hit test: the button, then the figures front to back
		hover = -1;
		if ((int)cx >= CSEL_BTN_X && (int)cx < CSEL_BTN_X + CSEL_BTN_W
				&& (int)cy >= CSEL_BTN_Y && (int)cy < CSEL_BTN_Y + CSEL_BTN_H) {
			hover = 100;
		} else {
			for (unsigned i = 0; i < n; i++) {
				int w = fig[i] ? fig[i]->w : 200;
				if ((int)cx >= fx[i] + 10 && (int)cx < fx[i] + w - 10 && (int)cy >= 40
						&& csel_enabled(who[i])) {
					// the figure on the left is in front
					hover = i;
					break;
				}
			}
		}
		if (hover != last) {
			last = hover;
			SDL_Surface *ov = gfx_get_overlay(2);
			SDL_CALL(SDL_FillRect, ov, NULL, SDL_MapRGBA(ov->format, 0, 0, 0, 0));
			// back to front: right to left, the hovered one last
			for (int i = n - 1; i >= 0; i--) {
				if (i == hover || !fig[i])
					continue;
				SDL_Rect d = { fx[i], 26 + fy - 26, fig[i]->w, fig[i]->h };
				d.y = 480 - fig[i]->h;
				Uint8 c = csel_enabled(who[i]) ? (hover >= 0 && hover < 100 ? 150 : 220) : 70;
				SDL_SetSurfaceColorMod(fig[i], c, c, c);
				SDL_BlitSurface(fig[i], NULL, ov, &d);
			}
			if (hover >= 0 && hover < 100 && fig[hover]) {
				SDL_Rect d = { fx[hover], 480 - fig[hover]->h, fig[hover]->w, fig[hover]->h };
				SDL_SetSurfaceColorMod(fig[hover], 255, 255, 255);
				SDL_BlitSurface(fig[hover], NULL, ov, &d);
			}
			gfx_fill(0, 0, 640, 480, WORK_SURFACE, 0);
			gfx_text_set_colors(0, 0xffffff);
			gfx_text_set_size(20, 0);
			SDL_Rect bar = { 0, 6, 640, 34 };
			SDL_CALL(SDL_FillRect, ov, &bar, SDL_MapRGBA(ov->format, 60, 0, 0, 200));
			const char *title = "조교할 상대를 고르세요";
			if (hover >= 0 && hover < 100)
				title = names[who[hover]];
			work_text((640 - (int)text_width(title)) / 2, 12, title);
			SDL_Rect b = { CSEL_BTN_X, CSEL_BTN_Y, CSEL_BTN_W, CSEL_BTN_H };
			SDL_Rect in = { b.x + 2, b.y + 2, b.w - 4, b.h - 4 };
			SDL_CALL(SDL_FillRect, ov, &b, SDL_MapRGBA(ov->format, hover == 100 ? 240 : 170, 40, 40, 240));
			SDL_CALL(SDL_FillRect, ov, &in, SDL_MapRGBA(ov->format, hover == 100 ? 120 : 40, 10, 10, 230));
			gfx_text_set_size(16, 0);
			work_text(b.x + (b.w - (int)text_width("조교 끝내기")) / 2, b.y + 9, "조교 끝내기");
			SDL_Surface *ts = gfx_get_surface(WORK_SURFACE);
			SDL_CALL(SDL_SetColorKey, ts, SDL_TRUE, SDL_MapRGB(ts->format, 0, 0, 0));
			SDL_CALL(SDL_BlitSurface, ts, &bar, ov, &bar);
			SDL_CALL(SDL_BlitSurface, ts, &b, ov, &b);
			SDL_CALL(SDL_SetColorKey, ts, SDL_FALSE, 0);
			gfx_overlay_enable(2);
			gfx_screen_dirty();
		}
		if (input_down(INPUT_CANCEL)) {
			input_wait_until_up(INPUT_CANCEL);
			result = 5;
		} else if (input_down(INPUT_ACTIVATE)) {
			input_wait_until_up(INPUT_ACTIVATE);
			last = -3; // recompute at the release position
			cursor_get_pos(&cx, &cy);
			if ((int)cx >= CSEL_BTN_X && (int)cx < CSEL_BTN_X + CSEL_BTN_W
					&& (int)cy >= CSEL_BTN_Y && (int)cy < CSEL_BTN_Y + CSEL_BTN_H) {
				result = 0xffff;
			} else {
				for (unsigned i = 0; i < n; i++) {
					int w = fig[i] ? fig[i]->w : 200;
					if ((int)cx >= fx[i] + 10 && (int)cx < fx[i] + w - 10 && (int)cy >= 40
							&& csel_enabled(who[i])) {
						result = who[i];
						break;
					}
				}
			}
		}
		vm_peek();
		vm_delay(16);
	}
	for (unsigned i = 0; i < n; i++)
		if (fig[i])
			SDL_FreeSurface(fig[i]);
	gfx_overlay_disable(2);
	gfx_screen_dirty();
	mem_set_var32(9, result);
}

/*
 * Settings (Util 10000 in HH2D.exe: its own options screen; on Android there
 * is no config.exe). Values live in the INI settings; our changes are also
 * kept in SAVEHANAHEBI/CONFIG.TXT ("Section.Key=value" lines) and applied at
 * start.
 */
static const struct { const char *label, *section, *key; int min, max, def; } hh_opts[] = {
	{ "음악 크기", "Music", "Volume", 0, 9, 9 },
	{ "효과음 크기", "Effect", "Volume", 0, 9, 9 },
	{ "음성 크기", "Voice", "Volume", 0, 9, 9 },
	{ "음성", "Voice", "IsVoice", 0, 1, 1 },
	{ "자동 진행 빠르기", "MsgMode", "Speed", 0, 9, 5 },
	{ "자동 진행", "MsgMode", "AutoMes", 0, 1, 0 },
	{ "화면 효과 속도", "DispEffect", "Play", 0, 3, 1 },
};

static bool hh_unlock_all(void)
{
	if (getenv("HH_DEBUG_UNLOCK"))
		return true;
	// every replay open from the start unless the launcher turns it off
	// (AI5_OPEN_ALL=0, set in the launcher's settings / the game's ⚙)
	const char *v = getenv("AI5_OPEN_ALL");
	return !v || strcmp(v, "0") != 0;
}

static int hh_opt_get(unsigned i)
{
	const char *v = config_ini_get(hh_opts[i].section, hh_opts[i].key);
	return v ? atoi(v) : hh_opts[i].def;
}

static void hh_config_save(void)
{
	FILE *f = file_open_utf8(save_path("CONFIG.TXT", 0), "wb");
	if (!f)
		return;
	for (unsigned i = 0; i < ARRAY_SIZE(hh_opts); i++)
		fprintf(f, "%s.%s=%d\n", hh_opts[i].section, hh_opts[i].key, hh_opt_get(i));
	fclose(f);
}

static void hh_config_load(void)
{
	FILE *f = file_open_utf8(save_path("CONFIG.TXT", 0), "rb");
	if (!f)
		return;
	char line[128];
	while (fgets(line, sizeof(line), f)) {
		char *dot = strchr(line, '.'), *eq = strchr(line, '=');
		if (!dot || !eq || eq < dot)
			continue;
		*dot = '\0';
		*eq = '\0';
		char *val = eq + 1;
		val[strcspn(val, "\r\n")] = '\0';
		config_ini_set(line, dot + 1, val);
	}
	fclose(f);
}

static void util_config(void)
{
	while (true) {
		char labels[ARRAY_SIZE(hh_opts)][64];
		const char *items[ARRAY_SIZE(hh_opts) + 1];
		for (unsigned i = 0; i < ARRAY_SIZE(hh_opts); i++) {
			int v = hh_opt_get(i);
			if (hh_opts[i].max == 1)
				snprintf(labels[i], sizeof(labels[i]), "%s: %s", hh_opts[i].label, v ? "켜기" : "끄기");
			else
				snprintf(labels[i], sizeof(labels[i]), "%s: %d", hh_opts[i].label, v);
			items[i] = labels[i];
		}
		items[ARRAY_SIZE(hh_opts)] = "돌아가기";
		int r = choice_run(items, ARRAY_SIZE(hh_opts) + 1);
		if (r < 0 || r >= (int)ARRAY_SIZE(hh_opts))
			break;
		// toggles flip; numbers go down by one and wrap around to the maximum
		int v = hh_opts[r].max == 1 ? !hh_opt_get(r) : hh_opt_get(r) - 1;
		if (v < hh_opts[r].min)
			v = hh_opts[r].max;
		char buf[8];
		snprintf(buf, sizeof(buf), "%d", v);
		config_ini_set(hh_opts[r].section, hh_opts[r].key, buf);
		apply_volume(AUDIO_CH_BGM, "Music");
		apply_volume(AUDIO_CH_VOICE0, "Voice");
		for (unsigned k = 0; k < 3; k++)
			apply_volume(AUDIO_CH_SE(k), "Effect");
		hh_config_save();
	}
}

// (8000, 2): the tools we have (display only)
static void util_item_list(void)
{
	const char *items[8 * 3 + 1];
	char labels[8 * 3][48];
	unsigned n = 0;
	for (unsigned t = 0; t < 8; t++) {
		for (int g = 2; g >= 0; g--) {
			if (!(item_owned[t] & (1 << g)))
				continue;
			snprintf(labels[n], sizeof(labels[n]), "%s (%s)", item_names[t], item_grades[g]);
			items[n] = labels[n];
			n++;
		}
	}
	if (!n)
		items[n++] = "가진 도구가 없습니다";
	items[n++] = "돌아가기";
	choice_run(items, n);
}

/*
 * Util 7000: status of the women (HH2D.exe 0x457be0; the original draws
 * status.gcc). Per person p (0 Shizuko .. 3 Mitsuko, 4 Chako):
 *   stage = byte 0x65d + p (Chako: 2), experience with 10 tools at
 *   0x6c0 + p * 10, stage 1/2 done = bytes 0x6aa + p * 2 (+1) == 2,
 *   three u16 values (meaning not confirmed) at 0x2180/0x2188/0x2190/0x2198
 *   (Chako 0x220c): shown in the order HH2D.exe reads them.
 */
static void util_status(void)
{
	static const char *names[5] = { "시즈코", "케이코", "쿄코", "미츠코", "체코" };
	static const char *tools[10] = { "애널 드릴", "토란 줄기 감기", "바이브", "파이즈리",
		"펠라치오", "승마 채찍", "청죽", "양초", "이뇨제", "관장" };
	static const uint16_t param_off[5] = { 0x2180, 0x2188, 0x2190, 0x2198, 0x220c };
	while (true) {
		const char *items[6] = { names[0], names[1], names[2], names[3], names[4], "돌아가기" };
		int p = choice_run(items, 6);
		if (p < 0 || p >= 5)
			break;
		SDL_Surface *ov = gfx_get_overlay(2);
		SDL_CALL(SDL_FillRect, ov, NULL, SDL_MapRGBA(ov->format, 0, 0, 0, 200));
		gfx_fill(0, 0, 640, 480, WORK_SURFACE, 0);
		gfx_text_set_colors(0, 0xffffff);
		gfx_text_set_size(22, 0);
		char line[96];
		unsigned stage = p == 4 ? 2 : memory_raw[0x65d + p];
		snprintf(line, sizeof(line), "%s  —  조교 %u단계", names[p], stage + 1 > 3 ? 3 : stage + 1);
		work_text(40, 24, line);
		gfx_text_set_size(18, 0);
		snprintf(line, sizeof(line), "1단계 완료: %s   2단계 완료: %s",
				memory_raw[0x6aa + p * 2] == 2 ? "예" : "아니오",
				memory_raw[0x6ab + p * 2] == 2 ? "예" : "아니오");
		work_text(40, 64, line);
		const uint8_t *pv = memory_raw + param_off[p];
		snprintf(line, sizeof(line), "수치: %u / %u / %u", le_get16(pv, 0), le_get16(pv, 2), le_get16(pv, 4));
		work_text(40, 94, line);
		work_text(40, 134, "도구별 조교 경험");
		for (unsigned t = 0; t < 10; t++) {
			snprintf(line, sizeof(line), "%s: %u", tools[t], memory_raw[0x6c0 + p * 10 + t]);
			work_text(60 + (t / 5) * 280, 166 + (t % 5) * 30, line);
		}
		work_text(40, 430, "누르면 돌아갑니다");
		SDL_Surface *ts = gfx_get_surface(WORK_SURFACE);
		SDL_CALL(SDL_SetColorKey, ts, SDL_TRUE, SDL_MapRGB(ts->format, 0, 0, 0));
		SDL_CALL(SDL_BlitSurface, ts, NULL, ov, NULL);
		SDL_CALL(SDL_SetColorKey, ts, SDL_FALSE, 0);
		gfx_overlay_enable(2);
		gfx_screen_dirty();
		input_wait_until_up(INPUT_ACTIVATE);
		while (!input_down(INPUT_ACTIVATE) && !input_down(INPUT_CANCEL)) {
			vm_peek();
			vm_delay(16);
		}
		input_wait_until_up(INPUT_ACTIVATE);
		input_wait_until_up(INPUT_CANCEL);
		gfx_overlay_disable(2);
		gfx_screen_dirty();
	}
}

/*
 * Util 15000: menu while replaying a scene (var4[3014] != 0; HH2D.exe shows a
 * menu bar). var16[18]: 2 backlog, 3 hide the message window, 9 settings,
 * 10 end the replay (the script then asks with Util 16000), 11 close.
 * Util 16000: "end the replay?" -> var16[18] = 1 yes, 0 no.
 */
static void util_replay_menu(void)
{
	static const struct { const char *text; unsigned code; } items[] = {
		{ "지난 대사 보기", 2 },
		{ "메시지창 숨기기", 3 },
		{ "환경 설정", 9 },
		{ "회상 끝내기", 10 },
		{ "돌아가기", 11 },
	};
	const char *text[ARRAY_SIZE(items)];
	for (unsigned i = 0; i < ARRAY_SIZE(items); i++)
		text[i] = items[i].text;
	int r = choice_run(text, ARRAY_SIZE(items));
	mem_set_var16(18, r < 0 ? 11 : items[r].code);
}

/*
 * Util 30000: staff roll (HH2D.exe 0x46d4e0; roll01-05.gcc are tall pictures
 * of credits). (30000, 0): roll01, roll02, roll03 then roll04; (30000, 1):
 * roll05 then roll04. Each tall picture scrolls up over black at its own x;
 * roll04 is shown in place. Ctrl/Shift = faster, ESC = skip.
 */
static bool staff_roll_one(const char *name, bool scroll)
{
	struct cg *cg = hh_cg_load(name);
	if (!cg)
		return true;
	if (cg->palette || cg->metrics.bpp == 8) {
		cg_free(cg);
		return true;
	}
	for (size_t i = 0; i < (size_t)cg->metrics.w * cg->metrics.h; i++)
		cg->pixels[i * 4 + 3] = 255;
	SDL_Surface *img = SDL_CreateRGBSurfaceWithFormatFrom(cg->pixels, cg->metrics.w,
			cg->metrics.h, 32, cg->metrics.w * 4, SDL_PIXELFORMAT_RGBA32);
	// the alpha channel of these pictures does not match the text: draw them
	// opaque (their background is black like the screen)
	SDL_SetSurfaceBlendMode(img, SDL_BLENDMODE_NONE);
	SDL_Surface *ov = gfx_get_overlay(2);
	bool go_on = true;
	int y = scroll ? 480 : cg->metrics.y;
	uint32_t shown = SDL_GetTicks();
	while (true) {
		SDL_CALL(SDL_FillRect, ov, NULL, SDL_MapRGBA(ov->format, 0, 0, 0, 255));
		SDL_Rect d = { cg->metrics.x, y, cg->metrics.w, cg->metrics.h };
		SDL_BlitSurface(img, NULL, ov, &d);
		gfx_overlay_enable(2);
		gfx_screen_dirty();
		vm_peek();
		vm_delay(20);
		if (input_down(INPUT_CANCEL)) {
			input_wait_until_up(INPUT_CANCEL);
			go_on = false;
			break;
		}
		if (scroll) {
			y -= input_down(INPUT_CTRL) || input_down(INPUT_SHIFT) ? 4 : 1;
			if (y + (int)cg->metrics.h < 0)
				break;
		} else if (SDL_GetTicks() - shown > 4000 || input_down(INPUT_ACTIVATE)) {
			break;
		}
	}
	SDL_FreeSurface(img);
	cg_free(cg);
	return go_on;
}

static void util_staff_roll(unsigned which)
{
	if (which == 0) {
		if (staff_roll_one("roll01.gcc", true) && staff_roll_one("roll02.gcc", true)
				&& staff_roll_one("roll03.gcc", true))
			staff_roll_one("roll04.gcc", false);
	} else {
		if (staff_roll_one("roll05.gcc", true))
			staff_roll_one("roll04.gcc", false);
	}
	gfx_overlay_disable(2);
	gfx_screen_dirty();
	// HH2D.exe does not set a result
}

/*
 * Util 1027 (escape ending, FAS_ENDESC.MES; HH2D.exe 0x474540 class):
 * tanuki.a6 is a 640x480 area map over the picture the script has drawn;
 * hovering lights an area up, clicking one ends with var32[18] = 1 for
 * area 0 (the right place) and 0 for the others.
 */
static void util_tanuki(void)
{
	struct archive_data *a6 = asset_data_load("tanuki.a6");
	if (!a6 || a6->size < 640 * 480) {
		if (a6)
			archive_data_release(a6);
		mem_set_var32(18, 1);
		return;
	}
	const uint8_t *areas = a6->data;
	int last = -2;
	input_wait_until_up(INPUT_ACTIVATE);
	while (true) {
		unsigned cx, cy;
		cursor_get_pos(&cx, &cy);
		int hover = cx < 640 && cy < 480 && areas[cy * 640 + cx] != 0xff ? areas[cy * 640 + cx] : -1;
		if (hover != last) {
			last = hover;
			SDL_Surface *ov = gfx_get_overlay(2);
			SDL_CALL(SDL_FillRect, ov, NULL, SDL_MapRGBA(ov->format, 0, 0, 0, 0));
			if (hover >= 0) {
				SDL_LockSurface(ov);
				uint32_t c = SDL_MapRGBA(ov->format, 255, 255, 255, 60);
				for (int y = 0; y < 480; y++) {
					uint32_t *d = (uint32_t*)((uint8_t*)ov->pixels + y * ov->pitch);
					for (int x = 0; x < 640; x++)
						if (areas[y * 640 + x] == hover)
							d[x] = c;
				}
				SDL_UnlockSurface(ov);
			}
			gfx_overlay_enable(2);
			gfx_screen_dirty();
		}
		if (input_down(INPUT_ACTIVATE)) {
			cursor_get_pos(&cx, &cy);
			input_wait_until_up(INPUT_ACTIVATE);
			int v = cx < 640 && cy < 480 ? areas[cy * 640 + cx] : 0xff;
			if (v != 0xff) {
				mem_set_var32(18, v == 0 ? 1 : 0);
				break;
			}
		}
		vm_peek();
		vm_delay(16);
	}
	archive_data_release(a6);
	gfx_overlay_disable(2);
	gfx_screen_dirty();
}


/*
 * Draw text segments onto an RGBA overlay with a dark outline (Korean
 * replacements for notice pictures that only exist in Japanese).
 * Segments: text, color, ... NULL. cx < 0: start at x = -cx, else centered on cx.
 */
static void ov_text(SDL_Surface *ov, int cx, int y, int size, ...)
{
	struct { const char *t; uint32_t c; } seg[8];
	unsigned n = 0;
	va_list ap;
	va_start(ap, size);
	const char *t;
	while (n < 8 && (t = va_arg(ap, const char*))) {
		seg[n].t = t;
		seg[n++].c = va_arg(ap, uint32_t);
	}
	va_end(ap);

	gfx_text_set_size(size, 0);
	int tw = 0;
	for (unsigned i = 0; i < n; i++)
		tw += text_width(seg[i].t);
	int x0 = cx < 0 ? -cx : cx - tw / 2;
	// coverage of each segment: render white on black into the work surface
	uint32_t old_bg, old_fg;
	gfx_text_get_colors(&old_bg, &old_fg);
	gfx_fill(0, 0, 640, 480, WORK_SURFACE, 0);
	gfx_text_set_colors(0, 0xffffff);
	int bounds[9];
	int x = 4;
	for (unsigned i = 0; i < n; i++) {
		bounds[i] = x;
		for (const char *p = seg[i].t; *p; ) {
			int ch;
			p = utf8_next(p, &ch);
			x += gfx_text_draw_glyph(x, 4, WORK_SURFACE, ch);
		}
	}
	bounds[n] = x;
	int h = size + 8, w = x + 4;
	if (w > 640)
		w = 640;
	SDL_Surface *ws = SDL_ConvertSurfaceFormat(gfx_get_surface(WORK_SURFACE), SDL_PIXELFORMAT_RGB24, 0);
	SDL_LockSurface(ov);
	for (int pass = 0; pass < 2; pass++) {
		for (int yy = 0; yy < h; yy++) {
			for (int xx = 0; xx < w; xx++) {
				int a = 0;
				if (pass == 0) {
					for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
						int sx = xx + dx, sy = yy + dy;
						if (sx < 0 || sy < 0 || sx >= w || sy >= h)
							continue;
						a = max(a, ((uint8_t*)ws->pixels)[sy * ws->pitch + sx * 3]);
					}
				} else {
					a = ((uint8_t*)ws->pixels)[yy * ws->pitch + xx * 3];
				}
				if (!a)
					continue;
				int px = x0 - 4 + xx, py = y - 4 + yy;
				if (px < 0 || py < 0 || px >= ov->w || py >= ov->h)
					continue;
				uint32_t c = 0x100404;
				if (pass) {
					unsigned i = 0;
					while (i + 1 < n && xx >= bounds[i + 1])
						i++;
					c = seg[i].c;
				}
				uint32_t *d = (uint32_t*)((uint8_t*)ov->pixels + py * ov->pitch) + px;
				uint8_t r, g, b, da;
				SDL_GetRGBA(*d, ov->format, &r, &g, &b, &da);
				int sr = c >> 16, sg = (c >> 8) & 0xff, sb = c & 0xff;
				r = (r * (255 - a) + sr * a) / 255;
				g = (g * (255 - a) + sg * a) / 255;
				b = (b * (255 - a) + sb * a) / 255;
				da = max(da, a);
				*d = SDL_MapRGBA(ov->format, r, g, b, da);
			}
		}
	}
	SDL_UnlockSurface(ov);
	SDL_FreeSurface(ws);
	gfx_text_set_colors(old_bg, old_fg);
	gfx_text_set_size(mem_get_sysvar16(mes_sysvar16_font_height), 0);
}


// explanation window for dictionary word i (overlay 2), until a click
static void dic_popup(unsigned i)
{
	if (i >= HH_DIC_COUNT)
		return;
	const struct hh_dic_entry *e = &hh_dic[i];
	unsigned lines = 1;
	for (const char *p = e->text; *p; p++)
		lines += *p == '\n';
	int h = 56 + lines * 22, y0 = max(8, (480 - h) / 2 - 40);
	SDL_Surface *ov = gfx_get_overlay(2);
	SDL_CALL(SDL_FillRect, ov, NULL, SDL_MapRGBA(ov->format, 0, 0, 0, 90));
	SDL_Rect box = { 16, y0, 608, h };
	SDL_CALL(SDL_FillRect, ov, &box, SDL_MapRGBA(ov->format, 200, 40, 40, 255));
	SDL_Rect in = { 18, y0 + 2, 604, h - 4 };
	SDL_CALL(SDL_FillRect, ov, &in, SDL_MapRGBA(ov->format, 28, 8, 12, 245));
	ov_text(ov, -34, y0 + 12, 22, e->word, 0xffd860u, NULL);
	char line[256];
	const char *p = e->text;
	for (unsigned l = 0; l < lines; l++) {
		const char *end = strchr(p, '\n');
		size_t n = end ? (size_t)(end - p) : strlen(p);
		if (n >= sizeof(line))
			n = sizeof(line) - 1;
		memcpy(line, p, n);
		line[n] = 0;
		ov_text(ov, -34, y0 + 46 + l * 22, 17, line, 0xf0ece0u, NULL);
		p = end ? end + 1 : p + n;
	}
	gfx_overlay_enable(2);
	gfx_screen_dirty();
	input_wait_until_up(INPUT_ACTIVATE);
	while (!input_down(INPUT_ACTIVATE) && !input_down(INPUT_CANCEL)) {
		vm_peek();
		vm_delay(16);
	}
	input_wait_until_up(INPUT_ACTIVATE);
	input_wait_until_up(INPUT_CANCEL);
	gfx_overlay_disable(2);
	gfx_screen_dirty();
}

// word list (system menu "용어 사전"): pages of 12
static void dic_list(void)
{
	unsigned page = 0;
	const unsigned per = 12, pages = (HH_DIC_COUNT + per - 1) / per;
	char head[64];
	while (true) {
		const char *items[16];
		int codes[16];
		unsigned n = 0;
		for (unsigned i = page * per; i < HH_DIC_COUNT && i < (page + 1) * per; i++) {
			items[n] = hh_dic[i].word;
			codes[n++] = i;
		}
		snprintf(head, sizeof(head), "다음 쪽 (%u/%u)", page + 1, pages);
		items[n] = head;
		codes[n++] = -2;
		items[n] = "닫기";
		codes[n++] = -1;
		int r = choice_run(items, n);
		if (r < 0 || codes[r] == -1)
			return;
		if (codes[r] == -2) {
			page = (page + 1) % pages;
			continue;
		}
		dic_popup(codes[r]);
	}
}

// fill the inside of a notice frame with its own background colour (to erase Japanese text)
static void ov_erase(SDL_Surface *ov, int x0, int y0, int x1, int y1, int sample_x, int sample_y)
{
	SDL_LockSurface(ov);
	uint32_t c = ((uint32_t*)((uint8_t*)ov->pixels + sample_y * ov->pitch))[sample_x];
	for (int y = y0; y < y1; y++) {
		uint32_t *d = (uint32_t*)((uint8_t*)ov->pixels + y * ov->pitch);
		for (int x = x0; x < x1; x++)
			d[x] = c;
	}
	SDL_UnlockSurface(ov);
}

static void hanahebi_util(struct param_list *params)
{
	if (getenv("HH_DEBUG_UTIL") && vm_expr_param(params, 0) != 9000 && vm_expr_param(params, 0) != 504) {
		string str = string_new("");
		for (unsigned i = 0; i < params->nr_params; i++) {
			if (params->params[i].type == MES_PARAM_STRING)
				str = string_concat_fmt(str, "%s\"%s\"", i ? "," : "", params->params[i].str);
			else
				str = string_concat_fmt(str, "%s%u", i ? "," : "", params->params[i].val);
		}
		NOTICE("Util(%s) [%s]", str, mem_mes_name());
		string_free(str);
	}
	if (vm_expr_param(params, 0) == 1001) {
		util_map_select_inner();
		// HH2D draws the walking view into the background surfaces: a
		// person met in the corridor (FASMAP15 etc.) stands in front of the
		// corridor (checked by loading such a save in HH2D.exe under Wine)
		map_draw_view(map.floor, map_variant(), map.node, map.dir * 2, 2);
		map_draw_view(map.floor, map_variant(), map.node, map.dir * 2, 1);
		return;
	}
	if (vm_expr_param(params, 0) == 2000) {
		util_choice();
		return;
	}
	if (util_buttons(vm_expr_param(params, 0), params))
		return;
	switch (vm_expr_param(params, 0)) {
	case 50:
		util_characters(params);
		break;
	case 51:
		util_characters_direct(params);
		break;
	case 23: { // transition speed from AI5WIN.INI [DispEffect] Play -> var16[5]
		const char *v = config_ini_get("DispEffect", "Play");
		static const uint16_t speed[] = { 8, 16, 32, 64 };
		unsigned i = v ? atoi(v) : 1;
		mem_set_var16(5, speed[i < 4 ? i : 1]);
		break;
	}
	case 20: // (HH2D.exe: another mask wipe; the scripts never reach it)
	case 21: { // mask wipe from the back buffer: (21, x, y, w, h, mask no, ?)
		char name[16];
		snprintf(name, sizeof(name), "%02u.msk", (unsigned)param_or(params, 5, 0));
		struct archive_data *msk = asset_data_load(name);
		if (!msk || msk->size < 640 * 480) {
			if (msk)
				archive_data_release(msk);
			gfx_copy(0, 0, 640, 480, BACK_SURFACE, 0, 0, 0);
			break;
		}
		const char *v = config_ini_get("DispEffect", "Play");
		int play = v ? atoi(v) : 1;
		unsigned step = play == 0 ? 8 : play == 1 ? 16 : 32;
		SDL_Surface *dst = gfx_get_surface(0), *src = gfx_get_surface(BACK_SURFACE);
		unsigned bpp = dst->format->BytesPerPixel;
		vm_timer_t timer = vm_timer_create();
		for (unsigned t = step; t < 256 + step && !input_down(INPUT_CTRL); t += step) {
			unsigned lo = t - step, hi = min(t, 256u);
			SDL_LockSurface(dst);
			SDL_LockSurface(src);
			for (unsigned y = 0; y < 480; y++) {
				const uint8_t *m = msk->data + y * 640;
				uint8_t *d = (uint8_t*)dst->pixels + y * dst->pitch;
				const uint8_t *sp = (const uint8_t*)src->pixels + y * src->pitch;
				for (unsigned x = 0; x < 640; x++) {
					if (m[x] >= lo && m[x] < hi)
						memcpy(d + x * bpp, sp + x * bpp, bpp);
				}
			}
			SDL_UnlockSurface(src);
			SDL_UnlockSurface(dst);
			gfx_dirty(0, 0, 0, 640, 480);
			vm_peek();
			vm_timer_tick(&timer, 16);
		}
		archive_data_release(msk);
		gfx_copy(0, 0, 640, 480, BACK_SURFACE, 0, 0, 0);
		break;
	}
	case 2001: { // transition to the back buffer: (2001, 0 = from screen / 1 = from black, n)
		unsigned n = param_or(params, 2, 30);
		if (param_or(params, 1, 0) == 1)
			gfx_fill(0, 0, 640, 480, 0, 0);
		unsigned ms = max(n * 20, 1u);
		gfx_copy(0, 0, 640, 480, 0, 0, 0, FADE_SURFACE);
		uint32_t start = SDL_GetTicks();
		vm_timer_t timer = vm_timer_create();
		while (!input_down(INPUT_CTRL)) {
			uint32_t t = SDL_GetTicks() - start;
			if (t >= ms)
				break;
			gfx_copy(0, 0, 640, 480, FADE_SURFACE, 0, 0, 0);
			gfx_blend(0, 0, 640, 480, BACK_SURFACE, 0, 0, 0, t * 255 / ms);
			vm_peek();
			vm_timer_tick(&timer, 16);
		}
		gfx_copy(0, 0, 640, 480, BACK_SURFACE, 0, 0, 0);
		break;
	}
	case 0: // screen offset (0, x, y): used for shaking
		gfx_display_offset_x = (int32_t)param_or(params, 1, 0);
		gfx_display_offset_y = (int32_t)param_or(params, 2, 0);
		gfx_screen_dirty();
		gfx_update();
		break;
	case 2: { // var4[from..to) = value
		unsigned from = param_or(params, 1, 0), to = param_or(params, 2, 0);
		uint8_t v = param_or(params, 3, 0);
		for (unsigned i = from; i < to && i < VAR4_SIZE; i++)
			memory_raw[VAR4_OFF + i] = v;
		break;
	}
	case 3: // var32[25] = time (ms)
		mem_set_var32(25, SDL_GetTicks());
		break;
	case 4: { // wait until (4, start, ms) has passed (skippable)
		uint32_t start = param_or(params, 1, 0), ms = param_or(params, 2, 0);
		while (SDL_GetTicks() - start < ms) {
			if (input_down(INPUT_CTRL))
				break;
			vm_peek();
			vm_delay(8);
		}
		break;
	}
	case 5:
		util_system_menu();
		break;
	case 64:
		util_room(params);
		break;
	case 60:
		util_scroll(params);
		break;
	case 12000: { // crossfade from surface 4 (old screen) to surface 1 (HH2D.exe 0x421760)
		int n = param_or(params, 1, 5);
		int div = (n * 3 / 15) * 32;
		int step = div > 0 ? 256 / div : 255;
		step = step < 1 ? 1 : step > 255 ? 255 : step;
		const char *v = config_ini_get("DispEffect", "Play");
		int play = v ? atoi(v) : 1;
		if (play == 1)
			step *= 2;
		else if (play == 2)
			step *= 4;
		vm_timer_t timer = vm_timer_create();
		for (int a = step; a < 256 && !input_down(INPUT_CTRL); a += step) {
			gfx_copy(0, 0, 640, 480, 4, 0, 0, 0);
			gfx_blend(0, 0, 640, 480, 1, 0, 0, 0, a);
			vm_peek();
			vm_timer_tick(&timer, 15);
		}
		gfx_copy(0, 0, 640, 480, 1, 0, 0, 0);
		break;
	}
	case 6: case 10: // system menu closed / redraw menu bar
	// map off/on: HH2D 0x4047b0(0/1) stops/starts the map sounds and the
	// overlay; the scripts keep the state in var4[2022] (see 1002)
	case 1005: case 1006:
		break;
	case 1022: // put a person on the map: (1022, node, id, ...)
		map_place_person(param_or(params, 1, 0), param_or(params, 2, 0));
		mem_set_var32(18, 1);
		break;
	case 1023: // remove a person: (1023, node, id)
		map_remove_person(param_or(params, 2, 0));
		break;
	case 1100: // map closed
		map_nr_people = 0;
		break;
	case 1036: case 1037: case 1038: case 1039:
		map_ambient_command(vm_expr_param(params, 0), params);
		break;
	case 1041: // other footsteps: 4 wav names
		for (unsigned k = 0; k < 4; k++) {
			const char *nm = params->nr_params > k + 1 && params->params[k + 1].type == MES_PARAM_STRING
				? params->params[k + 1].str : "hh_179.wav";
			snprintf(map_steps[k], sizeof(map_steps[k]), "%.31s", nm);
		}
		map_custom_steps = true;
		break;
	case 1042:
		map_custom_steps = false;
		break;
	case 1043: { // footsteps from a screen record: "hh_251,hh_251a,hh_252,hh_252a"
		char buf[128];
		snprintf(buf, sizeof(buf), "%s", name_param(params, 1, 1));
		unsigned k = 0;
		for (char *t = strtok(buf, ","); t && k < 4; t = strtok(NULL, ","), k++)
			snprintf(map_steps[k], sizeof(map_steps[k]), "%.26s.wav", t);
		if (k == 4)
			map_custom_steps = true;
		break;
	}
	case 1044: // after the records were replayed (we update the sound on the map)
		break;
	case 1016: case 1030: // not handled by HH2D.exe
		break;
	case 1004: // stop the map sounds
		map_ambient_stop();
		break;
	case 1003: // re-read the map state (the view is not redrawn: HH2D.exe
		// keeps the black background in FAS014, checked under Wine)
		map_state_from_vars();
		break;
	case 1002:
		// re-read the map state from the variables and redraw the view of
		// the current spot as the background (HH2D 0x403520 -> 0x401780).
		// Used by the load redraw (LIBLARY sub 121), which then copies the
		// background surface 1 to the back buffer and fades to it.
		// Checked by loading saves in HH2D.exe under Wine: the corridor
		// comes back when the map screen was set up (screen record 16,
		// restored with Util 1000: FAS003 points 1 and 27 -- also behind a
		// character -- and FAS004 point 64). Gating it on var4[2022] (the
		// script's "map on" flag, Util 1005/1006) was wrong: those points
		// have var4[2022] != 1 (black after load here) and still show the corridor in the original
		map_state_from_vars();
		// The records are replayed in number order, so the characters drawn
		// onto the background with Util 51 (records 2/13) are already there:
		// draw the view as the clean background (surface 2) and put them back
		// on top (FAS022: Keiko in the corridor stayed after loading)
		if (screen_record_exists(16)
				&& map_draw_view(map.floor, map_variant(), map.node, map.dir * 2, 2))
			direct_redraw();
		break;
	case 1019: // examine spot items: (1019, n) 3 = chapter 4 table
		map_load_itm(param_or(params, 1, 0));
		break;
	case 1021: // HH2D.exe: clears byte 0x706
		memory_raw[0x706] = 0;
		break;
	case 1000: // create the map (our map needs no setup)
	case 1009: case 1020: case 1024: case 1025: // no-ops in HH2D.exe
	case 1: case 100: case 111: case 1026: case 1028:  // not handled by HH2D.exe (1 = 3D fades)
		break;
	case 66: // training mini game: rope (hanahebi_minigame.h)
		util_minigame1(params);
		break;
	case 67: // training mini game: targets
		util_minigame2(params);
		break;
	case 80: // (80, 0): a "deck" of 10 bytes at 0x2568, count at 0x2572
		if (param_or(params, 1, 0) == 0) {
			static const uint8_t deck3[10] = { 1, 1 };
			static const uint8_t deck4[10] = { 1, 1, 1 };
			static const uint8_t deck[10] = { 2, 1, 1 };
			unsigned ch = memory_raw[0x391];
			memcpy(memory_raw + 0x2568, ch == 3 ? deck3 : ch == 4 ? deck4 : deck, 10);
			memory_raw[0x2572] = 10;
		} else if (param_or(params, 1, 0) == 1) {
			// draw a random card: var16[8] = card (0 when empty)
			unsigned n = min(memory_raw[0x2572], 10);
			if (!n) {
				mem_set_var16(8, 0);
				break;
			}
			unsigned i = rand() % n;
			mem_set_var16(8, memory_raw[0x2568 + i]);
			memmove(memory_raw + 0x2568 + i, memory_raw + 0x2568 + i + 1, n - i - 1);
			memory_raw[0x2568 + n - 1] = 0;
			memory_raw[0x2572] = n - 1;
		}
		// (80, 2): the original rebuilds its list from 0x2568; ours lives there
		break;
	case 61:
		util_choose_person();
		break;
	case 10000:
		util_config();
		break;
	case 7000:
		util_status();
		break;
	case 15000:
		util_replay_menu();
		break;
	case 30000:
		util_staff_roll(param_or(params, 1, 0));
		break;
	case 1027:
		util_tanuki();
		break;
	case 1031: case 1040: // not handled by HH2D.exe
		break;
	case 1200: // can examine spot n be used? (HH2D.exe 0x4012e0)
		if (!map.have_itm)
			map_load_itm(0);
		{
			unsigned n = param_or(params, 1, 0);
			mem_set_var16(18, memory_raw[0x6fe] && n >= 1 && n <= 0x30
					&& map.itm[map_layout() * 0x30 + n - 1] != 0xff ? 1 : 0);
		}
		break;
	case 82: { // (82, who, stage): "stage done" notice from mes_rank.gcc on surface 4 (HH2D.exe 0x421230)
		unsigned who = param_or(params, 1, 0), stage = param_or(params, 2, 0);
		SDL_Surface *ov = gfx_get_overlay(2);
		SDL_CALL(SDL_FillRect, ov, NULL, SDL_MapRGBA(ov->format, 0, 0, 0, 0));
		SDL_Surface *src = gfx_get_surface(4);
		SDL_BlendMode bm;
		SDL_GetSurfaceBlendMode(src, &bm);
		SDL_SetSurfaceBlendMode(src, SDL_BLENDMODE_NONE);
		const int ox = 24, oy = 180;
		#define PIECE(dx, dy, w, h, sx, sy) do { SDL_Rect r_ = { sx, sy, w, h }, d_ = { ox + (dx), oy + (dy), w, h }; \
			SDL_BlitSurface(src, &r_, ov, &d_); } while (0)
		PIECE(0, 0, 0x250, 0x54, 0, 0);
		if (text_encoding_is_cp949()) {
			static const char *names[] = { "시즈코", "케이코", "쿄코", "미츠코" };
			static const char *num[] = { "2", "3" };
			const char *n = num[stage > 1 ? 1 : stage];
			if (who <= 3)
				ov_text(ov, ox + 296, oy + 28, 22, names[who], 0xf8f0d8u,
						"의 조교가 ", 0xf8f0d8u, n, 0xffd830u, "단계로 올랐습니다.", 0xf8f0d8u, NULL);
			else if (who == 4)
				ov_text(ov, ox + 296, oy + 28, 22, "모리타의 능욕으로 미츠코의 조교가 ", 0xf8f0d8u,
						"2", 0xffd830u, "단계로 올랐습니다.", 0xf8f0d8u, NULL);
			else if (who == 5)
				ov_text(ov, ox + 296, oy + 28, 22, "하자쿠라단의 조교로 쿄코의 조교가 ", 0xf8f0d8u,
						"2", 0xffd830u, "단계로 올랐습니다.", 0xf8f0d8u, NULL);
		} else if (who <= 3) {
			static const int name_x[4] = { 0, 0x50, 0xa0, 0xf0 };
			PIECE(0x60, 0x1c, 0x50, 0x1c, name_x[who], 0x70);
			PIECE(0xb0, 0x1c, 0x128, 0x1c, 0, 0x54);
			PIECE(0x100, 0x1c, 0x18, 0x1c, 0x128 + stage * 0x18, 0x54);
		} else if (who <= 5) {
			PIECE(0x20, 0x1c, 0x210, 0x1c, 0, who == 4 ? 0x8c : 0xa8);
		}
		#undef PIECE
		SDL_SetSurfaceBlendMode(src, bm);
		gfx_overlay_enable(2);
		gfx_screen_dirty();
		uint32_t t0 = SDL_GetTicks();
		while (SDL_GetTicks() - t0 < 2000 && !input_down(INPUT_SHIFT) && !input_down(INPUT_ACTIVATE)) {
			vm_peek();
			vm_delay(16);
		}
		input_wait_until_up(INPUT_ACTIVATE);
		gfx_overlay_disable(2);
		gfx_screen_dirty();
		break;
	}
	case 83: { // show surface 4 (0,0,592,144) at (24,152) until a click (HH2D.exe 0x4215c0)
		SDL_Surface *ov = gfx_get_overlay(2);
		SDL_CALL(SDL_FillRect, ov, NULL, SDL_MapRGBA(ov->format, 0, 0, 0, 0));
		SDL_Surface *src = gfx_get_surface(4);
		SDL_Rect r = { 0, 0, 592, 144 }, d = { 24, 152, 592, 144 };
		SDL_BlendMode bm;
		SDL_GetSurfaceBlendMode(src, &bm);
		SDL_SetSurfaceBlendMode(src, SDL_BLENDMODE_NONE);
		SDL_CALL(SDL_BlitSurface, src, &r, ov, &d);
		SDL_SetSurfaceBlendMode(src, bm);
		if (text_encoding_is_cp949()) {
			// the only picture shown here is mes_item.gcc ("training tools can be searched")
			ov_erase(ov, 24 + 24, 152 + 14, 24 + 568, 152 + 132, 24 + 30, 152 + 20);
			ov_text(ov, 320, 152 + 22, 20, "저택 안에서 「", 0xf8f0d8u, "조교 도구", 0xff6060u,
					"」 탐색이 가능해졌습니다.", 0xf8f0d8u, NULL);
			ov_text(ov, 320, 152 + 60, 16, "실내나 복도에서 「", 0xf0f0f0u, "파란색", 0x6090ffu,
					"」으로 표시되는 곳에는 여러 가지 조교 도구가", 0xf0f0f0u, NULL);
			ov_text(ov, 320, 152 + 82, 16, "놓여 있습니다. 자물쇠가 풀려 들어갈 수 있게 된 방도", 0xf0f0f0u, NULL);
			ov_text(ov, 320, 152 + 104, 16, "늘었으니, 여러 곳을 클릭해 보세요.", 0xf0f0f0u, NULL);
		}
		gfx_overlay_enable(2);
		gfx_screen_dirty();
		input_wait_until_up(INPUT_ACTIVATE);
		while (!input_down(INPUT_ACTIVATE) && !input_down(INPUT_CANCEL) && !input_down(INPUT_SHIFT)) {
			vm_peek();
			vm_delay(16);
		}
		input_wait_until_up(INPUT_ACTIVATE);
		input_wait_until_up(INPUT_CANCEL);
		gfx_overlay_disable(2);
		gfx_screen_dirty();
		break;
	}
	case 16000:
		mem_set_var16(18, confirm("회상을 끝낼까요?") ? 1 : 0);
		break;
	case 8000:
		if (param_or(params, 1, 0) == 1)
			util_item_get(param_or(params, 2, 0), param_or(params, 3, 0));
		else if (param_or(params, 1, 0) == 0)
			util_item_select(param_or(params, 2, 0));
		else if (param_or(params, 1, 0) == 2)
			util_item_list();
		else
			log_unimplemented("Util", 8000, params);
		break;
	case 81: { // var16[8] = 0/1/2 with chance var4[2098] (byte 0x8b2) (HH2D.exe 0x423543)
		unsigned v = memory_raw[0x8b2], ch = memory_raw[0x391];
		unsigned r;
		if (ch == 4 || ch == 5) {
			r = rand() % (ch == 4 ? 60 : 30);
			mem_set_var16(8, r < v ? 1 : 0);
		} else if (rand() % 60 < (int)v) {
			mem_set_var16(8, 2);
		} else {
			r = rand() % 30;
			mem_set_var16(8, r < v ? 1 : 0);
		}
		break;
	}
	case 1007: case 1008:
	case 1010: case 1011: case 1012: case 1013: case 1014: case 1015:
	case 1017: case 1018:
		util_map_command(vm_expr_param(params, 0), params);
		break;
	case 8: // quit
		sys_exit(0);
		break;
	case 9: // back to the title screen
		vm_load_mes("main.mes");
		vm_flag_on(FLAG_RETURN);
		break;
	case 12:
		util_save_screen(param_or(params, 1, 2));
		break;
	case 24:
		util_backlog_view();
		break;
	case 11000:
		// debugging: HH_DEBUG_CALL="image.gcc:util,a,b" loads the image to
		// surface 4 and runs that Util once from the title
		if (getenv("HH_DEBUG_CALL")) {
			static bool called = false;
			char img[64];
			unsigned u, a = 0, b = 0;
			if (!called && sscanf(getenv("HH_DEBUG_CALL"), "%63[^:]:%u,%u,%u", img, &u, &a, &b) >= 2) {
				called = true;
				_sys_load_image(img, 4, 1);
				struct param_list pl = { .nr_params = 3 };
				pl.params[0].type = pl.params[1].type = pl.params[2].type = MES_PARAM_EXPRESSION;
				pl.params[0].val = u;
				pl.params[1].val = a;
				pl.params[2].val = b;
				hanahebi_util(&pl);
			}
		}
		if (getenv("HH_DEBUG_ITEM")) {
			static bool shown = false;
			unsigned t, g;
			if (!shown && sscanf(getenv("HH_DEBUG_ITEM"), "%u,%u", &t, &g) == 2)
				util_item_get(t, g);
			shown = true;
		}
		util_title_menu(param_or(params, 1, 0));
		break;
	case 24000:
		util_music_mode(param_or(params, 2, 0xff));
		break;
	case 21000:
		util_cg_mode();
		break;
	case 20000:
		util_free_training(params);
		break;
	case 23000:
		util_scene_mode(param_or(params, 1, 0));
		break;
	case 22000:
		util_ending_mode(param_or(params, 1, 0));
		break;
	case 504: // [x] icon state (0 normal, 1 highlighted, 2 pressed)
		msgwin_icon_state = min(param_or(params, 1, 0), 2u);
		if (msgwin_visible)
			msgwin_compose();
		break;
	case 9000: // clickable dictionary words in the message window
		switch (param_or(params, 1, 0)) {
		case 0:
			dic_nr_words = 0;
			dic_hover = -1;
			break;
		case 1: {
			int x = param_or(params, 2, 0), y = param_or(params, 3, 0) - MSGWIN_Y;
			unsigned id = 0xffff;
			for (unsigned w = 0; w < dic_nr_words && id == 0xffff; w++) {
				for (unsigned c = 0; c < dic_words[w].nr; c++) {
					SDL_Rect *r = &dic_words[w].r[c];
					if (x >= r->x && x < r->x + r->w && y >= r->y && y < r->y + r->h + 2) {
						id = 0x100 + w;
						break;
					}
				}
			}
			mem_set_var16(10, id);
			break;
		}
		case 2: {
			unsigned id = param_or(params, 2, 0xffff);
			int hover = param_or(params, 3, 0) && id >= 0x100 && id - 0x100 < dic_nr_words ? (int)(id - 0x100) : -1;
			if (hover != dic_hover) {
				dic_hover = hover;
				if (msgwin_visible)
					msgwin_compose();
			}
			break;
		}
		case 3: {
			unsigned id = param_or(params, 2, 0xffff);
			if (id >= 0x100 && id - 0x100 < dic_nr_words)
				dic_popup(dic_words[id - 0x100].idx);
			break;
		}
		}
		break;
	case 502: msgwin_show(); break;
	case 503: msgwin_hide(); break;
	default:
		log_unimplemented("Util", vm_expr_param(params, 0), params);
	}
}

// Util numbers go far beyond GAME_MAX_UTIL (e.g. 503, 12000)
static void hanahebi_stmt_util(void)
{
	struct param_list params = {0};
	game->vm.read_params(&params);
	if (unlikely(params.nr_params < 1))
		VM_ERROR("Util without parameters");
	hanahebi_util(&params);
}

/*
 * System.function[8]: load files
 *   (0, name, offset)    load data file into file_data + offset
 *   (2/3, name)          load a MES library (e.g. LIBLARY.LIB) into its own
 *                        buffer and execute it (defines subroutines)
 */
static void hanahebi_load(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0:
	case 1:
		vm_load_data_file(vm_string_param(params, 1), param_or(params, 2, 0));
		break;
	case 2:
	case 3: {
		const char *name = vm_string_param(params, 1);
		struct archive_data *file = asset_mes_load(name);
		if (!file)
			VM_ERROR("Failed to load library \"%s\"", name);
		uint32_t table_size = file->size >= 4 ? 4 + le_get32(file->data, 0) * 4 : 0;
		if (table_size > file->size)
			VM_ERROR("Invalid library \"%s\"", name);
		size_t code_size = file->size - table_size;
		// never freed: subroutines keep pointing into this buffer
		uint8_t *code = xmalloc(code_size + 1);
		memcpy(code, file->data + table_size, code_size);
		code[code_size] = 0;
		archive_data_release(file);
		struct vm_pointer saved_ip = vm.ip;
		vm.ip.code = code;
		vm.ip.ptr = 0;
		game->vm.exec();
		vm.ip = saved_ip;
		break;
	}
	default:
		log_unimplemented("System.function", 8, params);
	}
}

// System.function[0](): set font size from sysvar16[12],[13]
static void hanahebi_set_font_size(struct param_list *params)
{
	gfx_text_set_size(mem_get_sysvar16(mes_sysvar16_font_height), 0);
}

/*
 * System.function[11]: graphics operations (HH2D.exe 0x46ba00 / 0x450ab0)
 *   (op, src_x, src_y, src_br_x, src_br_y, src_i, dst_x, dst_y, dst_i, ...)
 */
static uint32_t fill_color = 0;
static uint32_t fill_color2 = 0;

static void hanahebi_graphics(struct param_list *params)
{
	unsigned op = vm_expr_param(params, 0);
	int sx = (int16_t)param_or(params, 1, 0);
	int sy = (int16_t)param_or(params, 2, 0);
	int w = ((int16_t)param_or(params, 3, 0) - sx) + 1;
	int h = ((int16_t)param_or(params, 4, 0) - sy) + 1;
	unsigned src_i = param_or(params, 5, 0);
	int dx = (int16_t)param_or(params, 6, 0);
	int dy = (int16_t)param_or(params, 7, 0);
	unsigned dst_i = param_or(params, 8, 0);
	switch (op) {
	case 0: // copy
		gfx_copy(sx, sy, w, h, src_i, dx, dy, dst_i);
		break;
	case 1: // copy with transparent color
		gfx_copy_masked(sx, sy, w, h, src_i, dx, dy, dst_i,
				mem_get_sysvar32(mes_sysvar32_mask_color));
		break;
	case 2: // fill rect on dst_surface
		gfx_fill(sx, sy, w, h, mem_get_sysvar16(mes_sysvar16_dst_surface), fill_color);
		break;
	case 8: // copy color and alpha
		gfx_copy(sx, sy, w, h, src_i, dx, dy, dst_i);
		alpha_copy(sx, sy, w, h, src_i, dx, dy, dst_i);
		break;
	case 0xc:
		gfx_copy(sx, sy, w, h, src_i, dx, dy, dst_i);
		break;
	case 9: // copy with transparent color
		gfx_copy_masked(sx, sy, w, h, src_i, dx, dy, dst_i,
				mem_get_sysvar32(mes_sysvar32_mask_color));
		break;
	case 0xb: // fill dst_surface with color param 7
		gfx_fill(sx, sy, w, h, mem_get_sysvar16(mes_sysvar16_dst_surface),
				param_or(params, 7, 0));
		break;
	case 0xa:
	case 0xd: // clear rect on dst_surface
		gfx_fill(sx, sy, w, h, mem_get_sysvar16(mes_sysvar16_dst_surface), 0);
		break;
	case 6: { // blend: (6, ax, ay, abr_x, abr_y, a_i, bx, by, b_i, dst_x, dst_y, _, alpha)
		unsigned b_i = dst_i;
		int out_x = (int16_t)param_or(params, 9, 0);
		int out_y = (int16_t)param_or(params, 10, 0);
		unsigned alpha = param_or(params, 12, 255);
		gfx_copy(dx, dy, w, h, b_i, out_x, out_y, 0);
		gfx_blend(sx, sy, w, h, src_i, out_x, out_y, 0, min(alpha, 255));
		break;
	}
	default:
		log_unimplemented("System.function", 11, params);
	}
}

// System.function[13](bg, fg): fill color and text color
static void hanahebi_set_colors(struct param_list *params)
{
	fill_color = param_or(params, 0, 0);
	fill_color2 = param_or(params, 1, 0);
	gfx_text_set_colors(fill_color, fill_color2);
}

/*
 * Message window. Text is drawn on surface 9 (640x128, transparent color =
 * fill color 0) and shown at the bottom of the screen over a darkened box.
 * Util(502) shows it, Util(503) hides it.
 * TODO: exact behavior of HH2D.exe (object at +0x21778)
 */
static bool msgwin_visible = false;

// draw the message window into overlay 0 (shown on top of the screen)
/*
 * The [x] icon at the bottom right of the message window (Util 504):
 * clicking it hides the window. Icons are 20x20 in mes.gcc at (0/20/40, 272)
 * for the normal, highlighted and pressed states.
 */
static int msgwin_icon_state = 0;
static SDL_Surface *msgwin_icons = NULL;

static void msgwin_draw_icon(SDL_Surface *ov)
{
	if (!msgwin_icons) {
		struct cg *cg = hh_cg_load("mes.gcc");
		if (!cg || cg->palette || cg->metrics.bpp == 8 || cg->metrics.h < 292) {
			if (cg)
				cg_free(cg);
			return;
		}
		SDL_Surface *tmp = SDL_CreateRGBSurfaceWithFormatFrom(cg->pixels, cg->metrics.w,
				cg->metrics.h, 32, cg->metrics.w * 4, SDL_PIXELFORMAT_RGBA32);
		msgwin_icons = SDL_CreateRGBSurfaceWithFormat(0, 60, 20, 32, SDL_PIXELFORMAT_RGBA32);
		SDL_SetSurfaceBlendMode(tmp, SDL_BLENDMODE_NONE);
		SDL_Rect src = { 0, 272, 60, 20 };
		SDL_BlitSurface(tmp, &src, msgwin_icons, NULL);
		SDL_FreeSurface(tmp);
		cg_free(cg);
		SDL_SetSurfaceBlendMode(msgwin_icons, SDL_BLENDMODE_BLEND);
	}
	SDL_Rect src = { msgwin_icon_state * 20, 0, 20, 20 };
	SDL_Rect dst = { 615, 447, 20, 20 };
	SDL_BlitSurface(msgwin_icons, &src, ov, &dst);
}


static void msgwin_compose(void)
{
	// window color from AI5WIN.INI [Mes] nRed/nGreen/nBlue/nAlpha
	const char *a = config_ini_get("Mes", "nAlpha");
	const char *cr = config_ini_get("Mes", "nRed");
	const char *cg = config_ini_get("Mes", "nGreen");
	const char *cb = config_ini_get("Mes", "nBlue");
	unsigned alpha = a ? atoi(a) : 128;
	SDL_Surface *ov = gfx_get_overlay(0);
	SDL_CALL(SDL_FillRect, ov, NULL, SDL_MapRGBA(ov->format, 0, 0, 0, 0));
	SDL_Rect r = { 0, MSGWIN_Y, 640, MSGWIN_H };
	SDL_CALL(SDL_FillRect, ov, &r, SDL_MapRGBA(ov->format, cr ? atoi(cr) : 0,
			cg ? atoi(cg) : 0, cb ? atoi(cb) : 0, alpha));
	msgwin_draw_dic(ov, true);
	SDL_Surface *text = gfx_get_surface(MSGWIN_SURFACE);
	SDL_Rect src = { 0, 0, 640, MSGWIN_H };
	SDL_CALL(SDL_SetColorKey, text, SDL_TRUE, SDL_MapRGB(text->format, 0, 0, 0));
	SDL_CALL(SDL_BlitSurface, text, &src, ov, &r);
	SDL_CALL(SDL_SetColorKey, text, SDL_FALSE, 0);
	msgwin_draw_dic(ov, false);
	msgwin_draw_icon(ov);
	gfx_overlay_enable(0);
	gfx_screen_dirty();
}

static void msgwin_show(void)
{
	if (getenv("HH_DEBUG_TEXT")) NOTICE("msgwin show");
	msgwin_visible = true;
	msgwin_compose();
}

static void msgwin_hide(void)
{
	if (getenv("HH_DEBUG_TEXT")) NOTICE("msgwin hide");
	msgwin_visible = false;
	gfx_overlay_disable(0);
	gfx_screen_dirty();
}

static void debug_save_load_text(void);

static void hanahebi_draw_text(const char *text)
{
	debug_save_load_text();
	if (getenv("HH_DEBUG_TEXT"))
		NOTICE("text dst=%u cur=%u,%u start=%u,%u end=%u,%u space=%u,%u font=%u",
			mem_get_sysvar16(mes_sysvar16_dst_surface),
			mem_get_sysvar16(mes_sysvar16_text_cursor_x), mem_get_sysvar16(mes_sysvar16_text_cursor_y),
			mem_get_sysvar16(mes_sysvar16_text_start_x), mem_get_sysvar16(mes_sysvar16_text_start_y),
			mem_get_sysvar16(mes_sysvar16_text_end_x), mem_get_sysvar16(mes_sysvar16_text_end_y),
			mem_get_sysvar16(mes_sysvar16_char_space), mem_get_sysvar16(mes_sysvar16_line_space),
			mem_get_sysvar16(mes_sysvar16_font_height));
	bl_add_text(text);
	int dic = -1;
	if (mem_get_sysvar16(mes_sysvar16_dst_surface) == MSGWIN_SURFACE && dic_nr_words < DIC_MAX_WORDS) {
		string utf8 = ai5_cstring_to_utf8(text, 0);
		dic = dic_lookup(utf8);
		string_free(utf8);
	}
	if (dic < 0) {
		vm_draw_text(text, 1);
	} else {
		// draw one character at a time to learn where the word went
		unsigned w = dic_nr_words++;
		dic_words[w].idx = dic;
		dic_words[w].nr = 0;
		const unsigned space = mem_get_sysvar16(mes_sysvar16_char_space);
		const unsigned h = mem_get_sysvar16(mes_sysvar16_font_height);
		bool lead = true;
		size_t word_len = 0;
		{
			const char *m = hh_dic[dic].match; // only for prefix matches: limit to the word
			const char *end = strchr(m, '|');
			size_t n = end ? (size_t)(end - m) : strlen(m);
			if (n && m[n - 1] == '*')
				word_len = n - 1; // UTF-8 bytes of the word
		}
		size_t done_utf8 = 0;
		for (const char *p = text; *p; ) {
			char one[4] = {0};
			bool two = ai5_char_is_2byte(*p) && p[1];
			one[0] = p[0];
			if (two)
				one[1] = p[1];
			p += two ? 2 : 1;
			vm_draw_text(one, 1);
			bool is_space = !two && one[0] == ' ';
			if (lead && is_space)
				continue;
			lead = false;
			if (word_len && done_utf8 >= word_len)
				continue;
			done_utf8 += two ? 3 : 1;
			unsigned cw = two ? space : space / 2;
			int x = (int)mem_get_sysvar16(mes_sysvar16_text_cursor_x) - (int)cw;
			int y = mem_get_sysvar16(mes_sysvar16_text_cursor_y);
			if (dic_words[w].nr < DIC_MAX_CHARS)
				dic_words[w].r[dic_words[w].nr++] = (SDL_Rect) { x, y, cw, h };
		}
	}
	if (msgwin_visible && mem_get_sysvar16(mes_sysvar16_dst_surface) == MSGWIN_SURFACE)
		msgwin_compose();
}

// System.function[12](): wait for click; [12](ms): wait
static void hanahebi_wait(struct param_list *params)
{
	if (params->nr_params == 0) {
		sys_wait(params);
		return;
	}
	vm_timer_t timer = vm_timer_create();
	vm_timer_t target = timer + vm_expr_param(params, 0);
	while (timer < target && !input_down(INPUT_CTRL)) {
		vm_peek();
		vm_timer_tick(&timer, min(target - timer, 8));
	}
}

// System.function[19]: message history (backlog). Not implemented yet;
// pretend the log is empty.
/*
 * System.function[19]: backlog. Entries are recorded between (1) and (2)
 * while System.flags & 0x10 is set (0x20 = recording). Text is kept in
 * memory.backlog as 0x01 + UTF-8 text, so (4, n) can return its address for
 * System.function[20].
 *   0 clear, 1 begin, 2 end, 3 -> var32[18] = count, 4 n -> var32[18] = address,
 *   5 n -> var16[18] = voice
 * Util 24 shows the backlog.
 */
#define BL_ENTRIES MEMORY_BACKLOG_NR_ENTRIES
#define BL_SIZE MEMORY_BACKLOG_DATA_SIZE
static unsigned bl_count = 0;
static unsigned bl_len = 0;
static char bl_voice[BL_ENTRIES][32];

static uint8_t *bl_entry(unsigned i)
{
	return memory.backlog + i * BL_SIZE;
}

static bool bl_recording(void)
{
	uint16_t f = mem_get_sysvar16(mes_sysvar16_flags);
	return (f & 0x10) && (f & 0x20);
}

static void bl_add_text(const char *text)
{
	if (!bl_recording() || bl_count >= BL_ENTRIES)
		return;
	uint8_t *e = bl_entry(bl_count);
	string utf8 = ai5_cstring_to_utf8(text, 0);
	text = utf8;
	size_t n = strlen(text);
	if (1 + bl_len + n + 1 > BL_SIZE)
		n = BL_SIZE - 2 - bl_len;
	memcpy(e + 1 + bl_len, text, n);
	bl_len += n;
	e[1 + bl_len] = '\0';
	string_free(utf8);
}

static void bl_set_voice(const char *name)
{
	if (bl_recording() && bl_count < BL_ENTRIES)
		snprintf(bl_voice[bl_count], sizeof(bl_voice[0]), "%s", name);
}

static void hanahebi_backlog(struct param_list *params)
{
	uint16_t flags = mem_get_sysvar16(mes_sysvar16_flags);
	unsigned n = param_or(params, 1, 0);
	switch (param_or(params, 0, 0)) {
	case 0:
		if (!(flags & 0x10))
			break;
		bl_count = 0;
		bl_len = 0;
		break;
	case 1:
		if (!(flags & 0x10) || (flags & 0x20))
			break;
		mem_set_sysvar16(mes_sysvar16_flags, flags | 0x20);
		if (bl_count == BL_ENTRIES) {
			memmove(bl_entry(0), bl_entry(1), (BL_ENTRIES - 1) * BL_SIZE);
			memmove(bl_voice[0], bl_voice[1], (BL_ENTRIES - 1) * sizeof(bl_voice[0]));
			bl_count--;
		}
		memset(bl_entry(bl_count), 0, BL_SIZE);
		bl_entry(bl_count)[0] = 0x01;
		bl_voice[bl_count][0] = '\0';
		bl_len = 0;
		break;
	case 2:
		if (!(flags & 0x10) || !(flags & 0x20))
			break;
		mem_set_sysvar16(mes_sysvar16_flags, flags & ~0x20);
		if (bl_count < BL_ENTRIES)
			bl_count++;
		break;
	case 3:
		set_result(bl_count);
		break;
	case 4:
		set_result(n < bl_count ? (uint32_t)(bl_entry(n) - memory_raw) : 0);
		break;
	case 5:
		mem_set_var16(18, 0);
		break;
	default:
		log_unimplemented("System.function", 19, params);
	}
}

// Util 24: backlog viewer
struct bl_line { const char *start; unsigned len; int entry; };

static unsigned bl_wrap(struct bl_line *lines, unsigned max_lines, int width)
{
	unsigned nr = 0;
	for (unsigned e = 0; e < bl_count && nr < max_lines; e++) {
		const char *p = (const char*)bl_entry(e) + 1;
		// skip leading spaces
		while (*p == ' ')
			p++;
		while (*p && nr < max_lines) {
			const char *start = p;
			int w = 0;
			while (*p) {
				int ch;
				const char *next = utf8_next(p, &ch);
				char buf[8];
				memcpy(buf, p, next - p);
				buf[next - p] = '\0';
				int cw = text_width(buf);
				if (w + cw > width)
					break;
				w += cw;
				p = next;
			}
			if (p == start) {
				int ch;
				p = utf8_next(p, &ch);
			}
			lines[nr++] = (struct bl_line) { start, p - start, e };
		}
		if (nr < max_lines)
			lines[nr++] = (struct bl_line) { NULL, 0, -1 };
	}
	return nr;
}

#define BL_LINE_H 26
#define BL_ROWS 16
static void bl_draw(struct bl_line *lines, unsigned nr, int top, int hover_entry)
{
	SDL_Surface *ov = gfx_get_overlay(2);
	SDL_CALL(SDL_FillRect, ov, NULL, SDL_MapRGBA(ov->format, 0, 0, 0, 215));
	gfx_fill(0, 0, 640, 480, WORK_SURFACE, 0);
	gfx_text_set_colors(0, 0xffffff);
	for (int r = 0; r < BL_ROWS; r++) {
		int i = top + r;
		if (i < 0 || i >= (int)nr || !lines[i].start)
			continue;
		if (lines[i].entry == hover_entry && bl_voice[hover_entry][0]) {
			SDL_Rect hl = { 16, 20 + r * BL_LINE_H - 2, 608, BL_LINE_H };
			SDL_CALL(SDL_FillRect, ov, &hl, SDL_MapRGBA(ov->format, 120, 30, 30, 220));
		}
		char buf[BL_SIZE];
		memcpy(buf, lines[i].start, lines[i].len);
		buf[lines[i].len] = '\0';
		work_text(30, 20 + r * BL_LINE_H, buf);
	}
	gfx_text_set_size(16, 0);
	work_text(24, 452, "휠/↑↓: 넘기기   음성 있는 대사 클릭: 다시 듣기   오른쪽 클릭: 닫기");
	gfx_text_set_size(20, 0);
	SDL_Surface *ts = gfx_get_surface(WORK_SURFACE);
	SDL_CALL(SDL_SetColorKey, ts, SDL_TRUE, SDL_MapRGB(ts->format, 0, 0, 0));
	SDL_CALL(SDL_BlitSurface, ts, NULL, ov, NULL);
	SDL_CALL(SDL_SetColorKey, ts, SDL_FALSE, 0);
	gfx_overlay_enable(2);
	gfx_screen_dirty();
}

static void util_backlog_view(void)
{
	if (!bl_count)
		return;
	gfx_text_set_size(20, 0);
	static struct bl_line lines[BL_ENTRIES * 12];
	unsigned nr = bl_wrap(lines, ARRAY_SIZE(lines), 580);
	int top = max(0, (int)nr - BL_ROWS), last_top = -1, last_hover = -2;
	input_wait_until_up(INPUT_CANCEL);
	input_wait_until_up(INPUT_ACTIVATE);
	while (true) {
		unsigned cx, cy;
		cursor_get_pos(&cx, &cy);
		int row = ((int)cy - 18) / BL_LINE_H;
		int li = top + row;
		int hover = (row >= 0 && row < BL_ROWS && li < (int)nr) ? lines[li].entry : -1;
		if (top != last_top || hover != last_hover) {
			bl_draw(lines, nr, top, hover);
			last_top = top;
			last_hover = hover;
		}
		if (input_down(INPUT_CANCEL)) {
			input_wait_until_up(INPUT_CANCEL);
			break;
		}
		enum cursor_direction dir = cursor_get_direction();
		cursor_set_direction(CURSOR_DIR_NONE);
		bool wheel = dir == CURSOR_DIR_UP || dir == CURSOR_DIR_DOWN;
		int wheel_y = dir == CURSOR_DIR_UP ? 1 : -1;
		if (input_down(INPUT_UP) || (wheel && wheel_y > 0)) {
			top = max(0, top - (wheel ? 3 : 1));
			if (!wheel)
				input_wait_until_up(INPUT_UP);
		} else if (input_down(INPUT_DOWN) || (wheel && wheel_y < 0)) {
			if (top >= (int)nr - BL_ROWS)
				break; // scrolled past the end: close
			top = min((int)nr - BL_ROWS, top + (wheel ? 3 : 1));
			if (!wheel)
				input_wait_until_up(INPUT_DOWN);
		}
		if (input_down(INPUT_ACTIVATE)) {
			input_wait_until_up(INPUT_ACTIVATE);
			if (hover >= 0 && bl_voice[hover][0]) {
				audio_voice_stop(0);
				audio_voice_play(bl_voice[hover], 0);
				apply_volume(AUDIO_CH_VOICE0, "Voice");
			}
		}
		vm_peek();
		vm_delay(16);
	}
	audio_voice_stop(0);
	gfx_overlay_disable(2);
	gfx_screen_dirty();
}

/*
 * Key numbers used by System.function[18] and [12] (HH2D.exe 0x415210).
 * 0=enter/left click, 1=esc/right click, 2..5=up/down/left/right,
 * 6=shift, 7=ctrl, 8=space, 9=backspace, 10=page up, 11=page down
 */
static bool key_down(unsigned key)
{
	switch (key) {
	case 0:  return input_down(INPUT_ACTIVATE);
	case 1:  return input_down(INPUT_CANCEL);
	case 2:  return input_down(INPUT_UP);
	case 3:  return input_down(INPUT_DOWN);
	case 4:  return input_down(INPUT_LEFT);
	case 5:  return input_down(INPUT_RIGHT);
	case 6:  return input_down(INPUT_SHIFT);
	case 7:  return input_down(INPUT_CTRL);
	case 8:  return input_down(INPUT_SPACE);
	case 9:  return input_down(INPUT_BACKSPACE);
	case 10: return input_down(INPUT_PAGE_UP);
	case 11: return input_down(INPUT_PAGE_DOWN);
	}
	return false;
}

// System.function[18](key, state): var32[18] = (key pressed == state)
static void hanahebi_check_input(struct param_list *params)
{
	handle_events();
	set_result(key_down(vm_expr_param(params, 0)) == !!param_or(params, 1, 1));
}

// System.function[2]: mouse cursor
static void hanahebi_cursor(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0: cursor_show(); break;
	case 1: cursor_hide(); break;
	case 2: {
		unsigned x, y;
		cursor_get_pos(&x, &y);
		mem_set_sysvar16(mes_sysvar16_cursor_x, x);
		mem_set_sysvar16(mes_sysvar16_cursor_y, y);
		break;
	}
	case 3: cursor_set_pos(param_or(params, 1, 0), param_or(params, 2, 0)); break;
	case 5: { // mouse wheel: var16[18] = 1 if down, var16[25] = moved
		enum cursor_direction dir = cursor_get_direction();
		cursor_set_direction(CURSOR_DIR_NONE);
		mem_set_var16(18, dir == CURSOR_DIR_DOWN);
		mem_set_var16(25, dir == CURSOR_DIR_UP || dir == CURSOR_DIR_DOWN);
		break;
	}
	case 6: // after menus/backlog with 0; probably the cursor shape (we have one)
		break;
	default:
		log_unimplemented("System.function", 2, params);
	}
}

/*
 * System.function[27]: game settings stored in AI5WIN.INI
 *   (0, section, key)         var16[18] = value
 *   (1, section, key, value)  set value
 */
/*
 * System.function[23](0, "hebi_op.vsd"): play a movie (MPEG-1 program stream
 * with a small header; libavformat probes it fine). Click/ESC/Ctrl skips.
 */
static void hanahebi_movie(struct param_list *params)
{
	if (vm_expr_param(params, 0) != 0 || params->nr_params < 2) {
		log_unimplemented("System.function", 23, params);
		return;
	}
	const char *name = vm_string_param(params, 1);
#ifdef HAVE_FFMPEG
	char *path = path_get_icase(name);
	if (!path) {
		WARNING("movie not found: %s", name);
		return;
	}
	struct movie_context *mc = movie_load(path, path, 640, 480);
	free(path);
	if (!mc) {
		WARNING("failed to load movie: %s", name);
		return;
	}
	audio_stop(AUDIO_CH_BGM);
	movie_play(mc);
	gfx_display_freeze();
	input_wait_until_up(INPUT_ACTIVATE);
	while (!movie_is_end(mc)) {
		int r = movie_draw(mc);
		if (r < 0)
			break;
		if (r > 0)
			SDL_RenderPresent(gfx.renderer);
		vm_peek();
		if (input_down(INPUT_ACTIVATE) || input_down(INPUT_CANCEL)
				|| input_down(INPUT_CTRL))
			break;
	}
	movie_free(mc);
	gfx_display_unfreeze();
	input_wait_until_up(INPUT_ACTIVATE);
	input_wait_until_up(INPUT_CANCEL);
	// the script draws the next screen itself; start from black
	SDL_Surface *s = gfx_get_surface(0);
	SDL_FillRect(s, NULL, SDL_MapRGB(s->format, 0, 0, 0));
	gfx_whole_surface_dirty(0);
#else
	WARNING("movie playback not supported in this build: %s", name);
#endif
}

static void hanahebi_settings(struct param_list *params)
{
	const char *section = vm_string_param(params, 1);
	const char *key = vm_string_param(params, 2);
	if (vm_expr_param(params, 0) == 0) {
		const char *v = config_ini_get(section, key);
		// GetPrivateProfileInt: param 3 is the default value
		mem_set_var16(18, v ? atoi(v) : param_or(params, 3, 0));
	} else {
		char buf[16];
		snprintf(buf, sizeof(buf), "%u", (unsigned)param_or(params, 3, 0));
		config_ini_set(section, key, buf);
	}
}

/*
 * Choices are defined with defmenu(n) { "text"; } and the addresses of the
 * entries are in System.var32[7] (memory.menu_entry_addresses); the number of
 * entries is in sysvar16[21].
 */

// System.function[14](addr): run the menu entry at addr (draws its text)
static void hanahebi_draw_string(struct param_list *params)
{
	uint32_t addr = param_or(params, 0, 0);
	if (addr >= sizeof(struct memory))
		return;
	struct vm_pointer saved_ip = vm.ip;
	vm.ip.code = memory_raw;
	vm.ip.ptr = addr;
	game->vm.exec();
	vm.ip = saved_ip;
}

// System.function[20](addr): var32[18] = length (bytes) of the menu entry text
static void hanahebi_strlen(struct param_list *params)
{
	uint32_t addr = param_or(params, 0, 0);
	if (addr + 1 >= sizeof(struct memory)) {
		set_result(0);
		return;
	}
	// skip TXT/STR opcode
	char *str = mem_get_cstring(addr + 1);
	set_result(str ? strlen(str) : 0);
}

// System.function[16](i): sysvar16[22] = menu number of entry i
static void hanahebi_menu_get_no(struct param_list *params)
{
	menu_get_no(param_or(params, 0, 0));
}

static void hanahebi_defmenu(void)
{
	vm_stmt_defmenu();
	mem_set_sysvar16(mes_sysvar16_nr_menu_entries, menu_count_entries());
}

// System.function[29](): var32[18] = time in milliseconds
static void hanahebi_get_time(struct param_list *params)
{
	set_result(vm_get_ticks());
}

/*
 * menuexec(n): procedures 0-9 are defined by the script before each menu.
 *   8 = init, 9 = update, 2 = activate, 3 = cancel, 4-7 = up/down/left/right.
 * The menu ends when System.flags & 0x4 is set.
 */
static void hanahebi_menuexec(void)
{
	struct param_list params = {0};
	game->vm.read_params(&params);
	menu_reset();
	vm_call_procedure(8);
	while (!vm_flag_is_on(FLAG_MENU_RETURN) && !vm_flag_is_on(FLAG_RETURN)) {
		vm_call_procedure(9);
		if (vm_flag_is_on(FLAG_MENU_RETURN))
			break;
		if (input_down(INPUT_ACTIVATE)) {
			vm_call_procedure(2);
			input_wait_until_up(INPUT_ACTIVATE);
		} else if (input_down(INPUT_CANCEL)) {
			vm_call_procedure(3);
			input_wait_until_up(INPUT_CANCEL);
		} else if (input_down(INPUT_UP)) {
			vm_call_procedure(4);
			input_wait_until_up(INPUT_UP);
		} else if (input_down(INPUT_DOWN)) {
			vm_call_procedure(5);
			input_wait_until_up(INPUT_DOWN);
		} else if (input_down(INPUT_LEFT)) {
			vm_call_procedure(6);
			input_wait_until_up(INPUT_LEFT);
		} else if (input_down(INPUT_RIGHT)) {
			vm_call_procedure(7);
			input_wait_until_up(INPUT_RIGHT);
		} else {
			vm_peek();
			vm_delay(16);
		}
	}
}

/*
 * Audio (HH2D.exe 0x44fcd0 BGM, 0x44ffb0 SE, 0x450170 voice).
 *   BGM:   (0,name[,ch]) play, (1[,ch]) stop, (2[,ch]) fade out,
 *          (3,name[,ch]) queue, (4[,ch]) play queued
 *   SE:    (0,name,ch) play, (1,ch) stop, (2,ch) fade out, (3,ch) -> playing?
 *   Voice: (0,name[,ch]) play, (1[,ch]) stop, (2,name[,ch]) queue,
 *          (3[,ch]) play queued, (4[,ch]) -> playing?, (5[,ch]) -> queued?
 * Results go to var32[18].
 */
static char bgm_queued[STRING_PARAM_SIZE];
static char voice_queued[STRING_PARAM_SIZE];
static bool voice_pending = false;

static bool setting_enabled(const char *section, const char *key)
{
	const char *v = config_ini_get(section, key);
	return !v || atoi(v) != 0;
}

// AI5WIN.INI [<section>] Volume (0-9, 9 = full) -> channel volume (-5000..0)
static void apply_volume(enum audio_channel ch, const char *section)
{
	const char *v = config_ini_get(section, "Volume");
	int n = v ? atoi(v) : 9;
	if (n >= 9) {
		audio_set_volume(ch, AUDIO_VOLUME_MAX);
		return;
	}
	if (n <= 0) {
		audio_set_volume(ch, AUDIO_VOLUME_MIN);
		return;
	}
	audio_set_volume(ch, (int)(2000.f * log10f(n / 9.f)));
}

static void hanahebi_bgm(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0:
		if (setting_enabled("Music", "IsMusic")) {
			audio_bgm_play(vm_string_param(params, 1), false);
			apply_volume(AUDIO_CH_BGM, "Music");
		}
		break;
	case 1:
		audio_stop(AUDIO_CH_BGM);
		break;
	case 2:
		audio_fade(AUDIO_CH_BGM, AUDIO_VOLUME_MIN, 1000, true, false);
		break;
	case 3:
		strncpy(bgm_queued, vm_string_param(params, 1), sizeof(bgm_queued) - 1);
		break;
	case 4:
		if (bgm_queued[0] && setting_enabled("Music", "IsMusic")) {
			audio_bgm_play(bgm_queued, false);
			apply_volume(AUDIO_CH_BGM, "Music");
		}
		break;
	default:
		log_unimplemented("System.function", 5, params);
	}
}

static unsigned se_channel(struct param_list *params, unsigned i)
{
	unsigned ch = param_or(params, i, 0);
	return audio_se_channel_valid(ch) ? ch : 0;
}

static void hanahebi_se(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0:
		// an empty name comes from replaying the screen records after
		// loading (no sound was recorded): nothing to play
		if (setting_enabled("Se", "IsSe") && *vm_string_param(params, 1)) {
			audio_se_play(vm_string_param(params, 1), se_channel(params, 2));
			apply_volume(AUDIO_CH_SE(se_channel(params, 2)), "Effect");
		}
		break;
	case 1:
		audio_se_stop(se_channel(params, 1));
		break;
	case 2:
		audio_se_fade(AUDIO_VOLUME_MIN, 1000, true, false, se_channel(params, 1));
		break;
	case 3:
		set_result(audio_is_playing(AUDIO_CH_SE(se_channel(params, 1))));
		break;
	default:
		log_unimplemented("System.function", 6, params);
	}
}

static void hanahebi_voice(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0:
		bl_set_voice(vm_string_param(params, 1));
		if (setting_enabled("Voice", "IsVoice")) {
			audio_voice_play(vm_string_param(params, 1), 0);
			apply_volume(AUDIO_CH_VOICE0, "Voice");
		}
		break;
	case 1:
		audio_voice_stop(0);
		voice_pending = false;
		break;
	case 2:
		strncpy(voice_queued, vm_string_param(params, 1), sizeof(voice_queued) - 1);
		voice_pending = true;
		break;
	case 3:
		if (voice_pending) {
			bl_set_voice(voice_queued);
			audio_voice_stop(0);
			if (setting_enabled("Voice", "IsVoice")) {
				audio_voice_play(voice_queued, 0);
				apply_volume(AUDIO_CH_VOICE0, "Voice");
			}
		}
		voice_pending = false;
		break;
	case 4:
		set_result(audio_is_playing(AUDIO_CH_VOICE0));
		break;
	case 5:
		set_result(voice_pending);
		break;
	default:
		log_unimplemented("System.function", 7, params);
	}
}

/*
 * System.function[10](mode[, color, fill]): show the back buffer (surface 15)
 * on the screen (HH2D.exe 0x450620). The previous screen is kept in 16.
 *   mode 0: immediately, 1/2: crossfade. If fill is set, the back buffer is
 *   first filled with color.
 * Modes 0 and 1 then copy the previous screen (16) back into the back buffer
 * (HH2D 0x4509fa / 0x450885), so a flash -- (0, color) then (0) -- brings
 * the screen from before the flash back (FAS000 point 166: the boy with the
 * knife stays after the white flash, checked under Wine).
 */
static void hanahebi_present(struct param_list *params)
{
	unsigned mode = param_or(params, 0, 0);
	bool fill = param_or(params, 2, 0) || (mode == 0 && params->nr_params == 2);
	gfx_copy(0, 0, 640, 480, 0, 0, 0, PREV_SURFACE);
	if (fill)
		gfx_fill(0, 0, 640, 480, BACK_SURFACE, param_or(params, 1, 0));
	if (mode == 0)
		gfx_copy(0, 0, 640, 480, BACK_SURFACE, 0, 0, 0);
	else
		crossfade_to(BACK_SURFACE);
	if (mode <= 1)
		gfx_copy(0, 0, 640, 480, PREV_SURFACE, 0, 0, BACK_SURFACE);
}

// System.function[9](name): load a GCC image into the destination surface
/*
 * Our surfaces have no alpha channel. HH2D.exe keeps the alpha of 32-bit CGs
 * (e.g. sel.gcc, the choice buttons) and blends when drawing; we approximate
 * this by turning transparent pixels into the mask color (sysvar32[9]), which
 * copy_masked and the button overlay treat as transparent.
 */
/*
 * Util 60: scroll over an image larger than the screen (panoramas), which
 * HH2D.exe keeps in surface 1. Our surfaces are 640x480, so the last large
 * image loaded is kept here.
 *   (60, 0, x0, y, x1, _): horizontal from x0 to x1
 *   (60, 1, x, y0, _, y1): vertical from y0 to y1
 */
static SDL_Surface *pano;

static void pano_keep(struct cg *cg)
{
	if (pano)
		SDL_FreeSurface(pano);
	pano = NULL;
	if (cg->palette || cg->metrics.bpp == 8)
		return;
	SDL_Surface *tmp = SDL_CreateRGBSurfaceWithFormatFrom(cg->pixels, cg->metrics.w,
			cg->metrics.h, 32, cg->metrics.w * 4, SDL_PIXELFORMAT_RGBA32);
	pano = SDL_ConvertSurface(tmp, gfx_get_surface(0)->format, 0);
	SDL_FreeSurface(tmp);
}

static void pano_show(int x, int y)
{
	SDL_Rect src = { x, y, 640, 480 };
	SDL_CALL(SDL_BlitSurface, pano, &src, gfx_get_surface(0), NULL);
	gfx_dirty(0, 0, 0, 640, 480);
}

static void util_scroll(struct param_list *params)
{
	if (!pano)
		return;
	bool vertical = param_or(params, 1, 0) == 1;
	int x0 = (int32_t)param_or(params, 2, 0), y0 = (int32_t)param_or(params, 3, 0);
	int x1 = (int32_t)param_or(params, 4, 0), y1 = (int32_t)param_or(params, 5, 0);
	const char *v = config_ini_get("DispEffect", "Play");
	int play = v ? atoi(v) : 1;
	int step = play == 0 ? 1 : play == 1 ? 2 : 4;
	int from = vertical ? y0 : x0, to = vertical ? y1 : x1;
	vm_timer_t timer = vm_timer_create();
	for (int p = from; p != to && !input_down(INPUT_CTRL); ) {
		pano_show(vertical ? x0 : p, vertical ? p : y0);
		vm_peek();
		vm_timer_tick(&timer, 15);
		if (abs(to - p) <= step)
			p = to;
		else
			p += to > p ? step : -step;
	}
	pano_show(vertical ? x0 : to, vertical ? to : y0);
	gfx_copy(0, 0, 640, 480, 0, 0, 0, BACK_SURFACE);
}

static void hanahebi_load_image(struct param_list *params)
{
	const char *name = name_param(params, 0, 3);
	if (getenv("HH_DEBUG_UTIL"))
		NOTICE("load_image(\"%s\") -> %u", name, mem_get_sysvar16(mes_sysvar16_dst_surface));
	struct cg *cg = hh_cg_load(name);
	if (!cg) {
		WARNING("Failed to load CG \"%s\"", name);
		return;
	}
	if (params->nr_params == 3) {
		cg->metrics.x = param_or(params, 1, cg->metrics.x);
		cg->metrics.y = param_or(params, 2, cg->metrics.y);
	} else if (params->nr_params >= 4) {
		// ("", dx, dy, name address): only used when redrawing the screen
		// after a load (LIBLARY sub 121), always with 0, 0 -- the picture
		// keeps its own position (faces are then moved by sub 143)
		cg->metrics.x += (int16_t)param_or(params, 1, 0);
		cg->metrics.y += (int16_t)param_or(params, 2, 0);
	}
	unsigned dst = mem_get_sysvar16(mes_sysvar16_dst_surface);
	if (cg->metrics.w > 640 || cg->metrics.h > 480)
		pano_keep(cg);
	if (cg->metrics.bpp == 32) {
		uint32_t mask = mem_get_sysvar32(mes_sysvar32_mask_color);
		uint8_t *a = alpha_get(dst);
		uint8_t *p = cg->pixels;
		for (unsigned y = 0; y < cg->metrics.h; y++) {
			for (unsigned x = 0; x < cg->metrics.w; x++, p += 4) {
				int ax = cg->metrics.x + x, ay = cg->metrics.y + y;
				if (a && ax >= 0 && ax < SURF_W && ay >= 0 && ay < SURF_H)
					a[ay * SURF_W + ax] = p[3];
				if (p[3] == 0) {
					p[0] = (mask >> 16) & 0xff;
					p[1] = (mask >> 8) & 0xff;
					p[2] = mask & 0xff;
				}
				p[3] = 255;
			}
		}
	} else {
		alpha_fill(cg->metrics.x, cg->metrics.y, cg->metrics.w, cg->metrics.h, dst, 255);
	}
	mem_set_sysvar16(mes_sysvar16_cg_x, cg->metrics.x);
	mem_set_sysvar16(mes_sysvar16_cg_y, cg->metrics.y);
	mem_set_sysvar16(mes_sysvar16_cg_w, cg->metrics.w);
	mem_set_sysvar16(mes_sysvar16_cg_h, cg->metrics.h);
	gfx_draw_cg(dst, cg);
	cg_free(cg);
}

static void hanahebi_mem_restore(void);

/*
 * Save data (HH2D.exe, folder SAVEHANAHEBI):
 *   FLAG%03u        mem16 (0x4000 bytes); FLAG000 holds the global variables
 *   SaveData%03u.dat screen records (System.function[24]) at the last save point
 *   MesSkip.dat     "already read" bits (System.function[26])
 *
 * Save points: statement 0x17 n sets sysvar32[8] = n; after loading, the MES
 * file is restarted and (seeing var4[4002] == 1) redraws the screen from the
 * screen records and jumps with statement 0x18 to address table[sysvar32[8]].
 */
#define SAVE_DIR "SAVEHANAHEBI"
#define SV32_SAVE_POINT 8

static const char *save_path(const char *fmt, unsigned no)
{
	static char dir[1024] = "";
	static char path[1100];
	if (!dir[0] && savedata_dir()) {
		// launcher save folder (AI5_SAVE_DIR): kept apart from the
		// original game's SAVEHANAHEBI folder
		snprintf(dir, sizeof(dir), "%s", savedata_dir());
	}
	if (!dir[0]) {
		char *d = path_get_icase(SAVE_DIR);
		if (!d) {
			if (mkdir_p(SAVE_DIR))
				WARNING("hanahebi: cannot create " SAVE_DIR);
			d = strdup(SAVE_DIR);
		}
		snprintf(dir, sizeof(dir), "%s", d);
		free(d);
	}
	char name[64];
	snprintf(name, sizeof(name), fmt, no);
	snprintf(path, sizeof(path), "%s/%s", dir, name);
	return path;
}

static const char *flag_file(unsigned no)
{
	return save_path("FLAG%03u", no);
}

static void hh_resume_load(unsigned no);
static void recs_write(unsigned no);
static void recs_read(unsigned no);

/*
 * debugging: HH_DEBUG_SAVELOAD=N saves to slot 98 at every N-th save point
 * and loads it right away, like the script's save (LIBLARY sub 130) and load
 * (sub 129) routines, to check that play continues from a loaded game.
 */
/*
 * debugging: HH_DEBUG_SAVELOAD=N checks loading at every N-th save point:
 *   1. at save point n: save to slot 98 (like LIBLARY sub 130)
 *   2. at the next save point m: keep the screen (A), then load slot 98
 *      (like sub 129) -- the script redraws the screen and continues at n
 *   3. at save point m again: compare the screen (B) with A
 * "@n" does only step 1 at point n and loads right away.
 * HH_DEBUG_SAVELOAD_DIR=dir keeps A and B as BMP files when they differ.
 */
static SDL_Surface *sl_shot = NULL;
static int sl_state = 0;
static uint32_t sl_from, sl_to;
static char sl_mes[64];
#define SL_SLOT 98


static void sl_save(void)
{
	mem_set_var4(4002, 1);
	mem_set_var4(2030, mem_get_var16(15));
	mem_set_var4(2031, mem_get_var16(3));
	savedata_write(flag_file(SL_SLOT), memory_raw, 0, ARGS_OFF);
	items_write(SL_SLOT);
	recs_write(SL_SLOT);
	mem_set_var4(4002, 0);
}

static void sl_load(void)
{
	mem_set_var4(3014, 0);
	mem_set_var4(4004, 1);
	mem_set_sysvar16(mes_sysvar16_flags, mem_get_sysvar16(mes_sysvar16_flags) | 0x10);
	recs_read(SL_SLOT);
	mem_set_var4(4002, 1);
	hh_resume_load(SL_SLOT);
	items_read(SL_SLOT);
}

static void recs_log(void);

static void sl_compare(SDL_Surface *a, SDL_Surface *b)
{
	unsigned diff = 0, total = 0;
	for (int y = 0; y < 480 && y < a->h && y < b->h; y++) {
		uint8_t *pa = (uint8_t*)a->pixels + y * a->pitch;
		uint8_t *pb = (uint8_t*)b->pixels + y * b->pitch;
		for (int x = 0; x < 640 && x < a->w && x < b->w; x++, total++) {
			for (int c = 0; c < 3; c++) {
				if (abs(pa[x*4+c] - pb[x*4+c]) > 24) {
					diff++;
					break;
				}
			}
		}
	}
	unsigned permille = total ? diff * 1000 / total : 0;
	NOTICE("save/load check: %s point %u->%u: %u.%u%% of the screen differs",
			sl_mes, sl_from, sl_to, permille / 10, permille % 10);
	const char *dir = getenv("HH_DEBUG_SAVELOAD_DIR");
	if (permille >= 50)
		recs_log(); // the records the load replayed
	if (dir && permille >= 5) {
		char path[512];
		snprintf(path, sizeof(path), "%s/%s_%u_a.bmp", dir, sl_mes, sl_to);
		SDL_SaveBMP(a, path);
		snprintf(path, sizeof(path), "%s/%s_%u_b.bmp", dir, sl_mes, sl_to);
		SDL_SaveBMP(b, path);
	}
}

static SDL_Surface *sl_screen_now(void)
{
	return SDL_ConvertSurfaceFormat(gfx_get_surface(gfx_current_surface()),
			SDL_PIXELFORMAT_XRGB8888, 0);
}

static void hh_save_union_var4(unsigned no);
static void save_list_set(unsigned slot);

static void debug_save_load(void)
{
	static unsigned count = 0;
	static bool done_at = false;
	const char *e = getenv("HH_DEBUG_SAVELOAD");
	if (!e)
		return;
	uint32_t n = mem_get_sysvar32(SV32_SAVE_POINT);
	if (*e == '!') {
		// "!n[:slot]": save at point n into a slot (default 1) and quit,
		// e.g. to load the same moment in the original HH2D.exe
		const char *only = getenv("HH_DEBUG_SAVEMES");
		// "!*": any save point
		if ((e[1] != '*' && n != (uint32_t)atoi(e + 1))
				|| (only && strcasecmp(only, mem_mes_name())))
			return;
		// HH_DEBUG_SAVECALLED=1: only inside a called script
		if (getenv("HH_DEBUG_SAVECALLED") && !vm.mes_call_stack_ptr)
			return;
		// HH_DEBUG_SAVENTH=k: only the k-th time (1 = first)
		static unsigned hits = 0;
		const char *nth = getenv("HH_DEBUG_SAVENTH");
		if (nth && ++hits < (unsigned)atoi(nth))
			return;
		const char *c = strchr(e, ':');
		unsigned slot = c ? atoi(c + 1) : 1;
		mem_set_var4(4002, 1);
		mem_set_var4(2030, mem_get_var16(15));
		mem_set_var4(2031, mem_get_var16(3));
		savedata_write(flag_file(slot), memory_raw, 0, ARGS_OFF);
		items_write(slot);
		recs_write(slot);
		mem_set_var4(4002, 0);
		save_list_set(slot);
		hh_save_union_var4(0);
		savedata_write(flag_file(0), memory_raw, 0x2310 + 1000, 4000);
		NOTICE("saved %s point %u to slot %u", mem_mes_name(), n, slot);
		sys_exit(0);
	}
	if (*e == '@') {
		// "@n": only once, at save point n, loading right away
		if (done_at || n != (uint32_t)atoi(e + 1))
			return;
		done_at = true;
		NOTICE("save/load test: %s point %u", mem_mes_name(), n);
		sl_save();
		sl_load();
		return;
	}
	if (sl_state && strcmp(sl_mes, mem_mes_name()))
		sl_state = 0; // another script: give up this one
	switch (sl_state) {
	case 0: // save
		if (atoi(e) <= 0 || ++count % atoi(e))
			return;
		// not inside a called script: a load restarts only the current
		// script and the caller is lost (also in a real save/load)
		if (vm.mes_call_stack_ptr > 0) {
			count--;
			return;
		}
		snprintf(sl_mes, sizeof(sl_mes), "%s", mem_mes_name());
		sl_from = n;
		sl_save();
		sl_state = 1;
		break;
	case 1: // the point to check: the screen at its first text
		if (n == sl_from)
			return;
		sl_to = n;
		sl_state = 2;
		break;
	case 2: // no text between the points: try the next one
		sl_to = n;
		break;
	case 3: // screen A taken: load
		NOTICE("save/load test: %s point %u (checked at %u)", sl_mes, sl_from, sl_to);
		sl_state = 4;
		sl_load();
		break;
	case 4:
		if (n == sl_to)
			sl_state = 5;
		break;
	case 5: // passed the point without text?
		sl_state = 0;
		break;
	}
}

// first text after the checked point: take screen A / B
static void debug_save_load_text(void)
{
	if (sl_state == 2) {
		if (sl_shot)
			SDL_FreeSurface(sl_shot);
		sl_shot = sl_screen_now();
		sl_state = 3;
	} else if (sl_state == 5) {
		SDL_Surface *now = sl_screen_now();
		sl_compare(sl_shot, now);
		SDL_FreeSurface(now);
		sl_state = 0;
	}
}

static void hh_stmt_save_point(void)
{
	uint32_t n = le_get32(vm.ip.code, vm.ip.ptr);
	vm.ip.ptr += 4;
	mem_set_sysvar32(SV32_SAVE_POINT, n);
	void screen_records_snapshot(void);
	screen_records_snapshot();
	if (getenv("AI5_LOG_MES"))
		NOTICE("save point %u", n);
	debug_save_load();
}

static void hh_stmt_jump_save_point(void)
{
	uint32_t n = vm_eval();
	if (n >= vm_mes_table_size) {
		WARNING("hanahebi: invalid save point %u", n);
		return;
	}
	vm.ip.ptr = vm_mes_table[n];
}

static void hh_resume_load(unsigned no)
{
	uint8_t *mem = memory_raw;
	uint8_t global[VAR4_OFF + VAR4_SIZE];
	savedata_read(flag_file(no), mem, 0, ARGS_OFF);
	savedata_read(flag_file(0), global, VAR4_OFF, VAR4_SIZE);
	uint8_t *var4 = mem + VAR4_OFF, *gvar4 = global + VAR4_OFF;
	// system variables (var4[3000..]) come from the global file, except these
	uint8_t keep4002 = var4[4002], keep4210 = var4[4210], keep4251 = var4[4251];
	memcpy(var4 + 3000, gvar4 + 3000, VAR4_SIZE - 3000);
	var4[4002] = keep4002;
	var4[4210] = keep4210;
	var4[4251] = keep4251;
	var4[4010] = 0; var4[4003] = 0; var4[4090] = 0; var4[4091] = 0xff;
	var4[4092] = 0; var4[4121] = 0; var4[4122] = 0; var4[4096] = 0;
	var4[4510] = 0; var4[4013] = 1;
	hanahebi_mem_restore();
	uint16_t flags = mem_get_sysvar16(mes_sysvar16_flags);
	mem_set_sysvar16(mes_sysvar16_flags, (flags | 0x8) & 0x7fff);
	vm_load_mes(mem_mes_name());
	vm_flag_on(FLAG_RETURN);
}

// System.function[4](3, slot): merge var4 into a save file
static void hh_save_union_var4(unsigned no)
{
	uint8_t buf[VAR4_OFF + VAR4_SIZE];
	memset(buf, 0, sizeof(buf));
	savedata_read(flag_file(no), buf, 0, sizeof(buf));
	uint8_t *f = buf + VAR4_OFF, *v = memory_raw + VAR4_OFF;
	for (unsigned i = 0; i < VAR4_SIZE; i++) {
		// 4250/4251 (the title menu to return to) are not progress flags:
		// keep the current value instead of the maximum
		if (i == 4250 || i == 4251)
			f[i] = v[i];
		else if (i < 5000)
			f[i] = max(f[i], v[i]);
		else if (v[i])
			f[i] = v[i];
	}
	savedata_write(flag_file(no), buf, VAR4_OFF, VAR4_SIZE);
}

static void hanahebi_savedata(struct param_list *params)
{
	unsigned no = param_or(params, 1, 0);
	unsigned start = param_or(params, 2, 0), count = param_or(params, 3, 0);
	switch (param_or(params, 0, 0)) {
	case 0: hh_resume_load(no); items_read(no); break;
	case 1: {
		// tell the player when the save folder is not writable (e.g. Android
		// without storage permission) instead of failing silently
		FILE *f = file_open_utf8(flag_file(no), "ab");
		if (!f) {
			SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING, "저장 실패",
				"게임 폴더의 SAVEHANAHEBI 폴더에 쓸 수 없습니다.\n"
				"저장소 권한(모든 파일 접근)을 확인하세요.", NULL);
			break;
		}
		fclose(f);
		savedata_write(flag_file(no), memory_raw, 0, ARGS_OFF);
		items_write(no);
		break;
	}
	case 2: // load var4
		savedata_read(flag_file(no), memory_raw, VAR4_OFF, VAR4_SIZE);
		mem_set_var4(4013, 1);
		break;
	case 3: hh_save_union_var4(no); break;
	case 5: // load u16[start..] at 0x2180
	case 6: // save
	case 7: // load bytes at 0x2310 + start
	case 8: { // save
		unsigned base = param_or(params, 0, 0) <= 6 ? 0x2180 : 0x2310;
		unsigned size = param_or(params, 0, 0) <= 6 ? 2 : 1;
		if (base + (start + count) * size > ARGS_OFF) {
			WARNING("hanahebi: invalid save range %u+%u", start, count);
			break;
		}
		if (param_or(params, 0, 0) & 1)
			savedata_read(flag_file(no), memory_raw, base + start * size, count * size);
		else
			savedata_write(flag_file(no), memory_raw, base + start * size, count * size);
		break;
	}
	default:
		log_unimplemented("System", 4, params);
	}
}

/*
 * System.function[24]: screen records (what is on screen, for redrawing after
 * a load). Records are 46 bytes: u16 id, char name[32], u16 p[6]; kept sorted
 * by id. A snapshot is taken at each save point and that is what gets saved.
 */
#define REC_SIZE 46
// HH2D.exe keeps an unbounded list (std::vector); the save files have room for
// 30 records but are written with the actual count
#define MAX_RECS 512
#define FILE_RECS 30
struct screen_record { uint16_t id; char name[32]; uint16_t p[6]; };
static struct screen_record recs[MAX_RECS], recs_snap[MAX_RECS];
static unsigned nr_recs = 0, nr_recs_snap = 0;

void screen_records_snapshot(void)
{
	memcpy(recs_snap, recs, sizeof(recs));
	nr_recs_snap = nr_recs;
}

static void recs_remove_if(bool (*pred)(struct screen_record*, void*), void *data)
{
	unsigned j = 0;
	for (unsigned i = 0; i < nr_recs; i++) {
		if (!pred(&recs[i], data))
			recs[j++] = recs[i];
	}
	nr_recs = j;
}

static bool rec_id_is(struct screen_record *r, void *d) { return r->id == *(uint16_t*)d; }
static bool rec_id_p0_is(struct screen_record *r, void *d)
{
	return r->id == ((uint16_t*)d)[0] && r->p[0] == ((uint16_t*)d)[1];
}
static const char *rec_cmp_name;
static bool rec_id_name_is(struct screen_record *r, void *d)
{
	return r->id == *(uint16_t*)d && !strncmp(r->name, rec_cmp_name, 31);
}

static bool screen_record_exists(uint16_t id)
{
	for (unsigned i = 0; i < nr_recs; i++) {
		if (recs[i].id == id)
			return true;
	}
	return false;
}

static void recs_log(void)
{
	char line[1024] = "";
	for (unsigned i = 0; i < nr_recs && strlen(line) < sizeof(line) - 48; i++)
		snprintf(line + strlen(line), sizeof(line) - strlen(line), " %u:%s:%u",
				recs[i].id, recs[i].name, recs[i].p[0]);
	NOTICE("screen records:%s", line);
}

static void recs_add(struct screen_record *r)
{
	if (nr_recs >= MAX_RECS) {
		WARNING("hanahebi: too many screen records");
		return;
	}
	// insert after records with the same or lower id (stable)
	unsigned i = nr_recs;
	while (i > 0 && recs[i-1].id > r->id) {
		recs[i] = recs[i-1];
		i--;
	}
	recs[i] = *r;
	nr_recs++;
}

static void recs_write(unsigned no)
{
	static uint8_t buf[4 + MAX_RECS * REC_SIZE];
	memset(buf, 0, sizeof(buf));
	le_put32(buf, 0, nr_recs_snap);
	for (unsigned i = 0; i < nr_recs_snap; i++) {
		uint8_t *b = buf + 4 + i * REC_SIZE;
		le_put16(b, 0, recs_snap[i].id);
		memcpy(b + 2, recs_snap[i].name, 32);
		for (unsigned k = 0; k < 6; k++)
			le_put16(b, 34 + k * 2, recs_snap[i].p[k]);
	}
	FILE *f = file_open_utf8(save_path("SaveData%03u.dat", no), "wb");
	if (!f) {
		WARNING("hanahebi: cannot write screen records %u", no);
		return;
	}
	fwrite(buf, 4 + max(nr_recs_snap, FILE_RECS) * REC_SIZE, 1, f);
	fclose(f);
}

static void recs_read(unsigned no)
{
	static uint8_t buf[4 + MAX_RECS * REC_SIZE];
	memset(buf, 0, sizeof(buf));
	FILE *f = file_open_utf8(save_path("SaveData%03u.dat", no), "rb");
	size_t got = 0;
	if (f) {
		got = fread(buf, 1, sizeof(buf), f);
		if (got < 4)
			memset(buf, 0, 4);
		fclose(f);
	}
	nr_recs = min(le_get32(buf, 0), MAX_RECS);
	if (got >= 4 && nr_recs > (got - 4) / REC_SIZE)
		nr_recs = (got - 4) / REC_SIZE;
	for (unsigned i = 0; i < nr_recs; i++) {
		uint8_t *b = buf + 4 + i * REC_SIZE;
		recs[i].id = le_get16(b, 0);
		memcpy(recs[i].name, b + 2, 32);
		recs[i].name[31] = '\0';
		for (unsigned k = 0; k < 6; k++)
			recs[i].p[k] = le_get16(b, 34 + k * 2);
	}
}

static void hanahebi_screen_records(struct param_list *params)
{
	uint16_t key[2];
	switch (param_or(params, 0, 0)) {
	case 0: nr_recs = 0; break;
	case 1:
		key[0] = param_or(params, 1, 0);
		recs_remove_if(rec_id_is, key);
		break;
	case 2: recs_read(param_or(params, 1, 0)); break;
	case 3: recs_write(param_or(params, 1, 0)); break;
	case 4: {
		struct screen_record r = { .id = param_or(params, 1, 0) };
		const char *name = "";
		if (params->nr_params > 2 && params->params[2].type == MES_PARAM_STRING)
			name = params->params[2].str;
		strncpy(r.name, name, 31);
		for (unsigned k = 0; k < 6; k++)
			r.p[k] = param_or(params, 3 + k, 0);
		recs_add(&r);
		break;
	}
	case 5: {
		unsigned i = param_or(params, 1, 0);
		mem_set_var16(18, i < nr_recs ? recs[i].id : 0xffff);
		break;
	}
	case 6: {
		unsigned i = param_or(params, 1, 0);
		uint32_t dst = param_or(params, 3, 0);
		if (i < nr_recs && dst < sizeof(struct memory) - 32)
			memcpy(memory_raw + dst, recs[i].name, 32);
		break;
	}
	case 7: {
		unsigned i = param_or(params, 1, 0), k = param_or(params, 2, 0);
		if (i < nr_recs && k < 6)
			mem_set_var16(18, recs[i].p[k]);
		break;
	}
	case 8: // (8, id, "", p0): the scripts always pass an empty name
		key[0] = param_or(params, 1, 0);
		if (params->nr_params > 2 && params->params[2].type == MES_PARAM_STRING)
			key[1] = param_or(params, 3, 0);
		else
			key[1] = param_or(params, 2, 0);
		recs_remove_if(rec_id_p0_is, key);
		break;
	case 9:
		key[0] = param_or(params, 1, 0);
		rec_cmp_name = name_param(params, 2, 99);
		recs_remove_if(rec_id_name_is, key);
		break;
	default:
		log_unimplemented("System", 24, params);
	}
}

/*
 * System.function[26]: "already read" bits (MesSkip.dat, 0x14f2 bytes).
 *   0 load, 1 save, 2 clear, 3 set bit n, 4 test bit n -> var16[18]
 */
#define MESSKIP_SIZE 0x14f2
static uint8_t mes_skip[MESSKIP_SIZE];

static void hanahebi_read_flags(struct param_list *params)
{
	unsigned n = param_or(params, 1, 0);
	switch (param_or(params, 0, 0)) {
	case 0: {
		FILE *f = file_open_utf8(save_path("MesSkip.dat", 0), "rb");
		if (f) {
			if (fread(mes_skip, 1, MESSKIP_SIZE, f) != MESSKIP_SIZE)
				WARNING("hanahebi: short MesSkip.dat");
			fclose(f);
		}
		break;
	}
	case 1: {
		FILE *f = file_open_utf8(save_path("MesSkip.dat", 0), "wb");
		if (f) {
			fwrite(mes_skip, MESSKIP_SIZE, 1, f);
			fclose(f);
		}
		break;
	}
	case 2: memset(mes_skip, 0, MESSKIP_SIZE); break;
	case 3:
		if (n / 8 < MESSKIP_SIZE)
			mes_skip[n / 8] |= 0x80 >> (n % 8);
		break;
	case 4:
		mem_set_var16(18, n / 8 < MESSKIP_SIZE && (mes_skip[n / 8] & (0x80 >> (n % 8))));
		break;
	default:
		log_unimplemented("System", 26, params);
	}
}

/*
 * Util 12: save/load screen (HH2D.exe draws its own; this one is ours).
 *   (12, 0) save mode, (12, 1) load mode -> var16[18] = 0 save / 1 load / 2 close,
 *   var16[13] = slot (1..32). (12, 2) close, (12, 3, n) nothing.
 * The thumbnail (CG%03u.dat, 96x72 BGR bottom-up) is written when saving.
 */
#define SAVE_SLOTS 32
#define SLOTS_PER_PAGE 8
#define THUMB_W 96
#define THUMB_H 72
static uint8_t thumb_now[THUMB_W * THUMB_H * 3];
static int save_page = 0;

static void thumb_capture(void)
{
	SDL_Surface *src = SDL_ConvertSurfaceFormat(gfx_get_surface(0), SDL_PIXELFORMAT_RGB24, 0);
	if (!src)
		return;
	const int sx = 640 / THUMB_W, sy = 480 / THUMB_H;
	for (int y = 0; y < THUMB_H; y++) {
		for (int x = 0; x < THUMB_W; x++) {
			unsigned r = 0, g = 0, b = 0, n = 0;
			for (int yy = y * 480 / THUMB_H; yy < y * 480 / THUMB_H + sy; yy++) {
				uint8_t *p = (uint8_t*)src->pixels + yy * src->pitch + (x * 640 / THUMB_W) * 3;
				for (int xx = 0; xx < sx; xx++, p += 3, n++) {
					r += p[0]; g += p[1]; b += p[2];
				}
			}
			// stored bottom-up BGR like a DIB
			uint8_t *d = thumb_now + ((THUMB_H - 1 - y) * THUMB_W + x) * 3;
			d[0] = b / n; d[1] = g / n; d[2] = r / n;
		}
	}
	SDL_FreeSurface(src);
}

struct slot_info { bool used; char date[32]; SDL_Surface *thumb; };

/*
 * HH2D.exe save list (0x462ca0): 0x38 bytes per slot at 0x27c0 for slots
 * 1..30 (u8 used, u8 chapter (byte 0x391), u16 year, month, day, hour,
 * minute, char title[0x2c]). The scripts keep it in FLAG000 (LIBLARY sub 128:
 * System.function[4](8, 0, 1000, 4000) = bytes 0x26f8..0x3697); the
 * original's load screen shows a slot only when this entry is filled.
 */
#define SAVE_LIST_OFF 0x27c0
#define SAVE_LIST_SIZE 0x38
#define SAVE_LIST_SLOTS 30

static void save_list_set(unsigned slot)
{
	if (slot < 1 || slot > SAVE_LIST_SLOTS)
		return;
	uint8_t *e = memory_raw + SAVE_LIST_OFF + (slot - 1) * SAVE_LIST_SIZE;
	time_t t = time(NULL);
	struct tm *tm = localtime(&t);
	memset(e, 0, SAVE_LIST_SIZE);
	e[0] = 1;
	e[1] = memory_raw[0x391];
	le_put16(e, 2, tm->tm_year + 1900);
	le_put16(e, 4, tm->tm_mon + 1);
	le_put16(e, 6, tm->tm_mday);
	le_put16(e, 8, tm->tm_hour);
	le_put16(e, 10, tm->tm_min);
}

static void slot_info_get(unsigned no, struct slot_info *info)
{
	memset(info, 0, sizeof(*info));
	char *path = path_get_icase(flag_file(no));
	if (!path)
		return;
	FILE *f = file_open_utf8(path, "rb");
	char name[16] = {0};
	if (f) {
		if (fread(name, 1, 15, f) != 15)
			name[0] = 0;
		fclose(f);
	}
	info->used = name[0] && strncasecmp(name, "FLAGINI", 7);
	struct stat st;
	if (info->used && !stat(path, &st)) {
		struct tm *tm = localtime(&st.st_mtime);
		strftime(info->date, sizeof(info->date), "%Y/%m/%d %H:%M", tm);
	}
	free(path);
	if (!info->used)
		return;
	f = file_open_utf8(save_path("CG%03u.dat", no), "rb");
	if (!f)
		return;
	uint8_t buf[THUMB_W * THUMB_H * 3];
	if (fread(buf, sizeof(buf), 1, f) == 1) {
		info->thumb = SDL_CreateRGBSurfaceWithFormat(0, THUMB_W, THUMB_H, 24, SDL_PIXELFORMAT_RGB24);
		for (int y = 0; y < THUMB_H; y++) {
			uint8_t *d = (uint8_t*)info->thumb->pixels + y * info->thumb->pitch;
			uint8_t *s = buf + (THUMB_H - 1 - y) * THUMB_W * 3;
			for (int x = 0; x < THUMB_W; x++, d += 3, s += 3) {
				d[0] = s[2]; d[1] = s[1]; d[2] = s[0];
			}
		}
	}
	fclose(f);
}

static void work_text(int x, int y, const char *text)
{
	while (*text) {
		int ch;
		text = utf8_next(text, &ch);
		x += gfx_text_draw_glyph(x, y, WORK_SURFACE, ch);
	}
}

// screen layout
enum { SL_TAB_SAVE = 100, SL_TAB_LOAD, SL_CLOSE, SL_PAGE0 = 200 };
static void slot_rect(int id, SDL_Rect *r)
{
	if (id >= SL_PAGE0) {
		*r = (SDL_Rect){ 200 + (id - SL_PAGE0) * 60, 436, 52, 34 };
	} else if (id == SL_TAB_SAVE) {
		*r = (SDL_Rect){ 20, 10, 130, 40 };
	} else if (id == SL_TAB_LOAD) {
		*r = (SDL_Rect){ 160, 10, 130, 40 };
	} else if (id == SL_CLOSE) {
		*r = (SDL_Rect){ 510, 10, 110, 40 };
	} else {
		*r = (SDL_Rect){ 20 + (id % 2) * 306, 60 + (id / 2) * 92, 294, 86 };
	}
}

static int slot_hit(int x, int y)
{
	static const int ids[] = { SL_TAB_SAVE, SL_TAB_LOAD, SL_CLOSE,
		SL_PAGE0, SL_PAGE0 + 1, SL_PAGE0 + 2, SL_PAGE0 + 3 };
	SDL_Rect r;
	for (int i = 0; i < SLOTS_PER_PAGE; i++) {
		slot_rect(i, &r);
		if (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h)
			return i;
	}
	for (unsigned i = 0; i < ARRAY_SIZE(ids); i++) {
		slot_rect(ids[i], &r);
		if (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h)
			return ids[i];
	}
	return -1;
}

static void box(SDL_Surface *ov, int id, bool hl, bool active)
{
	SDL_Rect r, in;
	slot_rect(id, &r);
	in = (SDL_Rect){ r.x + 2, r.y + 2, r.w - 4, r.h - 4 };
	SDL_CALL(SDL_FillRect, ov, &r, SDL_MapRGBA(ov->format, hl ? 230 : 150, 40, 40, 240));
	SDL_CALL(SDL_FillRect, ov, &in, SDL_MapRGBA(ov->format,
			active ? 110 : hl ? 70 : 25, active ? 30 : 20, active ? 30 : 20, 235));
}

static void save_screen_draw(bool save_mode, struct slot_info *info, int hover)
{
	SDL_Surface *ov = gfx_get_overlay(2);
	SDL_CALL(SDL_FillRect, ov, NULL, SDL_MapRGBA(ov->format, 0, 0, 0, 200));
	gfx_fill(0, 0, 640, 480, WORK_SURFACE, 0);
	gfx_text_set_colors(0, 0xffffff);
	gfx_text_set_size(22, 0);
	box(ov, SL_TAB_SAVE, hover == SL_TAB_SAVE, save_mode);
	box(ov, SL_TAB_LOAD, hover == SL_TAB_LOAD, !save_mode);
	box(ov, SL_CLOSE, hover == SL_CLOSE, false);
	work_text(20 + 43, 19, "저장");
	work_text(160 + 21, 19, "불러오기");
	work_text(510 + 33, 19, "닫기");
	for (int i = 0; i < 4; i++) {
		box(ov, SL_PAGE0 + i, hover == SL_PAGE0 + i, save_page == i);
		char t[4];
		snprintf(t, sizeof(t), "%d", i + 1);
		work_text(200 + i * 60 + 20, 442, t);
	}
	gfx_text_set_size(18, 0);
	for (int i = 0; i < SLOTS_PER_PAGE; i++) {
		SDL_Rect r;
		slot_rect(i, &r);
		box(ov, i, hover == i, false);
		struct slot_info *si = &info[i];
		SDL_Rect tr = { r.x + 7, r.y + 7, THUMB_W, THUMB_H };
		if (si->thumb) {
			SDL_CALL(SDL_BlitSurface, si->thumb, NULL, ov, &tr);
		} else {
			SDL_CALL(SDL_FillRect, ov, &tr, SDL_MapRGBA(ov->format, 0, 0, 0, 255));
		}
		char t[48];
		snprintf(t, sizeof(t), "No.%02d", save_page * SLOTS_PER_PAGE + i + 1);
		work_text(r.x + 115, r.y + 12, t);
		work_text(r.x + 115, r.y + 48, si->used ? si->date : "비어 있음");
	}
	SDL_Surface *ts = gfx_get_surface(WORK_SURFACE);
	SDL_CALL(SDL_SetColorKey, ts, SDL_TRUE, SDL_MapRGB(ts->format, 0, 0, 0));
	SDL_CALL(SDL_BlitSurface, ts, NULL, ov, NULL);
	SDL_CALL(SDL_SetColorKey, ts, SDL_FALSE, 0);
	gfx_overlay_enable(2);
	gfx_screen_dirty();
}

static bool confirm(const char *question)
{
	const char *items[] = { question, "예", "아니오" };
	// the first item is only a label; pick again if chosen
	while (true) {
		int r = choice_run(items, 3);
		if (r != 0)
			return r == 1;
	}
}

/*
 * Util 5: system menu. HH2D.exe uses the Windows menu bar; we show a popup.
 * var16[18]: 1 save, 2 load, 4 backlog, 5 hide message window, 7 status,
 * 9 title, 10 quit, 11 (or cancel) close.
 */
static void util_system_menu(void)
{
	static const struct { const char *text; unsigned code; } items[] = {
		{ "저장하기", 1 },
		{ "불러오기", 2 },
		{ "지난 대사 보기", 4 },
		{ "메시지창 숨기기", 5 },
		{ "가진 도구 보기", 6 },
		{ "상태 보기", 7 },
		{ "환경 설정", 8 },
		{ "용어 사전", 100 },
		{ "타이틀로 돌아가기", 9 },
		{ "게임 종료", 10 },
		{ "돌아가기", 11 },
	};
	const char *text[ARRAY_SIZE(items)];
	for (unsigned i = 0; i < ARRAY_SIZE(items); i++)
		text[i] = items[i].text;
	int r;
	unsigned code;
	while (true) {
		r = choice_run(text, ARRAY_SIZE(items));
		code = r < 0 ? 11 : items[r].code;
		if (code != 100)
			break;
		dic_list(); // ours: the dictionary as a list (not a script menu code)
	}
	if ((code == 9 || code == 10) && !confirm(code == 9 ? "타이틀로 돌아갈까요?" : "게임을 끝낼까요?"))
		code = 11;
	mem_set_var16(18, code);
}

/*
 * Util 11000: title menu (HH2D.exe 0x475d80). Buttons come from title_p.gcc
 * (200x40 each; columns: normal, -, highlighted, disabled). Returns
 * var16[18] = menu * 0x100 + item.
 *   menu 0: 0 start (submenu 1 if var4[4212]), 1 continue (shown if
 *           var4[4119]), 2 extras (submenu 2), 3 quit
 *   menu 1: 0 from the prologue, 1 from chapter 1, 2 back
 *   menu 2: 0 music, 1 CG, 2 scenes, 3 endings, 4 free training (shown if
 *           var4[5100+n]), 5 back
 */
struct title_button { unsigned id; int x, y, src_y; bool enabled; };

static unsigned title_buttons(unsigned menu, struct title_button *b)
{
	unsigned n = 0;
	uint8_t *v4 = memory_raw + VAR4_OFF;
	bool cont = v4[4119] == 1;
	// main column
	int y0 = cont ? 0x118 : 0x148;
	b[n++] = (struct title_button) { 0x000, 0x1b8, y0, 0x00, menu == 0 };
	if (cont)
		b[n++] = (struct title_button) { 0x001, 0x1b8, 0x148, 0x28, menu == 0 };
	b[n++] = (struct title_button) { 0x002, 0x1b8, 0x178, 0x50, menu == 0 };
	b[n++] = (struct title_button) { 0x003, 0x1b8, 0x1a8, 0x78, menu == 0 };
	if (menu == 1) {
		b[n++] = (struct title_button) { 0x100, 0xdc, 0x118, 400, true };
		b[n++] = (struct title_button) { 0x101, 0xdc, 0x148, 0x1b8, true };
		b[n++] = (struct title_button) { 0x102, 0xdc, 0x178, 0x168, true };
	} else if (menu == 2) {
		b[n++] = (struct title_button) { 0x205, 0xdc, 0x1a8, 0x168, true };
		int y = 0x178;
		for (int i = 4; i >= 0; i--) {
			if (v4[5100 + i] != 1 && !hh_unlock_all())
				continue;
			b[n++] = (struct title_button) { 0x200 + i, 0xdc, y, 0xa0 + i * 0x28, true };
			y -= 0x30;
		}
	}
	return n;
}

static void title_draw(SDL_Surface *parts, unsigned menu, struct title_button *b,
		unsigned n, int hover)
{
	SDL_Surface *ov = gfx_get_overlay(2);
	SDL_CALL(SDL_FillRect, ov, NULL, SDL_MapRGBA(ov->format, 0, 0, 0, 0));
	for (unsigned i = 0; i < n; i++) {
		int col = 0;
		if (!b[i].enabled)
			col = (menu == 1 && b[i].id == 0) || (menu == 2 && b[i].id == 2) ? 2 : 3;
		else if ((int)i == hover)
			col = 2;
		SDL_Rect src = { col * 200, b[i].src_y, 200, 40 };
		SDL_Rect dst = { b[i].x, b[i].y, 200, 40 };
		SDL_CALL(SDL_BlitSurface, parts, &src, ov, &dst);
	}
	gfx_overlay_enable(2);
	gfx_screen_dirty();
}

static int title_hit(struct title_button *b, unsigned n)
{
	unsigned cx, cy;
	cursor_get_pos(&cx, &cy);
	for (unsigned i = 0; i < n; i++) {
		if (b[i].enabled && (int)cx >= b[i].x && (int)cx < b[i].x + 200
				&& (int)cy >= b[i].y && (int)cy < b[i].y + 40)
			return i;
	}
	return -1;
}

/*
 * Korean labels for title_p.gcc: the Japanese text in the middle of each
 * button is replaced by a horizontal gradient between the button's own
 * pixels left and right of the text, then Korean text is drawn on it.
 */
static const char *title_labels_ko[12] = {
	"시작", "이어하기", "여흥", "종료", "음악 감상", "그림 감상",
	"장면 회상", "엔딩 회상", "자유 조교", "돌아가기", "서장부터", "제1장부터",
};

static void title_label(SDL_Surface *parts, int bx, int by, const char *text, uint32_t color)
{
	// render white text on black into the work surface, then use it as coverage
	gfx_fill(0, 0, 640, 480, WORK_SURFACE, 0);
	gfx_text_set_colors(0, 0xffffff);
	gfx_text_set_size(22, 0);
	int tw = text_width(text);
	int x = 4;
	for (const char *t = text; *t; ) {
		int ch;
		t = utf8_next(t, &ch);
		x += gfx_text_draw_glyph(x, 4, WORK_SURFACE, ch);
	}
	SDL_Surface *ws = SDL_ConvertSurfaceFormat(gfx_get_surface(WORK_SURFACE), SDL_PIXELFORMAT_RGB24, 0);
	int ox = bx + (200 - tw) / 2 - 4, oy = by + 7 - 4;
	uint8_t *dst = parts->pixels;
	for (int pass = 0; pass < 2; pass++) {
		// pass 0: dark outline, pass 1: text
		for (int y = 0; y < 34; y++) {
			for (int x = 0; x < tw + 8; x++) {
				int a = 0;
				if (pass == 0) {
					for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
						int sx = x + dx, sy = y + dy;
						if (sx < 0 || sy < 0 || sx >= tw + 8 || sy >= 34)
							continue;
						a = max(a, ((uint8_t*)ws->pixels)[sy * ws->pitch + sx * 3]);
					}
				} else {
					a = ((uint8_t*)ws->pixels)[y * ws->pitch + x * 3];
				}
				if (!a)
					continue;
				int px = ox + x, py = oy + y;
				if (px < bx || px >= bx + 200 || py < by || py >= by + 40)
					continue;
				uint8_t *d = dst + py * parts->pitch + px * 4;
				uint32_t c = pass ? color : 0x200808;
				uint8_t rgb[3] = { c >> 16, (c >> 8) & 0xff, c & 0xff };
				for (int k = 0; k < 3; k++)
					d[k] = (d[k] * (255 - a) + rgb[k] * a) / 255;
			}
		}
	}
	SDL_FreeSurface(ws);
}

static void title_parts_korean(SDL_Surface *parts)
{
	uint8_t *px = parts->pixels;
	for (int row = 0; row < 12; row++) {
		for (int col = 0; col < 4; col++) {
			int bx = col * 200, by = row * 40;
			// erase the text area
			for (int y = by + 7; y < by + 33; y++) {
				uint8_t *l = px + y * parts->pitch + (bx + 36) * 4;
				uint8_t *r = px + y * parts->pitch + (bx + 164) * 4;
				for (int x = bx + 37; x < bx + 164; x++) {
					int t = (x - (bx + 36)) * 256 / 128;
					uint8_t *d = px + y * parts->pitch + x * 4;
					for (int k = 0; k < 4; k++)
						d[k] = (l[k] * (256 - t) + r[k] * t) >> 8;
					if (col == 2) {
						// highlighted: a soft white glow in the middle
						int dx = x - (bx + 100), dy = (y - (by + 20)) * 4;
						int g = 160 - (dx * dx + dy * dy) / 40;
						if (g > 0)
							for (int k = 0; k < 3; k++)
								d[k] = d[k] + (255 - d[k]) * g / 255;
					}
				}
			}
			// rows above/below: erase only the middle (inside the ellipse border)
			for (int y = by + 3; y < by + 37; y++) {
				if (y >= by + 7 && y < by + 33)
					continue;
				uint8_t *l = px + y * parts->pitch + (bx + 58) * 4;
				uint8_t *r = px + y * parts->pitch + (bx + 142) * 4;
				for (int x = bx + 59; x < bx + 142; x++) {
					int t = (x - (bx + 58)) * 256 / 84;
					uint8_t *d = px + y * parts->pitch + x * 4;
					for (int k = 0; k < 4; k++)
						d[k] = (l[k] * (256 - t) + r[k] * t) >> 8;
				}
			}
			static const uint32_t colors[4] = { 0xf4e8c0, 0xd8d0f0, 0xc01818, 0x7a7a7a };
			title_label(parts, bx, by, title_labels_ko[row], colors[col]);
		}
	}
}

static void util_title_menu(unsigned menu)
{
	if (!getenv("HH_DEBUG_ITEM"))
		memset(item_owned, 0, sizeof(item_owned));
	vm_call_stack_set_resume(NULL, 0);
	struct cg *cg = hh_cg_load("title_p.gcc");
	if (!cg) {
		mem_set_var16(18, 0);
		return;
	}
	SDL_Surface *parts = SDL_CreateRGBSurfaceWithFormatFrom(cg->pixels, cg->metrics.w,
			cg->metrics.h, 32, cg->metrics.w * 4, SDL_PIXELFORMAT_RGBA32);
	SDL_SetSurfaceBlendMode(parts, SDL_BLENDMODE_NONE);
	if (text_encoding_is_cp949())
		title_parts_korean(parts);
	if (menu > 2)
		menu = 0;
	struct title_button b[12];
	unsigned n = title_buttons(menu, b);
	int hover = -1, last = -2, result = -1;
	input_wait_until_up(INPUT_ACTIVATE);
	while (result < 0) {
		int h = title_hit(b, n);
		if (h >= 0)
			hover = h;
		// keyboard: move between enabled buttons
		int dir = input_down(INPUT_UP) ? -1 : input_down(INPUT_DOWN) ? 1 : 0;
		if (dir) {
			int i = hover;
			for (unsigned k = 0; k < n; k++) {
				i = (i + dir + (int)n) % (int)n;
				if (b[i].enabled)
					break;
			}
			hover = i;
			input_wait_until_up(dir < 0 ? INPUT_UP : INPUT_DOWN);
		}
		if (hover != last) {
			title_draw(parts, menu, b, n, hover);
			last = hover;
		}
		bool back = input_down(INPUT_CANCEL) && menu != 0;
		if (back)
			input_wait_until_up(INPUT_CANCEL);
		if (input_down(INPUT_ACTIVATE)) {
			h = title_hit(b, n);
			if (h >= 0)
				hover = h;
			input_wait_until_up(INPUT_ACTIVATE);
			if (hover >= 0 && b[hover].enabled) {
				unsigned id = b[hover].id;
				if (id == 0x102 || id == 0x205) {
					back = true;
				} else if ((id == 0x000 && memory_raw[VAR4_OFF + 4212]) || id == 0x002) {
					audio_se_play("hh_217.wav", 2);
					menu = id == 0 ? 1 : 2;
					n = title_buttons(menu, b);
					hover = -1; last = -2;
					continue;
				} else {
					audio_se_play("hh_217.wav", 2);
					result = id;
				}
			}
		}
		if (back) {
			audio_se_play("hh_218.wav", 2);
			menu = 0;
			n = title_buttons(menu, b);
			hover = -1; last = -2;
			continue;
		}
		vm_peek();
		vm_delay(16);
	}
	SDL_FreeSurface(parts);
	cg_free(cg);
	gfx_overlay_disable(2);
	gfx_screen_dirty();
	mem_set_var16(18, result);
}

/*
 * Util 24000: music mode (our own list). (24000, first, current) ->
 * var16[18] = track 1..24, 30 stop, 0 back.
 */
static void util_music_mode(unsigned current)
{
	char labels[26][32];
	const char *items[26];
	for (unsigned i = 0; i < 24; i++) {
		snprintf(labels[i], sizeof(labels[i]), "%s 곡 %02u", i == current ? "▶" : "♪", i + 1);
		items[i] = labels[i];
	}
	items[24] = "정지";
	items[25] = "돌아가기";
	int r = choice_run(items, 26);
	mem_set_var16(18, r < 0 || r == 25 ? 0 : r == 24 ? 30 : r + 1);
}

/*
 * Util 21000: CG gallery (our own screens). The CG lists are the .itm files
 * in data.arc (HH2D.exe 0x427c50): u32 nr_groups, then 0xff8-byte groups:
 * u32 unlock flag (var4 index), u32 nr_entries, entries of 0x44 bytes:
 * up to 4 x (char name[8], char code[8]) image layers, u32 unlock flag.
 */
#define CG_GROUP_SIZE 0xff8
#define CG_ENTRY_SIZE 0x44

static const char *cg_list_files[10] = {
	"sizu_normal.itm", "kei_normal.itm", "kyou_normal.itm", "mit_normal.itm", "cha_normal.itm",
	"sizu_choukyou.itm", "kei_choukyou.itm", "kyou_choukyou.itm", "mit_choukyou.itm",
	"cha_choukyou.itm",
};
static const char *cg_list_names[10] = {
	"시즈코", "케이코", "쿄코", "미츠코", "체코",
	"시즈코 (조교)", "케이코 (조교)", "쿄코 (조교)", "미츠코 (조교)", "체코 (조교)",
};

static bool var4_set(uint32_t i)
{
	// HH_DEBUG_UNLOCK=1 or the setting "회상·감상 전부 열기" shows every CG
	if (hh_unlock_all())
		return true;
	return i < VAR4_SIZE && memory_raw[VAR4_OFF + i] == 1;
}

static const uint8_t *cg_group(struct archive_data *itm, unsigned g)
{
	size_t off = 4 + (size_t)g * CG_GROUP_SIZE;
	return off + CG_GROUP_SIZE <= itm->size ? itm->data + off : NULL;
}

static unsigned cg_nr_groups(struct archive_data *itm)
{
	if (itm->size < 4)
		return 0;
	return min(le_get32(itm->data, 0), (uint32_t)((itm->size - 4) / CG_GROUP_SIZE));
}

// layer `l` of entry `e` of a group, or NULL
static const char *cg_layer(const uint8_t *grp, unsigned e, unsigned l, char *buf)
{
	unsigned n = le_get32(grp, 4);
	if (e >= n || l >= 4 || 8 + (e + 1) * CG_ENTRY_SIZE > CG_GROUP_SIZE)
		return NULL;
	const char *name = (const char*)grp + 8 + e * CG_ENTRY_SIZE + l * 16;
	if (!name[0])
		return NULL;
	snprintf(buf, 32, "%.8s.gcc", name);
	return buf;
}

static SDL_Surface *cg_surface(const char *name)
{
	struct cg *cg = hh_cg_load(name);
	if (!cg)
		return NULL;
	SDL_Surface *s = NULL;
	if (!cg->palette && cg->metrics.bpp != 8) {
		SDL_Surface *tmp = SDL_CreateRGBSurfaceWithFormatFrom(cg->pixels, cg->metrics.w,
				cg->metrics.h, 32, cg->metrics.w * 4, SDL_PIXELFORMAT_RGBA32);
		s = SDL_ConvertSurfaceFormat(tmp, SDL_PIXELFORMAT_RGBA32, 0);
		SDL_FreeSurface(tmp);
		SDL_SetSurfaceBlendMode(s, SDL_BLENDMODE_NONE);
	}
	cg_free(cg);
	return s;
}

static void cg_show_full(SDL_Surface *img)
{
	SDL_Surface *ov = gfx_get_overlay(2);
	SDL_CALL(SDL_FillRect, ov, NULL, SDL_MapRGBA(ov->format, 0, 0, 0, 255));
	SDL_Rect r = { 0, 0, 640, 480 };
	SDL_CALL(SDL_BlitScaled, img, NULL, ov, &r);
	gfx_overlay_enable(2);
	gfx_screen_dirty();
}

// wait for a click: true = next, false = cancel
static bool cg_wait_click(void)
{
	input_wait_until_up(INPUT_ACTIVATE);
	while (true) {
		if (input_down(INPUT_ACTIVATE)) {
			input_wait_until_up(INPUT_ACTIVATE);
			return true;
		}
		if (input_down(INPUT_CANCEL)) {
			input_wait_until_up(INPUT_CANCEL);
			return false;
		}
		vm_peek();
		vm_delay(16);
	}
}

// show all unlocked images of a group, one per click
static void cg_view_group(const uint8_t *grp)
{
	unsigned n = le_get32(grp, 4);
	for (unsigned e = 0; e < n && e < 58; e++) {
		if (!var4_set(le_get32(grp, 0x48 + e * CG_ENTRY_SIZE)))
			continue;
		for (unsigned l = 0; l < 4; l++) {
			char buf[32];
			const char *name = cg_layer(grp, e, l, buf);
			if (!name)
				continue;
			SDL_Surface *img = cg_surface(name);
			if (!img)
				continue;
			cg_show_full(img);
			SDL_FreeSurface(img);
			if (!cg_wait_click())
				return;
		}
	}
}

#define CG_COLS 4
#define CG_ROWS 3
#define CG_PER_PAGE (CG_COLS * CG_ROWS)
#define CG_TW 136
#define CG_TH 102

static void cg_thumb_rect(unsigned i, SDL_Rect *r)
{
	*r = (SDL_Rect) { 28 + (i % CG_COLS) * 148, 20 + (i / CG_COLS) * 128, CG_TW, CG_TH };
}

static void cg_grid_draw(struct archive_data *itm, unsigned list, unsigned page,
		SDL_Surface **thumbs, int hover)
{
	SDL_Surface *ov = gfx_get_overlay(2);
	SDL_CALL(SDL_FillRect, ov, NULL, SDL_MapRGBA(ov->format, 16, 6, 8, 245));
	gfx_fill(0, 0, 640, 480, WORK_SURFACE, 0);
	gfx_text_set_colors(0, 0xffffff);
	gfx_text_set_size(18, 0);
	unsigned n = cg_nr_groups(itm);
	for (unsigned i = 0; i < CG_PER_PAGE && page * CG_PER_PAGE + i < n; i++) {
		SDL_Rect r, b;
		cg_thumb_rect(i, &r);
		b = (SDL_Rect) { r.x - 3, r.y - 3, r.w + 6, r.h + 6 };
		SDL_CALL(SDL_FillRect, ov, &b, SDL_MapRGBA(ov->format,
				(int)i == hover ? 230 : 120, 30, 30, 255));
		if (thumbs[i]) {
			SDL_CALL(SDL_BlitScaled, thumbs[i], NULL, ov, &r);
		} else {
			SDL_CALL(SDL_FillRect, ov, &r, SDL_MapRGBA(ov->format, 30, 30, 30, 255));
			work_text(r.x + r.w / 2 - 6, r.y + r.h / 2 - 10, "?");
		}
	}
	unsigned pages = (n + CG_PER_PAGE - 1) / CG_PER_PAGE;
	char t[64];
	snprintf(t, sizeof(t), "%s   %u / %u", cg_list_names[list], page + 1, max(pages, 1u));
	work_text(28, 420, t);
	work_text(400, 420, "◀ 이전");
	work_text(480, 420, "다음 ▶");
	work_text(560, 420, "닫기");
	SDL_Surface *ts = gfx_get_surface(WORK_SURFACE);
	SDL_CALL(SDL_SetColorKey, ts, SDL_TRUE, SDL_MapRGB(ts->format, 0, 0, 0));
	SDL_CALL(SDL_BlitSurface, ts, NULL, ov, NULL);
	SDL_CALL(SDL_SetColorKey, ts, SDL_FALSE, 0);
	gfx_overlay_enable(2);
	gfx_screen_dirty();
}

static void cg_load_thumbs(struct archive_data *itm, unsigned page, SDL_Surface **thumbs)
{
	unsigned n = cg_nr_groups(itm);
	for (unsigned i = 0; i < CG_PER_PAGE; i++) {
		if (thumbs[i])
			SDL_FreeSurface(thumbs[i]);
		thumbs[i] = NULL;
		unsigned g = page * CG_PER_PAGE + i;
		const uint8_t *grp = g < n ? cg_group(itm, g) : NULL;
		if (!grp || !var4_set(le_get32(grp, 0)))
			continue;
		char buf[32];
		const char *name = cg_layer(grp, 0, 0, buf);
		SDL_Surface *img = name ? cg_surface(name) : NULL;
		if (!img)
			continue;
		thumbs[i] = SDL_CreateRGBSurfaceWithFormat(0, CG_TW, CG_TH, 32, SDL_PIXELFORMAT_RGBA32);
		SDL_CALL(SDL_BlitScaled, img, NULL, thumbs[i], NULL);
		SDL_FreeSurface(img);
	}
}

static void cg_list_run(unsigned list)
{
	struct archive_data *itm = asset_data_load(cg_list_files[list]);
	if (!itm)
		return;
	unsigned n = cg_nr_groups(itm), pages = max((n + CG_PER_PAGE - 1) / CG_PER_PAGE, 1u);
	unsigned page = 0;
	SDL_Surface *thumbs[CG_PER_PAGE] = {0};
	cg_load_thumbs(itm, page, thumbs);
	int hover = -1, last = -2;
	input_wait_until_up(INPUT_ACTIVATE);
	while (true) {
		unsigned cx, cy;
		cursor_get_pos(&cx, &cy);
		hover = -1;
		for (unsigned i = 0; i < CG_PER_PAGE; i++) {
			SDL_Rect r;
			cg_thumb_rect(i, &r);
			if ((int)cx >= r.x && (int)cx < r.x + r.w && (int)cy >= r.y && (int)cy < r.y + r.h)
				hover = i;
		}
		if (hover != last) {
			cg_grid_draw(itm, list, page, thumbs, hover);
			last = hover;
		}
		if (input_down(INPUT_CANCEL)) {
			input_wait_until_up(INPUT_CANCEL);
			break;
		}
		bool prev = input_down(INPUT_LEFT), next = input_down(INPUT_RIGHT);
		if (input_down(INPUT_ACTIVATE)) {
			input_wait_until_up(INPUT_ACTIVATE);
			cursor_get_pos(&cx, &cy);
			hover = -1;
			for (unsigned i = 0; i < CG_PER_PAGE; i++) {
				SDL_Rect r;
				cg_thumb_rect(i, &r);
				if ((int)cx >= r.x && (int)cx < r.x + r.w && (int)cy >= r.y && (int)cy < r.y + r.h)
					hover = i;
			}
			if (cy >= 410 && cx >= 550)
				break;
			prev = prev || (cy >= 410 && cx >= 390 && cx < 470);
			next = next || (cy >= 410 && cx >= 470 && cx < 550);
			unsigned g = page * CG_PER_PAGE + hover;
			if (hover >= 0 && thumbs[hover] && g < n) {
				cg_view_group(cg_group(itm, g));
				last = -2;
			}
		}
		if (prev || next) {
			input_wait_until_up(prev ? INPUT_LEFT : INPUT_RIGHT);
			page = (page + (prev ? pages - 1 : 1)) % pages;
			cg_load_thumbs(itm, page, thumbs);
			last = -2;
		}
		vm_peek();
		vm_delay(16);
	}
	for (unsigned i = 0; i < CG_PER_PAGE; i++) {
		if (thumbs[i])
			SDL_FreeSurface(thumbs[i]);
	}
	archive_data_release(itm);
}

static void util_cg_mode(void)
{
	const char *items[11];
	for (unsigned i = 0; i < 10; i++)
		items[i] = cg_list_names[i];
	items[10] = "돌아가기";
	while (true) {
		int r = choice_run(items, 11);
		if (r < 0 || r == 10)
			break;
		cg_list_run(r);
	}
	gfx_overlay_disable(2);
	gfx_screen_dirty();
}

/*
 * Util 23000: scene replay (our own screens). Unlock flags per character tab
 * from HH2D.exe 0x5982b8 (var4 index, nonzero = seen). Returns var16[9] =
 * tab + 1 (0 = back) and var16[18] = scene + 1.
 */
static const uint16_t scene_flags[5][15] = {
	{ 5000, 5001, 5002, 5003, 5008, 5009, 5010, 5014, 5017, 5020, 5027, 5032, 5037, 5047, 5049 },
	{ 5004, 5005, 5011, 5024, 5034, 5036, 5039, 5041, 5048, 5050 },
	{ 5012, 5013, 5016, 5019, 5023, 5028, 5031, 5051 },
	{ 5018, 5021, 5022, 5025, 5026, 5029, 5033, 5038, 5052 },
	{ 5006, 5007, 5015, 5030, 5035, 5040, 5042, 5043, 5044, 5045, 5046 },
};
static const unsigned scene_counts[5] = { 15, 10, 8, 9, 11 };
static const char *scene_tabs[5] = { "시즈코", "케이코", "쿄코", "미츠코", "체코 외" };

// Util 22000: endings (HH2D.exe 0x597ba0)
static const uint16_t ending_flags[6][13] = {
	{ 5069, 5070, 5071, 5072 },
	{ 5073, 5074, 5075, 5076 },
	{ 5077, 5078, 5079, 5080 },
	{ 5081, 5082, 5083, 5084 },
	{ 5066, 5067, 5068, 5085 },
	{ 5053, 5054, 5055, 5056, 5057, 5058, 5059, 5060, 5061, 5062, 5063, 5064, 5065 },
};
static const unsigned ending_counts[6] = { 4, 4, 4, 4, 4, 13 };
static const char *ending_tabs[6] = { "시즈코", "케이코", "쿄코", "미츠코", "체코 외", "배드 엔딩" };

static bool flag_seen(uint16_t f)
{
	if (hh_unlock_all())
		return true;
	return f < VAR4_SIZE && memory_raw[VAR4_OFF + f] != 0;
}

// tab list -> item list; var16[9] = tab + 1 (0 = back), var16[18] = item + 1
static void replay_menu(unsigned nr_tabs, const char **tabs, const unsigned *counts,
		const uint16_t *flags, unsigned stride, const char *item_word, unsigned last_tab)
{
	mem_set_var16(9, 0);
	mem_set_var16(18, 0);
	unsigned tab = last_tab < nr_tabs ? last_tab : 0;
	bool choose_tab = true;
	while (true) {
		if (choose_tab) {
			const char *items[8];
			for (unsigned t = 0; t < nr_tabs; t++)
				items[t] = tabs[t];
			items[nr_tabs] = "돌아가기";
			int r = choice_run(items, nr_tabs + 1);
			if (r < 0 || r == (int)nr_tabs)
				return;
			tab = r;
		}
		char labels[16][48];
		const char *items[17];
		unsigned n = counts[tab];
		for (unsigned i = 0; i < n; i++) {
			if (flag_seen(flags[tab * stride + i]))
				snprintf(labels[i], sizeof(labels[i]), "%s %s %02u", tabs[tab], item_word, i + 1);
			else
				snprintf(labels[i], sizeof(labels[i]), "???");
			items[i] = labels[i];
		}
		items[n] = "돌아가기";
		int r = choice_run(items, n + 1);
		if (r < 0 || r == (int)n) {
			choose_tab = true;
			continue;
		}
		if (!flag_seen(flags[tab * stride + r])) {
			choose_tab = false;
			continue;
		}
		mem_set_var16(9, tab + 1);
		mem_set_var16(18, r + 1);
		return;
	}
}

static void util_scene_mode(unsigned last_tab)
{
	replay_menu(5, scene_tabs, scene_counts, &scene_flags[0][0], 15, "장면", last_tab);
}

static void util_ending_mode(unsigned last_tab)
{
	replay_menu(6, ending_tabs, ending_counts, &ending_flags[0][0], 13, "엔딩", last_tab);
}

/*
 * Util 64: investigating a room (HH2D.exe 0x41bd40, 0x41cb90, 0x41c900).
 *   (64, "bga_NNN.bmp", "FASareaNN.itm", k)
 * Clickable areas: bga_NNN.dat (640x480 bytes, bottom-up, 0/0xff = none).
 * The button at (504,424)-(632,472) leaves the room (20); right click = 100.
 * On a click: var16[18] = area; if the .itm table (6 x 13 x 3 bytes) has an
 * item at [var4[785] - 4][area][k], var32[18] = 1 and var16[8] = item.
 */
#define ROOM_BTN_X 504
#define ROOM_BTN_Y 424
#define ROOM_BTN_W 128
#define ROOM_BTN_H 48

static void room_draw(const uint8_t *areas, int hover)
{
	SDL_Surface *ov = gfx_get_overlay(2);
	SDL_CALL(SDL_FillRect, ov, NULL, SDL_MapRGBA(ov->format, 0, 0, 0, 0));
	// highlight the area under the cursor
	if (hover > 0 && hover < 0xff && hover != 20) {
		SDL_LockSurface(ov);
		uint32_t c = SDL_MapRGBA(ov->format, 255, 255, 255, 60);
		for (int y = 0; y < 480; y++) {
			const uint8_t *m = areas + (479 - y) * 640;
			uint32_t *d = (uint32_t*)((uint8_t*)ov->pixels + y * ov->pitch);
			for (int x = 0; x < 640; x++) {
				if (m[x] == hover)
					d[x] = c;
			}
		}
		SDL_UnlockSurface(ov);
	}
	SDL_Rect b = { ROOM_BTN_X, ROOM_BTN_Y, ROOM_BTN_W, ROOM_BTN_H };
	SDL_Rect in = { b.x + 3, b.y + 3, b.w - 6, b.h - 6 };
	SDL_CALL(SDL_FillRect, ov, &b, SDL_MapRGBA(ov->format, hover == 20 ? 240 : 160, 30, 30, 240));
	SDL_CALL(SDL_FillRect, ov, &in, SDL_MapRGBA(ov->format, hover == 20 ? 110 : 40, 10, 10, 230));
	gfx_fill(0, 0, 640, 480, WORK_SURFACE, 0);
	gfx_text_set_colors(0, 0xffffff);
	gfx_text_set_size(18, 0);
	const char *label = "방에서 나가기";
	work_text(b.x + (b.w - (int)text_width(label)) / 2, b.y + 13, label);
	SDL_Surface *ts = gfx_get_surface(WORK_SURFACE);
	SDL_CALL(SDL_SetColorKey, ts, SDL_TRUE, SDL_MapRGB(ts->format, 0, 0, 0));
	SDL_CALL(SDL_BlitSurface, ts, &b, ov, &b);
	SDL_CALL(SDL_SetColorKey, ts, SDL_FALSE, 0);
	gfx_overlay_enable(2);
	gfx_screen_dirty();
}

static int room_hit(const uint8_t *areas, unsigned x, unsigned y)
{
	if (x >= ROOM_BTN_X && x < ROOM_BTN_X + ROOM_BTN_W
			&& y >= ROOM_BTN_Y && y < ROOM_BTN_Y + ROOM_BTN_H)
		return 20;
	if (x >= 640 || y >= 480)
		return 0xff;
	return areas[(479 - y) * 640 + x];
}

static void util_room(struct param_list *params)
{
	char name[64];
	snprintf(name, sizeof(name), "%s", name_param(params, 1, 99));
	char *dot = strrchr(name, '.');
	if (dot)
		strcpy(dot, ".dat");
	struct archive_data *dat = asset_data_load(name);
	struct archive_data *itm = asset_data_load(name_param(params, 2, 99));
	unsigned k = param_or(params, 3, 0);
	if (!dat || dat->size < 640 * 480) {
		WARNING("hanahebi: room areas \"%s\" not found", name);
		if (dat)
			archive_data_release(dat);
		if (itm)
			archive_data_release(itm);
		mem_set_var16(18, 100);
		return;
	}
	int hover = -1, last = -2, result = -1;
	input_wait_until_up(INPUT_ACTIVATE);
	input_wait_until_up(INPUT_CANCEL);
	while (result < 0) {
		unsigned cx, cy;
		cursor_get_pos(&cx, &cy);
		hover = room_hit(dat->data, cx, cy);
		if (hover != last) {
			room_draw(dat->data, hover);
			last = hover;
		}
		if (input_down(INPUT_CANCEL)) {
			input_wait_until_up(INPUT_CANCEL);
			result = 100;
		} else if (input_down(INPUT_ACTIVATE)) {
			cursor_get_pos(&cx, &cy);
			int id = room_hit(dat->data, cx, cy);
			input_wait_until_up(INPUT_ACTIVATE);
			if (id != 0 && id != 0xff)
				result = id;
		}
		vm_peek();
		vm_delay(16);
	}
	gfx_overlay_disable(2);
	gfx_screen_dirty();
	mem_set_var16(18, result);
	mem_set_var32(18, 0);
	if (result != 100 && result != 20 && itm) {
		int row = (int)memory_raw[VAR4_OFF + 785] - 4;
		size_t off = ((size_t)row * 13 + result) * 3 + k;
		if (row >= 0 && result < 13 && k < 3 && off < itm->size && itm->data[off] != 0xff) {
			mem_set_var16(8, itm->data[off]);
			mem_set_var32(18, 1);
		} else {
			mem_set_var16(8, 0xff);
		}
	}
	archive_data_release(dat);
	if (itm)
		archive_data_release(itm);
}

/*
 * Util 20000: free training (simplified screens; HH2D.exe draws a large
 * settings screen from om_free_*.gcc).
 *   (20000, 0, 0): character -> var32[9] = 0..4 (6 = back)
 *   (20000, 1, c): settings -> heap bytes 0 level (0..2 = 1st..3rd),
 *                  1 tool (0..9), 2 experience (0..2), 3 (0),
 *                  4 mini game automatic (0/1, the script copies it to
 *                  var16[12]); var16[18] = 1 start, 0 back to the character list
 * Choices are limited to scenes that exist (<chr>_<tool><level>01.mes).
 */
static const char *ft_chr[5] = { "siz", "kei", "kyo", "mit", "cha" };
static const char *ft_chr_ko[5] = { "시즈코", "케이코", "쿄코", "미츠코", "체코" };
static const char *ft_tool[10] = { "vib", "zuiki", "paizuri", "fella", "anal",
	"nyou", "kanchou", "muchi", "take", "rou" };
static const char *ft_tool_ko[10] = { "바이브", "토란 줄기 감기", "파이즈리", "펠라치오",
	"애널 드릴", "이뇨제", "관장", "승마 채찍", "청죽", "촛농" };
static const char *ft_level[3] = { "1st", "2nd", "3rd" };
static int ft_sel_tool = -1, ft_sel_level = -1, ft_exp = 0, ft_auto = 0;

static bool ft_scene_exists(int c, int tool, int level)
{
	char name[64];
	if (c == 4)
		snprintf(name, sizeof(name), "%s_%s01.mes", ft_chr[c], ft_tool[tool]);
	else
		snprintf(name, sizeof(name), "%s_%s%s01.mes", ft_chr[c], ft_tool[tool], ft_level[level]);
	struct archive_data *d = asset_mes_load(name);
	if (!d)
		return false;
	archive_data_release(d);
	return true;
}

static bool ft_tool_exists(int c, int tool)
{
	for (int l = 0; l < 3; l++) {
		if (ft_scene_exists(c, tool, l))
			return true;
	}
	return false;
}

static void util_free_training(struct param_list *params)
{
	if (param_or(params, 1, 0) == 0) {
		const char *items[6];
		for (int i = 0; i < 5; i++)
			items[i] = ft_chr_ko[i];
		items[5] = "돌아가기";
		int r = choice_run(items, 6);
		mem_set_var32(9, r < 0 || r == 5 ? 6 : r);
		ft_sel_tool = ft_sel_level = -1;
		return;
	}
	int c = min(param_or(params, 2, 0), 4u);
	while (true) {
		// keep the selection valid
		if (ft_sel_tool < 0 || !ft_tool_exists(c, ft_sel_tool)) {
			ft_sel_tool = -1;
			for (int t = 0; t < 10 && ft_sel_tool < 0; t++) {
				if (ft_tool_exists(c, t))
					ft_sel_tool = t;
			}
		}
		if (ft_sel_tool < 0) {
			mem_set_var16(18, 0);
			return;
		}
		if (c != 4 && (ft_sel_level < 0 || !ft_scene_exists(c, ft_sel_tool, ft_sel_level))) {
			ft_sel_level = -1;
			for (int l = 0; l < 3 && ft_sel_level < 0; l++) {
				if (ft_scene_exists(c, ft_sel_tool, l))
					ft_sel_level = l;
			}
		}
		static const char *exp_ko[3] = { "처음", "1회 경험", "여러 번 경험" };
		char l_tool[64], l_level[64], l_exp[64], l_mini[64];
		snprintf(l_tool, sizeof(l_tool), "%s — 도구: %s", ft_chr_ko[c], ft_tool_ko[ft_sel_tool]);
		snprintf(l_level, sizeof(l_level), c == 4 ? "단계: (없음)" : "단계: %d단계", ft_sel_level + 1);
		snprintf(l_exp, sizeof(l_exp), "조교 경험: %s", exp_ko[ft_exp]);
		snprintf(l_mini, sizeof(l_mini), ft_auto ? "미니게임: 자동" : "미니게임: 직접 하기");
		const char *items[7] = { l_tool, l_level, l_exp, l_mini, "조교 시작", "인물 바꾸기",
			"미니게임 조작 설명" };
		int r = choice_run(items, 7);
		if (r == 6) {
			minigame_help();
			continue;
		}
		if (r < 0 || r == 5) {
			mem_set_var16(18, 0);
			return;
		}
		if (r == 0) {
			const char *tools[11];
			int ids[11], n = 0;
			for (int t = 0; t < 10; t++) {
				if (ft_tool_exists(c, t)) {
					ids[n] = t;
					tools[n++] = ft_tool_ko[t];
				}
			}
			tools[n] = "돌아가기";
			int t = choice_run(tools, n + 1);
			if (t >= 0 && t < n)
				ft_sel_tool = ids[t];
		} else if (r == 1 && c != 4) {
			const char *levels[4];
			int ids[4], n = 0;
			static const char *level_ko[3] = { "1단계", "2단계", "3단계" };
			for (int l = 0; l < 3; l++) {
				if (ft_scene_exists(c, ft_sel_tool, l)) {
					ids[n] = l;
					levels[n++] = level_ko[l];
				}
			}
			levels[n] = "돌아가기";
			int l = choice_run(levels, n + 1);
			if (l >= 0 && l < n)
				ft_sel_level = ids[l];
		} else if (r == 2) {
			ft_exp = (ft_exp + 1) % 3;
		} else if (r == 3) {
			ft_auto = !ft_auto;
		} else if (r == 4) {
			uint8_t *heap = memory_raw + mem_get_sysvar16(0);
			heap[0] = c == 4 ? 0 : ft_sel_level;
			heap[1] = ft_sel_tool;
			heap[2] = ft_exp;
			// CHOUKYOUMODE.MES: var16[12] (mini game automatic) = byte 4
			heap[3] = 0;
			heap[4] = ft_auto;
			mem_set_var16(18, 1);
			return;
		}
	}
}

static void util_save_screen(unsigned mode)
{
	if (mode >= 2)
		return;
	bool save_mode = mode == 0;
	thumb_capture();
	struct slot_info info[SLOTS_PER_PAGE];
	bool reload = true;
	int hover = -1, last = -2, action = 2, slot = 0;
	input_wait_until_up(INPUT_ACTIVATE);
	input_wait_until_up(INPUT_CANCEL);
	while (true) {
		if (reload) {
			for (int i = 0; i < SLOTS_PER_PAGE; i++)
				slot_info_get(save_page * SLOTS_PER_PAGE + i + 1, &info[i]);
			reload = false;
			last = -2;
		}
		unsigned cx, cy;
		cursor_get_pos(&cx, &cy);
		hover = slot_hit(cx, cy);
		if (hover != last) {
			save_screen_draw(save_mode, info, hover);
			last = hover;
		}
		if (input_down(INPUT_CANCEL)) {
			input_wait_until_up(INPUT_CANCEL);
			break;
		}
		if (input_down(INPUT_ACTIVATE)) {
			cursor_get_pos(&cx, &cy);
			hover = slot_hit(cx, cy);
		}
		if (!input_down(INPUT_ACTIVATE) || hover < 0) {
			vm_peek();
			vm_delay(16);
			continue;
		}
		input_wait_until_up(INPUT_ACTIVATE);
		if (hover == SL_CLOSE)
			break;
		if (hover == SL_TAB_SAVE && !strcasecmp(mem_mes_name(), "MAIN.MES"))
			continue; // nothing to save on the title screen
		if (hover == SL_TAB_SAVE || hover == SL_TAB_LOAD) {
			save_mode = hover == SL_TAB_SAVE;
			last = -2;
			continue;
		}
		if (hover >= SL_PAGE0) {
			save_page = hover - SL_PAGE0;
			reload = true;
			continue;
		}
		int no = save_page * SLOTS_PER_PAGE + hover + 1;
		if (!save_mode && !info[hover].used)
			continue;
		bool ok = save_mode
			? (!info[hover].used || confirm("이 칸에 덮어쓸까요?"))
			: confirm("이 데이터를 불러올까요?");
		last = -2;
		if (!ok)
			continue;
		action = save_mode ? 0 : 1;
		slot = no;
		break;
	}
	for (int i = 0; i < SLOTS_PER_PAGE; i++) {
		if (info[i].thumb)
			SDL_FreeSurface(info[i].thumb);
	}
	if (action == 0) {
		save_list_set(slot);
		FILE *f = file_open_utf8(save_path("CG%03u.dat", slot), "wb");
		if (f) {
			fwrite(thumb_now, sizeof(thumb_now), 1, f);
			fclose(f);
		}
	}
	gfx_overlay_disable(2);
	gfx_screen_dirty();
	mem_set_var16(18, action);
	mem_set_var16(13, slot);
}

static void hanahebi_mem_restore(void)
{
	mem_set_sysvar16_ptr(SYSVAR16_OFF);
	mem_set_sysvar32(mes_sysvar32_memory, offsetof(struct memory, mem16));
	// sysvar32[8] is the current save point (statement 0x17), not file_data
	mem_set_sysvar32(mes_sysvar32_menu_entry_addresses,
		offsetof(struct memory, menu_entry_addresses));
	mem_set_sysvar32(mes_sysvar32_menu_entry_numbers,
		offsetof(struct memory, menu_entry_numbers));
	/*
	 * Work areas the original engine allocates for itself. They were left
	 * at 0, so [8](0, "x.ax", data_offset) loaded over the running script
	 * (FAS069 stopped: the .ax file overwrote its code) and [24](6, ...,
	 * cg_offset) wrote a name over the MES name at the start of memory.
	 *   data_offset, mpx_offset: offsets in file_data (files loaded there)
	 *   cg_offset: an address in memory (a 32-byte name buffer)
	 * The scripts are at most ~180 KB, loaded at file_data + 0.
	 */
	mem_set_sysvar32(mes_sysvar32_data_offset, 0x300000);
	mem_set_sysvar32(mes_sysvar32_mpx_offset, 0x380000);
	mem_set_sysvar32(mes_sysvar32_cg_offset, offsetof(struct memory, file_data) + 0x400000);
	mem_set_sysvar16(0, HEAP_OFF);
}

static void hanahebi_mem_init(void)
{
	memory_ptr.mes_name = memory_raw;
	memory_ptr.var4 = memory_raw + VAR4_OFF;
	memory_ptr.system_var16_ptr = memory_raw + SV16_PTR_OFF;
	memory_ptr.var16 = memory_raw + VAR16_OFF;
	memory_ptr.system_var16 = memory_raw + SYSVAR16_OFF;
	memory_ptr.var32 = memory_raw + VAR32_OFF;
	memory_ptr.system_var32 = memory_raw + SYSVAR32_OFF;
	vm_args = (uint32_t*)(memory_raw + ARGS_OFF);

	mem_set_sysvar16(mes_sysvar16_text_start_x, 0);
	mem_set_sysvar16(mes_sysvar16_text_start_y, 0);
	mem_set_sysvar16(mes_sysvar16_text_end_x, 640);
	mem_set_sysvar16(mes_sysvar16_text_end_y, 480);
	mem_set_sysvar32(mes_sysvar32_cg_offset, 0x20000);
	hanahebi_mem_restore();

	// HH2D.exe (2D version) initialization (0x40e600):
	//   var4[4013] = 1 (2D mode), sysvar16[23] = 15 (back buffer surface),
	//   flags |= 0x402 | 0x2000 (0x2000 unless [DispEffect] Play == 3)
	mem_set_var4(4013, 1);
	mem_set_sysvar16(23, BACK_SURFACE);
	// debugging: HH_DEBUG_SET="1662:1,785:5" sets var4 values at start
	const char *set = getenv("HH_DEBUG_SET");
	while (set && *set) {
		unsigned i, v;
		if (sscanf(set, "%u:%u", &i, &v) == 2 && i < VAR4_SIZE)
			memory_raw[VAR4_OFF + i] = v;
		set = strchr(set, ',');
		if (set)
			set++;
	}
	// debugging: HH_DEBUG_POKE16="0x2180:100,..." sets u16 memory values at start
	const char *p16 = getenv("HH_DEBUG_POKE16");
	while (p16 && *p16) {
		char *end;
		unsigned long a = strtoul(p16, &end, 0);
		if (*end == ':' && a + 1 < sizeof(struct memory)) {
			unsigned long v = strtoul(end + 1, NULL, 0);
			memory_raw[a] = v & 0xff;
			memory_raw[a + 1] = v >> 8;
		}
		p16 = strchr(p16, ',');
		if (p16)
			p16++;
	}
	uint16_t flags = mem_get_sysvar16(mes_sysvar16_flags) | 0x402 | 0x2000;
	const char *play = config_ini_get("DispEffect", "Play");
	if (play && atoi(play) == 3)
		flags &= ~0x2000;
	mem_set_sysvar16(mes_sysvar16_flags, flags);
}

static void hanahebi_init(void)
{
	// sound effects are in their own archive (se.arc)
	asset_effect_is_bgm = false;
	// text is drawn on a black (transparent) background and shown over a
	// dark box, so antialiased edges look fine
	text_antialias = true;
	// our settings screen (Util 10000) keeps its values here
	hh_config_load();
}

struct game game_hanahebi = {
	.id = GAME_HANAHEBI,
	// 0 = screen, 15 = back buffer, 16 = previous screen (HH2D.exe);
	// 17, 18 = our own work surfaces
	.surface_sizes = {
		[0 ... 18] = { 640, 480 },
		[19] = { 0, 0 },
	},

	.bpp = 24,
	.var4_size = VAR4_SIZE,
	.mem16_size = MEM16_SIZE,
	.mem_init = hanahebi_mem_init,
	.mem_restore = hanahebi_mem_restore,
	.init = hanahebi_init,
	.draw_text_zen = hanahebi_draw_text,
	.draw_text_han = hanahebi_draw_text,
	.vm = VM_AI5,
	.expr_op = {
		DEFAULT_EXPR_OP,
		[0xf3] = vm_expr_cflag,
		[0xf5] = vm_expr_eflag,
		[0xf6] = vm_expr_arg_const,
		[0xf7] = vm_expr_arg_expr,
		[0xf8] = vm_expr_var32,
		[0xf9] = vm_expr_ptr32_get32,
	},
	.stmt_op = {
		[0x01] = vm_stmt_txt_no_log,
		[0x02] = vm_stmt_str_no_log,
		[0x03] = vm_stmt_set_flag_const16,
		[0x04] = vm_stmt_set_var16_const8,
		[0x05] = vm_stmt_set_flag_expr,
		[0x06] = vm_stmt_ptr16_set8,
		[0x07] = vm_stmt_ptr16_set16,
		[0x08] = vm_stmt_ptr32_set32,
		[0x09] = vm_stmt_set_arg_const,
		[0x0a] = vm_stmt_set_arg_expr,
		[0x0b] = vm_stmt_jz,
		[0x0c] = vm_stmt_jmp,
		[0x0d] = vm_stmt_sys,
		[0x0e] = vm_stmt_mesjmp,
		[0x0f] = vm_stmt_mescall,
		[0x10] = hanahebi_defmenu,
		[0x11] = vm_stmt_call,
		[0x12] = hanahebi_stmt_util,
		[0x13] = vm_stmt_line,
		[0x14] = vm_stmt_defproc,
		[0x15] = hanahebi_menuexec,
		[0x16] = vm_stmt_set_var32_const8,
		[0x17] = hh_stmt_save_point,
		[0x18] = hh_stmt_jump_save_point,
		[0x19] = vm_stmt_nop,
		[0x1a] = vm_stmt_nop,
		[0x1b] = vm_stmt_skip_params,
		[0x1c] = vm_stmt_defsub,
		[0x1d] = vm_stmt_callsub,
		[0x1f] = vm_stmt_skip_dword,
	},
	.sys = {
		[0]  = hanahebi_set_font_size,
		[2]  = hanahebi_cursor,
		[3]  = hanahebi_ax,
		[4]  = hanahebi_savedata,
		[5]  = hanahebi_bgm,
		[6]  = hanahebi_se,
		[7]  = hanahebi_voice,
		[8]  = hanahebi_load,
		[9]  = hanahebi_load_image,
		[10] = hanahebi_present,
		[11] = hanahebi_graphics,
		[12] = hanahebi_wait,
		[13] = hanahebi_set_colors,
		[14] = hanahebi_draw_string,
		[16] = hanahebi_menu_get_no,
		[18] = hanahebi_check_input,
		[19] = hanahebi_backlog,
		[20] = hanahebi_strlen,
		[23] = hanahebi_movie,
		[24] = hanahebi_screen_records,
		[26] = hanahebi_read_flags,
		[27] = hanahebi_settings,
		[28] = hanahebi_sys28,
		[29] = hanahebi_get_time,
	},
	.util = {
		[0 ... GAME_MAX_UTIL-1] = hanahebi_util,
	},
	.flags = {
		// not a real flag in this game (0x10 is used by scripts for something else)
		[FLAG_RETURN] = 0x8000,
		[FLAG_MENU_RETURN] = 0x0004,
		[FLAG_WAIT_KEYUP] = FLAG_ALWAYS_ON,
	},
};

#include "hanahebi_minigame.h"
