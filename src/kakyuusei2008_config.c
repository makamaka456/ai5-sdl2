/* Copyright (C) 2026 ai5-sdl2 contributors
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <SDL.h>

#include "nulib.h"
#include "ai5/cg.h"
#include "asset.h"

#include "cursor.h"
#include "game.h"
#include "gfx.h"
#include "gfx_private.h"
#include "ai5.h"
#include "ini.h"
#include "input.h"
#include "memory.h"
#include "vm.h"
#include "vm_private.h"

/*
 * Kakyuusei (2008): the settings screen, class CConfig of AI5WIN.exe (vtable
 * 0x47b8b0: init 0x41d830, mouse 0x41d9a0, click 0x41da70, cancel 0x41dd50;
 * the pieces are drawn by 0x41f920 / 0x420490 ... 0x420920).
 * The picture is vol.mmo (348x744 with alpha): the panel (0,0,348,336) with
 * the labels and a sheet of pieces below it. The panel is shown at (146,32).
 * Click areas = the resource AREA 109 of the EXE (screen coordinates).
 * Pieces (44x24 on/off buttons; four looks: 0 normal, 1 under the cursor,
 * 2 selected, 3 disabled):
 *   on / off     sheet (look*44, 336) / (look*44, 360) at panel (100, y) / (152, y)
 *                rows BGM / SE / VOICE y = 12 + 40 row, auto y = 172, skip
 *                (184 / 236, 212)
 *   volume bar   gradient (176,356,112,20) or, off, the dark tube (176,336)
 *                at (212, y + 6); the knob (288 + 20 look, 336, 20, 20) at
 *                x = 214 + 8.8 volume
 *   effect speed (look*56, 384 + 24 i, 56, 24) at (140 + 64 i, 252)
 *   voice (TINA) (108 b, 616 + 32 look, 108, 32) at (108 + 112 b, 128)
 *   buttons      (8 + 112 b, 456 + 40 look, 108, 40) at the same place
 * AI5WIN.INI keys: [Music] IsMusic Volume, [Effect] IsEffect Volume, [Voice]
 * IsVoice Volume TINA, [Msg] IsOneMes IsAutoMes AutoMesSpeed, [DispEffect]
 * IsPlay (0 Normal, 1 Fast, 2 Skip). OK writes them, cancel (or the right
 * button) puts the old values back.
 */

void nonomura_options_commit(void);
void nonomura_ms_end(void);

#define OVL 2
#define PX 146
#define PY 32

struct area { uint16_t id, x1, y1, x2, y2; };
static const struct area areas[] = {
	{ 0x000, 298, 44, 342, 64 }, { 0x001, 246, 44, 290, 68 }, { 0x002, 358, 50, 470, 70 },
	{ 0x100, 298, 84, 342, 108 }, { 0x101, 246, 84, 290, 108 }, { 0x102, 358, 90, 470, 110 },
	{ 0x200, 298, 124, 342, 148 }, { 0x201, 246, 124, 290, 148 }, { 0x202, 358, 130, 469, 150 },
	{ 0x300, 382, 244, 426, 268 }, { 0x301, 330, 244, 374, 268 },
	{ 0x400, 286, 284, 342, 308 }, { 0x401, 350, 284, 406, 308 }, { 0x402, 414, 284, 470, 308 },
	{ 0x500, 154, 320, 262, 360 }, { 0x501, 266, 320, 374, 360 }, { 0x502, 378, 320, 486, 360 },
	{ 0x601, 246, 204, 290, 228 }, { 0x600, 299, 204, 342, 228 }, { 0x602, 358, 210, 470, 230 },
	{ 0x700, 256, 162, 364, 190 }, { 0x701, 368, 162, 474, 190 },
};

struct opt { const char *section, *key; int def; };
// the order of the fields of struct cfg
static const struct opt opts[] = {
	{ "Music", "IsMusic", 1 }, { "Effect", "IsEffect", 1 }, { "Voice", "IsVoice", 1 },
	{ "Music", "Volume", 10 }, { "Effect", "Volume", 10 }, { "Voice", "Volume", 10 },
	{ "Msg", "IsOneMes", 0 }, { "Msg", "IsAutoMes", 0 }, { "Msg", "AutoMesSpeed", 5 },
	{ "DispEffect", "IsPlay", 0 }, { "Voice", "TINA", 1 },
};
#define NR_OPTS ((int)(sizeof(opts) / sizeof(opts[0])))
enum { ON_BGM, ON_SE, ON_VOICE, VOL_BGM, VOL_SE, VOL_VOICE, SKIP, AUTO, AUTO_SPEED, PLAY, TINA };

static int cfg[NR_OPTS];
static SDL_Surface *vol;

static int ini_val(int i)
{
	const char *v = config_ini_get(opts[i].section, opts[i].key);
	return v ? atoi(v) : opts[i].def;
}

static void ini_put(void)
{
	static int last[NR_OPTS];
	static bool have_last;
	if (have_last && !memcmp(last, cfg, sizeof(cfg)))
		return;
	memcpy(last, cfg, sizeof(cfg));
	have_last = true;
	for (int i = 0; i < NR_OPTS; i++) {
		char buf[16];
		snprintf(buf, sizeof(buf), "%d", cfg[i]);
		config_ini_set(opts[i].section, opts[i].key, buf);
	}
	nonomura_options_commit();
}

static SDL_Surface *load_cg(const char *name)
{
	struct cg *cg = asset_cg_load(name);
	if (!cg)
		return NULL;
	SDL_Surface *tmp = SDL_CreateRGBSurfaceWithFormatFrom(cg->pixels, cg->metrics.w,
			cg->metrics.h, 32, cg->metrics.w * 4, SDL_PIXELFORMAT_RGBA32);
	SDL_Surface *s = SDL_ConvertSurfaceFormat(tmp, SDL_PIXELFORMAT_RGBA32, 0);
	SDL_FreeSurface(tmp);
	cg_free(cg);
	return s;
}

static void put(SDL_Surface *ov, int sx, int sy, int w, int h, int dx, int dy)
{
	SDL_Rect sr = { sx, sy, w, h }, dr = { PX + dx, PY + dy, w, h };
	SDL_SetSurfaceBlendMode(vol, SDL_BLENDMODE_BLEND);
	SDL_BlitSurface(vol, &sr, ov, &dr);
}

static int area_at(unsigned x, unsigned y)
{
	for (unsigned i = 0; i < sizeof(areas) / sizeof(areas[0]); i++) {
		const struct area *a = &areas[i];
		if ((int)x >= a->x1 && (int)x <= a->x2 && (int)y >= a->y1 && (int)y <= a->y2)
			return a->id;
	}
	return -1;
}

static int look(bool selected, bool hover, bool enabled)
{
	return !enabled ? 3 : selected ? 2 : hover ? 1 : 0;
}

// an on / off pair: state = 1 is the "on" button at x_on, 0 the "off" at x_off
static void draw_onoff(SDL_Surface *ov, int on, int x_on, int x_off, int y, int hover_state)
{
	put(ov, look(on == 1, hover_state == 1, true) * 44, 336, 44, 24, x_on, y);
	put(ov, look(on == 0, hover_state == 0, true) * 44, 360, 44, 24, x_off, y);
}

static void draw_volume(SDL_Surface *ov, int y, int value, bool enabled, bool hover)
{
	if (!enabled) {
		put(ov, 176, 336, 112, 20, 212, y);
		return;
	}
	put(ov, 176, 356, 112, 20, 212, y);
	put(ov, 288 + (hover ? 20 : 0), 336, 20, 20, 214 + (int)(value * 8.8 + 0.5), y);
}

static void draw_all(int hover, int pressed)
{
	SDL_Surface *ov = gfx_get_overlay(OVL);
	SDL_FillRect(ov, NULL, SDL_MapRGBA(ov->format, 0, 0, 0, 0));
	put(ov, 0, 0, 348, 336, 0, 0);
	int row_on[3] = { ON_BGM, ON_SE, ON_VOICE }, row_vol[3] = { VOL_BGM, VOL_SE, VOL_VOICE };
	for (int r = 0; r < 3; r++) {
		int y = 12 + 40 * r;
		int hs = (hover >> 8) == r && (hover & 0xff) < 2 ? (hover & 0xff) : -1;
		draw_onoff(ov, cfg[row_on[r]], 100, 152, y, hs);
		draw_volume(ov, y + 6, cfg[row_vol[r]], cfg[row_on[r]] == 1,
				hover == (r << 8 | 2) || pressed == (r << 8 | 2));
	}
	// voice version
	for (int b = 0; b < 2; b++) {
		int lk = look(cfg[TINA] == b, hover == (0x700 | b), true);
		put(ov, 108 * b, 616 + 32 * lk, 108, 32, 108 + 112 * b, 128);
	}
	// auto advance
	draw_onoff(ov, cfg[AUTO], 100, 152, 172, (hover >> 8) == 6 && (hover & 0xff) < 2 ? (hover & 0xff) : -1);
	draw_volume(ov, 178, cfg[AUTO_SPEED], cfg[AUTO] == 1, hover == 0x602 || pressed == 0x602);
	// read text skip
	draw_onoff(ov, cfg[SKIP], 184, 236, 212, (hover >> 8) == 3 && (hover & 0xff) < 2 ? (hover & 0xff) : -1);
	// screen effect speed
	for (int i = 0; i < 3; i++) {
		int lk = look(cfg[PLAY] == i, hover == (0x400 | i), true);
		put(ov, lk * 56, 384 + 24 * i, 56, 24, 140 + 64 * i, 252);
	}
	// buttons
	for (int b = 0; b < 3; b++) {
		int lk = pressed == (0x500 | b) ? 2 : hover == (0x500 | b) ? 1 : 0;
		put(ov, 8 + 112 * b, 456 + 40 * lk, 108, 40, 8 + 112 * b, 288);
	}
	gfx_overlay_enable(OVL);
	gfx_screen_dirty();
}

static void set_slider(int id, unsigned x)
{
	int v = (int)((x - 370) / 8.8 + (x >= 370 ? 0.5 : -0.5));
	v = v < 0 ? 0 : v > 10 ? 10 : v;
	switch (id >> 8) {
	case 0: cfg[VOL_BGM] = v; break;
	case 1: cfg[VOL_SE] = v; break;
	case 2: cfg[VOL_VOICE] = v; break;
	case 6: cfg[AUTO_SPEED] = v; break;
	}
}

// returns true to close
static bool click(int id, unsigned x)
{
	int row = id >> 8, sub = id & 0xff;
	switch (row) {
	case 0: case 1: case 2:
		if (sub < 2)
			cfg[ON_BGM + row] = sub;
		else
			set_slider(id, x);
		break;
	case 3: cfg[SKIP] = sub; break;
	case 4: cfg[PLAY] = sub; break;
	case 6:
		if (sub < 2)
			cfg[AUTO] = sub;
		else
			set_slider(id, x);
		break;
	case 7: cfg[TINA] = sub; break;
	case 5:
		if (sub == 0) {
			for (int i = 0; i < NR_OPTS; i++)
				cfg[i] = opts[i].def;
		}
		return sub != 0;
	}
	return false;
}

void k8_config_screen(void)
{
	if (!vol)
		vol = load_cg("vol.mmo");
	if (!vol) {
		WARNING("kakyuusei2008: vol.mmo not found");
		return;
	}
	int old[NR_OPTS];
	for (int i = 0; i < NR_OPTS; i++)
		old[i] = cfg[i] = ini_val(i);

	input_wait_until_up(INPUT_ACTIVATE);
	input_wait_until_up(INPUT_CANCEL);
	int shown_hover = -2, shown_pressed = -2, pressed = -1;
	bool ok = false, done = false;
	while (!done) {
		unsigned cx, cy;
		cursor_get_pos(&cx, &cy);
		int hover = area_at(cx, cy);
		if (input_down(INPUT_ACTIVATE)) {
			if (pressed < 0 && hover >= 0) {
				pressed = hover;
				if ((hover >> 8) != 5 && click(hover, cx))
					done = true;
				ini_put();
			} else if (pressed >= 0 && (pressed & 0xff) == 2) {
				set_slider(pressed, cx);
				ini_put();
			}
		} else if (pressed >= 0) {
			int p = pressed;
			pressed = -1;
			if ((p >> 8) == 5 && hover == p) {
				if (click(p, cx)) {
					ok = (p & 0xff) == 1;
					done = true;
				}
				ini_put();
			}
		}
		if (input_down(INPUT_CANCEL)) {
			input_wait_until_up(INPUT_CANCEL);
			done = true;
			ok = false;
		}
		if (hover != shown_hover || pressed != shown_pressed) {
			draw_all(hover, pressed);
			shown_hover = hover;
			shown_pressed = pressed;
		} else if (pressed >= 0) {
			draw_all(hover, pressed);
		}
		vm_peek();
		vm_delay(16);
	}
	input_wait_until_up(INPUT_ACTIVATE);
	if (!ok)
		memcpy(cfg, old, sizeof(cfg));
	ini_put();
	// [DispEffect] IsPlay 2 turns the screen effects off
	uint16_t flags = mem_get_sysvar16(mes_sysvar16_flags) | 0x2000;
	if (cfg[PLAY] == 2)
		flags &= ~0x2000;
	mem_set_sysvar16(mes_sysvar16_flags, flags);
	gfx_overlay_disable(OVL);
	gfx_screen_dirty();
	nonomura_ms_end();
}
