/* Copyright (C) 2026 ai5-sdl2 contributors
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL.h>

#include "nulib.h"
#include "nulib/little_endian.h"
#include "ai5/cg.h"
#include "ai5/mes.h"

#include "audio.h"
#include "ai5.h"
#include "asset.h"
#include "game.h"
#include "gfx.h"
#include "gfx_private.h"
#include "ini.h"
#include "input.h"
#include "cursor.h"
#include "encoding.h"
#include "memory.h"
#include "menu.h"
#include "vm.h"
#include "vm_private.h"

/*
 * Kakyuusei (2008): the message window, Util(1, n) (AI5WIN.exe 0x414ca0).
 *
 * The EXE draws it with sprites over the 640x400 picture (class CMesWnd,
 * constructor 0x433d10, setup 0x4340d0):
 *   window B   (16,280) 608x104 = frame.mmo (0,104); its text is surface 7
 *              (34,316)-(578,376) (LIBLARY sub 20)
 *   window A   CSpriteFaceMes (16,16) 608x104 = frame.mmo (0,0), face picture
 *              at (24,24) (Util(1,12,"kaoNN.mmo")), text = surface 7
 *              (124,28)-(588,88); shown with window B, but only while
 *              var4[2809] != 0 (0x437120)
 *   date box   CSpriteDays (16,16) 120x128, time / money box CSpriteTimeMoney
 *              (504,16); Util(1,5,1) moves both to y = 136 (0x434760). The
 *              base is parts.mmo (520,272), the contents are pieces of
 *              parts.mmo (0x4361a0 date, 0x4367b0 time, 0x436be0 money).
 * The frame pictures are drawn with their alpha plane, the text with the
 * alpha that the text drawing keeps for surface 7.
 *
 * Util(1, n): 0 refresh the boxes, 1 show everything, 2 show / hide the
 * window, 3 / 4 show / hide the date / time-money box, 5 box position,
 * 10 / 11 refresh the boxes, 12 face picture, 20-23 wait at the end of a
 * message (0x4342d0; result in var16[18]), 30 / 31 open / close the item
 * window (see item_select below).
 */

#define OVERLAY 1
#define CH_ROW 22
#define CH_W 440
#define TEXT_SURFACE 7

void nonomura_alpha_clear(unsigned i, int x, int y, int w, int h);
// helpers exported by nonomura.c
void nonomura_backlog_view(void);
void nonomura_settings_screen(void);
void k8_config_screen(void);
void nonomura_options_commit(void);
bool k8_voice_play_pending(void);
void k8_voice_replay(unsigned i);
unsigned nonomura_backlog_last_chars(void);
unsigned nonomura_backlog_count(void);
char *nonomura_backlog_entry_utf8(unsigned i);
void nonomura_goto_title(char *mes);
void nonomura_ms_begin(bool dim);
void nonomura_ms_rect(int x, int y, int w, int h, int r, int g, int b);
void nonomura_ms_text(int x, int y, const char *utf8);
unsigned nonomura_ms_width(const char *utf8);
void nonomura_ms_flush(void);
void nonomura_ms_end(void);

void nonomura_overlay_blend(SDL_Surface *ov, unsigned src, int sx, int sy, int w, int h,
		int dx, int dy);

static struct {
	bool init;
	SDL_Surface *frame, *parts, *face;
	bool window, days, tm, low;
	bool hidden; // right click: hidden until the next click
	bool dirty;
	uint16_t last_date, last_time, last_money, last_wd;
} mw;

static void item_draw(SDL_Surface *ov);
static bool item_is_active(void);
static void sel_draw_tabs(SDL_Surface *ov);
static void sel_draw_highlight(SDL_Surface *ov);
static bool sel_is_active(void);

static SDL_Surface *cg_surface(const char *name)
{
	struct cg *cg = asset_cg_load(name);
	if (!cg) {
		WARNING("kakyuusei2008: \"%s\" not found", name);
		return NULL;
	}
	SDL_Surface *tmp = SDL_CreateRGBSurfaceWithFormatFrom(cg->pixels, cg->metrics.w,
			cg->metrics.h, 32, cg->metrics.w * 4, SDL_PIXELFORMAT_RGBA32);
	SDL_Surface *s = SDL_ConvertSurfaceFormat(tmp, SDL_PIXELFORMAT_RGBA32, 0);
	SDL_FreeSurface(tmp);
	cg_free(cg);
	return s;
}

static void mw_init(void)
{
	if (mw.init)
		return;
	mw.init = true;
	mw.frame = cg_surface("frame.mmo");
	mw.parts = cg_surface("parts.mmo");
}

// copy a piece of a sheet (color and alpha) into a box surface
static void piece(SDL_Surface *dst, SDL_Surface *src, int sx, int sy, int w, int h, int dx, int dy)
{
	if (!src)
		return;
	SDL_Rect sr = { sx, sy, w, h }, dr = { dx, dy, w, h };
	SDL_SetSurfaceBlendMode(src, SDL_BLENDMODE_NONE);
	SDL_BlitSurface(src, &sr, dst, &dr);
}

static SDL_Surface *box_new(void)
{
	SDL_Surface *b = SDL_CreateRGBSurfaceWithFormat(0, 120, 128, 32, SDL_PIXELFORMAT_RGBA32);
	piece(b, mw.parts, 0x208, 0x110, 120, 128, 0, 0);
	return b;
}

// AI5WIN.exe 0x4361a0: var16[7] = month*100+day (months 13-15 = next year),
// var16[4] = weekday, holidays in the heap table (0x24a0 + 32*month + day) == 3
static SDL_Surface *draw_days(void)
{
	SDL_Surface *b = box_new();
	unsigned md = mem_get_var16(7);
	if (md > 0x513)
		md -= 0x4b0;
	unsigned m = (md / 100) - 1, d = (md % 100) - 1;
	if (md < 101)
		return b;
	piece(b, mw.parts, (m / 10) * 0x48, (m % 10) * 0x28, 0x48, 0x28, 0x18, 0);
	piece(b, mw.parts, 0xd0 + (d >> 3) * 0x48, (d & 7) * 0x30, 0x48, 0x30, 0x18, 0x28);
	unsigned wd = mem_get_var16(4) & 0xff;
	bool holiday = m < 12 && d < 32 && memory_raw[0x24a0 + m * 0x20 + d] == 3;
	if (wd == 0) {
		piece(b, mw.parts, 0x48, 0x168, 0x58, 0x28, 0x10, 0x58);
	} else if (holiday) {
		piece(b, mw.parts, 0x48, wd * 0x28 + 0x28, 0x20, 0x28, 0x10, 0x58);
		piece(b, mw.parts, 0x68, 0x168, 0x38, 0x28, 0x30, 0x58);
	} else if (wd < 6) {
		piece(b, mw.parts, 0x68, wd * 0x28 + 0x28, 0x20, 0x28, 0x10, 0x58);
		piece(b, mw.parts, 0x68, 0x118, 0x38, 0x28, 0x30, 0x58);
	} else {
		piece(b, mw.parts, 0x48, 0x140, 0x58, 0x28, 0x10, 0x58);
	}
	return b;
}

// AI5WIN.exe 0x4367b0 (time, var16[19] = hour*100+minute) and 0x436be0
// (money, var16[12] in units of 100 yen, at most 9999)
static SDL_Surface *draw_time_money(void)
{
	SDL_Surface *b = box_new();
	unsigned hm = mem_get_var16(19), hour = (hm / 100) & 0xff, min = hm % 100;
	piece(b, mw.parts, 0x90, hour > 11 ? 0x28 : 0, 0x40, 0x28, 0x19, 0);
	unsigned h12 = hour / 13 + hour % 13;
	if (h12 < 10)
		piece(b, mw.parts, 0x218, 0x146, 8, 0x14, 0x10, 0x36);
	else
		piece(b, mw.parts, 0xa0, 0x64, 8, 0x14, 0x10, 0x36);
	piece(b, mw.parts, 0x88, 0x50 + (h12 % 10) * 0x14, 0x18, 0x14, 0x18, 0x36);
	piece(b, mw.parts, 0xa0, 0x78, 8, 0x14, 0x30, 0x36);
	piece(b, mw.parts, 0x88, 0x50 + (min / 10) * 0x14, 0x18, 0x14, 0x38, 0x36);
	piece(b, mw.parts, 0x88, 0x50 + (min % 10) * 0x14, 0x18, 0x14, 0x50, 0x36);

	unsigned money = mem_get_var16(12);
	if (money > 9999)
		money = 9999;
	piece(b, mw.parts, 0xa0, 0x50, 0x14, 0x14, 8, 0x60);
	piece(b, mw.parts, 0x224, 0x170, 0x50, 0x14, 0x1c, 0x60);
	piece(b, mw.parts, 0xa8, 0x64, 0xc, 0x14, 0x60, 0x60);
	if (money) {
		piece(b, mw.parts, 0xa8, 0x64, 0xc, 0x14, 0x54, 0x60);
		piece(b, mw.parts, 0xa8, 0x64 + (money % 10) * 0x14, 0xc, 0x14, 0x48, 0x60);
		unsigned rest = money / 10;
		if (rest) {
			piece(b, mw.parts, 0xa0, 0x118, 8, 0x14, 0x40, 0x60);
			for (int x = 0x34; rest && x >= 0x1c; x -= 0xc, rest /= 10)
				piece(b, mw.parts, 0xa8, 0x64 + (rest % 10) * 0x14, 0xc, 0x14, x, 0x60);
		}
	}
	return b;
}

static void blit_blend(SDL_Surface *src, int sx, int sy, int w, int h, SDL_Surface *dst,
		int dx, int dy)
{
	if (!src)
		return;
	SDL_Rect sr = { sx, sy, w, h }, dr = { dx, dy, w, h };
	SDL_SetSurfaceBlendMode(src, SDL_BLENDMODE_BLEND);
	SDL_BlitSurface(src, &sr, dst, &dr);
}

static void mw_redraw(void)
{
	mw.dirty = false;
	mw_init();
	SDL_Surface *ov = gfx_get_overlay(OVERLAY);
	SDL_FillRect(ov, NULL, SDL_MapRGBA(ov->format, 0, 0, 0, 0));
	bool any = false;
	if (mw.window && !mw.hidden) {
		bool sel_on = sel_is_active();
		if (sel_on)
			sel_draw_tabs(ov);
		blit_blend(mw.frame, 0, 104, 608, 104, ov, 16, 280);
		if (sel_on) {
			nonomura_overlay_blend(ov, TEXT_SURFACE, 26, 314, 0x23c + 8, 60, 26, 314);
			sel_draw_highlight(ov);
		} else {
			nonomura_overlay_blend(ov, TEXT_SURFACE, 34, 316, 544, 60, 34, 316);
		}
		if (memory_raw[0x80 + 2809]) {
			blit_blend(mw.frame, 0, 0, 608, 104, ov, 16, 16);
			if (mw.face) {
				SDL_Rect dr = { 24, 24, mw.face->w, mw.face->h };
				SDL_BlitSurface(mw.face, NULL, ov, &dr);
			}
			nonomura_overlay_blend(ov, TEXT_SURFACE, 124, 28, 464, 60, 124, 28);
		}
		any = true;
	}
	int y = mw.low ? 136 : 16;
	if (mw.days && !mw.hidden) {
		SDL_Surface *b = draw_days();
		blit_blend(b, 0, 0, 120, 128, ov, 16, y);
		SDL_FreeSurface(b);
		any = true;
	}
	if (mw.tm && !mw.hidden) {
		SDL_Surface *b = draw_time_money();
		blit_blend(b, 0, 0, 120, 128, ov, 504, y);
		SDL_FreeSurface(b);
		any = true;
	}
	if (item_is_active()) {
		item_draw(ov);
		any = true;
	}
	if (any)
		gfx_overlay_enable(OVERLAY);
	else
		gfx_overlay_disable(OVERLAY);
	gfx_screen_dirty();
	mw.last_date = mem_get_var16(7);
	mw.last_time = mem_get_var16(19);
	mw.last_money = mem_get_var16(12);
	mw.last_wd = mem_get_var16(4);
}

// called every frame: redraw when the text or the shown values changed
void k8_mesw_update(void)
{
	if (!mw.window && !mw.days && !mw.tm && !mw.dirty)
		return;
	if (gfx_is_dirty(TEXT_SURFACE)) {
		gfx_clean(TEXT_SURFACE);
		mw.dirty = true;
	}
	if ((mw.days || mw.tm) && (mem_get_var16(7) != mw.last_date
				|| mem_get_var16(19) != mw.last_time
				|| mem_get_var16(12) != mw.last_money
				|| mem_get_var16(4) != mw.last_wd))
		mw.dirty = true;
	if (mw.dirty)
		mw_redraw();
}

static void set_face(const char *name)
{
	if (mw.face) {
		SDL_FreeSurface(mw.face);
		mw.face = NULL;
	}
	if (!name || !*name)
		return;
	mw.face = cg_surface(name);
	if (mw.face)
		SDL_SetColorKey(mw.face, SDL_TRUE, SDL_MapRGB(mw.face->format, 0, 255, 0));
}

/*
 * Right click during a message. The original opens its own menu (CPopUpMenu,
 * the native menu bar of the window); ours is a small list: hide the window,
 * backlog, settings, close.
 */
static void toggle_ini(const char *section, const char *key)
{
	const char *v = config_ini_get(section, key);
	config_ini_set(section, key, v && atoi(v) ? "0" : "1");
	nonomura_options_commit();
}

// AI5WIN.exe 0x40ca20: the move speed is System.var16[22] (16 slow, 8, 4, 2 fastest)
static const char *speed_name(void)
{
	switch (mem_get_var16(22)) {
	case 16: return "느림";
	case 8: return "보통";
	case 4: return "빠름";
	case 2: return "최고속도";
	}
	return "보통";
}

static void cycle_speed(void)
{
	static const uint16_t v[4] = { 16, 8, 4, 2 };
	unsigned i = 0;
	while (i < 4 && v[i] != mem_get_var16(22))
		i++;
	mem_set_var16(22, v[(i + 1) % 4]);
}

static void system_menu(void)
{
	enum { M_HIDE, M_LOG, M_ONE, M_AUTO, M_CONFIG, M_SPEED, M_TITLE, M_QUIT, M_CLOSE, M_N };
	char txt[M_N][64];
	const char *one = config_ini_get("Msg", "IsOneMes"), *autom = config_ini_get("Msg", "IsAutoMes");
	snprintf(txt[M_HIDE], sizeof(txt[0]), "대사창 숨기기");
	snprintf(txt[M_LOG], sizeof(txt[0]), "지난 대사");
	snprintf(txt[M_ONE], sizeof(txt[0]), "읽은글 스킵: %s", one && atoi(one) ? "켬" : "끔");
	snprintf(txt[M_AUTO], sizeof(txt[0]), "자동진행: %s", autom && atoi(autom) ? "켬" : "끔");
	snprintf(txt[M_CONFIG], sizeof(txt[0]), "환경설정");
	snprintf(txt[M_SPEED], sizeof(txt[0]), "이동속도: %s", speed_name());
	snprintf(txt[M_TITLE], sizeof(txt[0]), "타이틀로 이동");
	snprintf(txt[M_QUIT], sizeof(txt[0]), "게임 종료");
	snprintf(txt[M_CLOSE], sizeof(txt[0]), "닫기");
	const int n = M_N, w = 240, h = n * CH_ROW + 16, y0 = (400 - h) / 2, x0 = (640 - w) / 2;
	int hover = -1, shown = -2, pick = -1;
	input_wait_until_up(INPUT_CANCEL);
	while (pick < 0) {
		unsigned cx, cy;
		cursor_get_pos(&cx, &cy);
		int hv = -1;
		if ((int)cx >= x0 && (int)cx < x0 + w && (int)cy >= y0 + 8 && (int)cy < y0 + 8 + n * CH_ROW)
			hv = (cy - y0 - 8) / CH_ROW;
		if (hv >= 0)
			hover = hv;
		if (hover != shown) {
			nonomura_ms_begin(false);
			nonomura_ms_rect(x0, y0, w, h, 16, 24, 56);
			nonomura_ms_rect(x0, y0, w, 2, 80, 190, 255);
			nonomura_ms_rect(x0, y0 + h - 2, w, 2, 80, 190, 255);
			if (hover >= 0)
				nonomura_ms_rect(x0 + 6, y0 + 8 + hover * CH_ROW, w - 12, CH_ROW, 60, 110, 190);
			for (int i = 0; i < n; i++)
				nonomura_ms_text(x0 + 20, y0 + 9 + i * CH_ROW, txt[i]);
			nonomura_ms_flush();
			shown = hover;
		}
		if (input_down(INPUT_ACTIVATE)) {
			input_wait_until_up(INPUT_ACTIVATE);
			if (hv >= 0)
				pick = hv;
			else
				pick = M_CLOSE;
		} else if (input_down(INPUT_CANCEL)) {
			pick = M_CLOSE;
		}
		vm_peek();
		vm_delay(16);
	}
	input_wait_until_up(INPUT_CANCEL);
	nonomura_ms_end();
	switch (pick) {
	case M_HIDE: mw.hidden = true; break;
	case M_LOG: nonomura_backlog_view(); break;
	case M_ONE: toggle_ini("Msg", "IsOneMes"); break;
	case M_AUTO: toggle_ini("Msg", "IsAutoMes"); break;
	case M_CONFIG: k8_config_screen(); break;
	case M_SPEED: cycle_speed(); break;
	case M_TITLE:
		nonomura_goto_title(config.start_mes);
		break;
	case M_QUIT:
		if (gfx_confirm_quit())
			sys_exit(0);
		break;
	}
}


/*
 * Replay mode (the original's "previous message" mode, window B button row,
 * AREA 143: 0x100 back, 0x101 voice, 0x102 forward): the scene turns grey
 * and the window shows one earlier message at a time. Left/Up/wheel up or the
 * back button = the message before, the forward button = the next one (past
 * the newest: back to the game), right click = leave. The voice button plays
 * the message's voice again (its name is kept in the backlog entry).
 */
static SDL_Surface *grey_screen(void)
{
	SDL_Surface *scr = gfx_get_surface(0);
	SDL_Surface *g = SDL_ConvertSurfaceFormat(scr, SDL_PIXELFORMAT_RGBA32, 0);
	if (!g)
		return NULL;
	uint8_t *px = g->pixels;
	for (int y = 0; y < g->h; y++) {
		uint8_t *row = px + y * g->pitch;
		for (int x = 0; x < g->w; x++) {
			uint8_t *p = row + x * 4;
			uint8_t l = (p[0] * 77 + p[1] * 151 + p[2] * 28) >> 8;
			p[0] = p[1] = p[2] = l;
			p[3] = 255;
		}
	}
	return g;
}

static void replay_draw(SDL_Surface *grey, unsigned idx, unsigned n)
{
	nonomura_ms_begin(false);
	gfx_text_set_size(mem_get_sysvar16(mes_sysvar16_font_height), 0);
	SDL_Surface *ov = gfx_get_overlay(2);
	SDL_Rect dr = { 0, 0, 640, 400 };
	SDL_SetSurfaceBlendMode(grey, SDL_BLENDMODE_NONE);
	SDL_BlitSurface(grey, &dr, ov, &dr);
	blit_blend(mw.frame, 0, 104, 608, 104, ov, 16, 280);
	char *txt = nonomura_backlog_entry_utf8(idx);
	int y = 316, lh = mem_get_sysvar16(mes_sysvar16_font_height) + mem_get_sysvar16(mes_sysvar16_line_space);
	const char *p = txt;
	while (*p && y < 316 + 3 * lh) {
		char line[512];
		unsigned w = 0, len = 0;
		const char *q = p;
		while (*q) {
			char one[8];
			unsigned c = 1;
			while ((((uint8_t)q[c]) & 0xc0) == 0x80)
				c++;
			memcpy(one, q, c);
			one[c] = 0;
			unsigned cw = nonomura_ms_width(one);
			if (w + cw > 544 || len + c >= sizeof(line))
				break;
			memcpy(line + len, q, c);
			len += c;
			w += cw;
			q += c;
		}
		if (!len) {
			q++;
		}
		line[len] = 0;
		nonomura_ms_text(34, y, line);
		y += lh;
		p = q;
	}
	free(txt);
	nonomura_ms_flush();
	(void)n;
}

static void replay_mode(void)
{
	unsigned n = nonomura_backlog_count();
	if (!n)
		return;
	mw_init();
	SDL_Surface *grey = grey_screen();
	if (!grey)
		return;
	unsigned idx = n - 1;
	bool redraw = true;
	input_wait_until_up(INPUT_ACTIVATE);
	input_wait_until_up(INPUT_CANCEL);
	while (true) {
		if (redraw) {
			replay_draw(grey, idx, n);
			redraw = false;
		}
		int step = 0;
		if (input_down(INPUT_CANCEL)) {
			input_wait_until_up(INPUT_CANCEL);
			break;
		}
		enum cursor_direction dir = cursor_get_direction();
		cursor_set_direction(CURSOR_DIR_NONE);
		if (dir == CURSOR_DIR_UP) step = -1;
		else if (dir == CURSOR_DIR_DOWN) step = 1;
		else if (input_down(INPUT_UP)) { step = -1; input_wait_until_up(INPUT_UP); }
		else if (input_down(INPUT_DOWN)) { step = 1; input_wait_until_up(INPUT_DOWN); }
		else if (input_down(INPUT_ACTIVATE)) {
			unsigned cx, cy;
			cursor_get_pos(&cx, &cy);
			input_wait_until_up(INPUT_ACTIVATE);
			if (cy >= 280 && cy <= 304) {
				if (cx >= 474 && cx < 518) step = -1;
				else if (cx >= 562 && cx <= 612) step = 1;
				else if (cx >= 518 && cx < 562) k8_voice_replay(idx);
			}
		}
		if (step < 0 && idx > 0) {
			idx--;
			redraw = true;
		} else if (step > 0) {
			if (idx + 1 >= n)
				break;
			idx++;
			redraw = true;
		}
		vm_peek();
		vm_delay(16);
	}
	SDL_FreeSurface(grey);
	nonomura_ms_end();
	mw.dirty = true;
}

/*
 * End of a message (0x4342d0 mode 0): wait for a click, Enter or Ctrl (skip),
 * or the auto mode delay ([Msg] IsAutoMes). Right click hides the window
 * until the next click.
 */
static void wait_message(void)
{
	if (getenv("K8_DEBUG_MES"))
		NOTICE("mesw wait (window %d days %d tm %d)", mw.window, mw.days, mw.tm);
	// auto advance (AI5WIN.exe 0x434b90 / 0x436050): a message with a voice
	// goes on when the voice has ended, the others after
	// 500 + 25.5 * (10 - AutoMesSpeed) * (characters / 2) ms
	const char *spd = config_ini_get("Msg", "AutoMesSpeed");
	int speed = spd ? atoi(spd) : 5;
	speed = speed < 0 ? 0 : speed > 10 ? 10 : speed;
	unsigned delay = 500 + (unsigned)(25.5 * (10 - speed) * (nonomura_backlog_last_chars() / 2));
	const char *voice_on = config_ini_get("Voice", "IsVoice");
	// the voice queued by the script starts when the wait begins (0x434b66)
	bool has_voice = k8_voice_play_pending() && (!voice_on || atoi(voice_on) == 1);
	unsigned t0 = SDL_GetTicks();
	if (getenv("K8_DEBUG_MES"))
		NOTICE("auto: voice %d (IsVoice %s) chars %u delay %u", has_voice,
				voice_on ? voice_on : "-", (unsigned)nonomura_backlog_last_chars(), delay);
	while (true) {
		if (input_down(INPUT_CTRL)) {
			vm_peek();
			vm_delay(30);
			break;
		}
		if (input_down(INPUT_ACTIVATE)) {
			unsigned cx, cy;
			cursor_get_pos(&cx, &cy);
			input_wait_until_up(INPUT_ACTIVATE);
			if (mw.hidden) {
				mw.hidden = false;
				mw.dirty = true;
				continue;
			}
			// the button row of window B (area 142 of the EXE): id 1 = the
			// previous message / voice buttons (replay mode), id 0 = the
			// arrow, which goes on like a click anywhere
			if (mw.window && cx >= 474 && cx <= 562 && cy >= 280 && cy <= 304) {
				replay_mode();
				mw.dirty = true;
				continue;
			}
			break;
		}
		// Backspace = previous message (replay mode), Space = hide / show the
		// window (the system menu entries; also the Android buttons)
		if (input_down(INPUT_BACKSPACE)) {
			input_wait_until_up(INPUT_BACKSPACE);
			if (mw.window && !mw.hidden) {
				replay_mode();
				mw.dirty = true;
			}
		}
		if (input_down(INPUT_SPACE)) {
			input_wait_until_up(INPUT_SPACE);
			mw.hidden = !mw.hidden;
			mw.dirty = true;
		}
		if (input_down(INPUT_CANCEL)) {
			input_wait_until_up(INPUT_CANCEL);
			if (mw.hidden) {
				mw.hidden = false;
				mw.dirty = true;
			} else {
				system_menu();
				mw.dirty = true;
			}
		}
		// test: K8_DEBUG_AUTO=1 forces the auto mode (the scripts switch it off at start)
		const char *autos = getenv("K8_DEBUG_AUTO") ? "1" : config_ini_get("Msg", "IsAutoMes");
		if (autos && atoi(autos) == 1 && !mw.hidden) {
			if (has_voice) {
				if (!audio_is_playing(AUDIO_CH_VOICE0))
					break;
			} else if (SDL_GetTicks() - t0 > delay) {
				break;
			}
		}
		vm_peek();
		vm_delay(16);
	}
	if (getenv("K8_DEBUG_MES"))
		NOTICE("auto: waited %u ms (planned %u)", SDL_GetTicks() - t0, delay);
	mem_set_var16(18, 0);
}

/*
 * After a message (AI5WIN.exe 0x435eb0 -> 0x434950): the next one starts a
 * new page: cursor back to the start of the text area, drawing into surface
 * 7, and the text band (16 pixels around the area) cleared.
 */
static void new_page(void)
{
	int x0 = mem_get_sysvar16(mes_sysvar16_text_start_x);
	int y0 = mem_get_sysvar16(mes_sysvar16_text_start_y);
	int x1 = mem_get_sysvar16(mes_sysvar16_text_end_x);
	int y1 = mem_get_sysvar16(mes_sysvar16_text_end_y);
	mem_set_sysvar16(mes_sysvar16_text_cursor_x, x0);
	mem_set_sysvar16(mes_sysvar16_text_cursor_y, y0);
	mem_set_sysvar16(mes_sysvar16_dst_surface, TEXT_SURFACE);
	nonomura_alpha_clear(TEXT_SURFACE, x0 - 16, y0 - 16, x1 - x0 + 32, y1 - y0 + 32);
	mw.dirty = true;
}

/*
 * Menu groups. OP_0x1B(n) (AI5WIN.exe 0x41a220) empties list n and makes it
 * the current one; defmenu adds its entry to the current list. Util(1,21,n)
 * shows list n: the story scripts define a main list (0) and one list per
 * entry that opens a second level, e.g. the player's room: group 0 entry 5
 * "other commands" -> sub 40 of LIBLARY calls Util(1,21,6) for group 6
 * (calendar, save, load, ...).
 */
#define NR_GROUPS 101
#define GROUP_MAX 64

static struct {
	unsigned n;
	uint16_t no[GROUP_MAX];
	uint32_t addr[GROUP_MAX];
} groups[NR_GROUPS];
static unsigned cur_group;

void k8_stmt_menu_group(void)
{
	struct param_list params = {0};
	game->vm.read_params(&params);
	unsigned g = vm_expr_param(&params, 0);
	if (g >= NR_GROUPS) {
		WARNING("kakyuusei2008: menu group %u", g);
		g = 0;
	}
	cur_group = g;
	groups[g].n = 0;
}

void k8_stmt_defmenu(void)
{
	struct param_list params = {0};
	game->vm.read_params(&params);
	uint32_t addr = le_get32(vm.ip.code, vm.ip.ptr);
	vm.ip.ptr += 4;
	unsigned no = vm_expr_param(&params, 0);
	if (addr != vm.ip.ptr + 1) {
		unsigned g = cur_group;
		if (groups[g].n < GROUP_MAX) {
			uint8_t *ip = vm.ip.code + vm.ip.ptr;
			groups[g].no[groups[g].n] = no;
			groups[g].addr[groups[g].n] = ip - memory_raw;
			groups[g].n++;
		} else {
			WARNING("kakyuusei2008: too many entries in menu group %u", g);
		}
	}
	vm.ip.ptr = addr;
}

/*
 * The select in the message window, class CAdvSelect (AI5WIN.exe ctor
 * 0x401230, layout 0x4013c0, init 0x4017e0, mouse 0x401ac0, click 0x401c70,
 * cancel 0x401de0, keys 0x401e20, rows 0x401f90, highlight 0x401610). One
 * object for three kinds (0x4342d0 modes 1 / 3 / 4):
 *   0 choice   Util(1,21,group): the entries of a menu group, result entry
 *              number + 1; can be cancelled (result 0) only when group != 0
 *   1 save     Util(1,22): six save slots, result slot or 0xffff (cancel)
 *   2 load     Util(1,23): the same, only slots with a record can be picked
 * Three rows of 20 pixels at (16,280) + (0x12, 0x22), 572 wide, in the text
 * surface; the row under the cursor is shown inverted. Scrolling: tabs above
 * and below the window (frame.mmo (0,240) / (224,240) 224x24 at
 * (208,288) / (208,376), drawn under the window frame, only when there is
 * more to see; the red triangle (512,240) / (544,240) at x 304 while
 * pressed), the wheel, or Up / Down at the first / last row.
 * A save slot row is the text of the EXE (Korean release, CP949):
 * "○데이터 없음" or "●　３월　１일　토요일　ＰＭ　３시３０분" from
 * System.var16[150 + 3 * slot ...] (month*100+day, hour*100+minute, weekday).
 */
#define SEL_X    16
#define SEL_Y    280
#define SEL_ROWS 3
#define ROW_H    20
#define ROW_X    (SEL_X + 0x12)
#define ROW_W    0x23c
#define ROW_Y(r) (SEL_Y + 0x22 + (r) * ROW_H)
#define TAB_X    (SEL_X + 0xc0)
#define TAB_W    0xe0
#define TAB_H    0x18
#define TAB_UP_Y (SEL_Y + 8)
#define TAB_DN_Y (SEL_Y + 0x60)
#define TRI_X    (SEL_X + 0x120)

enum { SEL_CHOICE, SEL_SAVE, SEL_LOAD };

static struct {
	bool active;
	int type;
	unsigned group, count, scroll;
	int hover;  // row 0-2, 10 = up tab, 11 = down tab, -1 none
	int press;  // 1 up, 2 down: red triangle
} sel;

static void sel_slot_text(unsigned slot, char *out)
{
	static const uint8_t none[] = "\xa1\xdb\xb5\xa5\xc0\xcc\xc5\xcd \xbe\xf8\xc0\xbd";
	static const uint8_t tmpl[] = "\xa1\xdc\xa1\xa1\xa3\xb0\xbf\xf9\xa1\xa1\xa3\xb0\xc0\xcf\xa1\xa1"
		"\xa3\xbf\xbf\xe4\xc0\xcf\xa1\xa1\xa3\xc1\xa3\xcd\xa1\xa1\xa3\xb0\xbd\xc3\xa3\xb0"
		"\xa3\xb0\xba\xd0";
	static const uint8_t wdays[] = "\xc0\xcf\xbf\xf9\xc8\xad\xbc\xf6\xb8\xf1\xb1\xdd\xc5\xe4";
	unsigned md = mem_get_sysvar16(150 + slot * 3);
	unsigned hm = mem_get_sysvar16(151 + slot * 3);
	unsigned wd = mem_get_sysvar16(152 + slot * 3) % 7;
	unsigned month = md / 100, day = md % 100, hour = hm / 100, min = hm % 100;
	if (!day) {
		strcpy(out, (const char*)none);
		return;
	}
	uint8_t *o = (uint8_t*)out;
	memcpy(o, tmpl, sizeof(tmpl));
#define DIGIT(at, d) do { o[at] = 0xa3; o[(at) + 1] = 0xb0 + ((d) % 10); } while (0)
	if (month > 12)
		month -= 12;
	if (month > 9)
		DIGIT(2, 1);
	DIGIT(4, month);
	if (day > 9)
		DIGIT(8, day / 10);
	DIGIT(10, day);
	o[16] = wdays[wd * 2];
	o[17] = wdays[wd * 2 + 1];
	if (hour > 11) {
		o[24] = 0xa3;
		o[25] = 0xd0;
	}
	if (hour > 12)
		hour -= 12;
	if (hour > 9)
		DIGIT(28, hour / 10);
	DIGIT(30, hour);
	if (min > 9)
		DIGIT(34, min / 10);
	DIGIT(36, min);
#undef DIGIT
}

void nonomura_draw_text_plain(const char *text);

// AI5WIN.exe 0x401f90: the three rows into the text surface
static void sel_draw_rows(void)
{
	uint16_t dst = mem_get_sysvar16(mes_sysvar16_dst_surface);
	uint16_t sx = mem_get_sysvar16(mes_sysvar16_text_start_x);
	uint16_t ex = mem_get_sysvar16(mes_sysvar16_text_end_x);
	int tx = SEL_X + 10 + (mem_get_sysvar16(mes_sysvar16_char_space) >> 1);
	mem_set_sysvar16(mes_sysvar16_dst_surface, TEXT_SURFACE);
	mem_set_sysvar16(mes_sysvar16_text_start_x, tx);
	mem_set_sysvar16(mes_sysvar16_text_end_x, SEL_X + 10 + ROW_W);
	for (unsigned r = 0; r < SEL_ROWS; r++) {
		nonomura_alpha_clear(TEXT_SURFACE, SEL_X + 10, ROW_Y(r), ROW_W, ROW_H);
		unsigned i = sel.scroll + r;
		if (i >= sel.count)
			continue;
		char buf[256];
		if (sel.type == SEL_CHOICE) {
			char *raw = mem_get_cstring(groups[sel.group].addr[i] + 1);
			snprintf(buf, sizeof(buf), "%s", raw ? raw : "");
		} else {
			sel_slot_text(i, buf);
		}
		mem_set_sysvar16(mes_sysvar16_text_cursor_x, tx);
		mem_set_sysvar16(mes_sysvar16_text_cursor_y, ROW_Y(r));
		nonomura_draw_text_plain(buf);
	}
	mem_set_sysvar16(mes_sysvar16_dst_surface, dst);
	mem_set_sysvar16(mes_sysvar16_text_start_x, sx);
	mem_set_sysvar16(mes_sysvar16_text_end_x, ex);
	mw.dirty = true;
}

static bool sel_is_active(void) { return sel.active; }
static bool sel_can_up(void) { return sel.scroll > 0; }
static bool sel_can_down(void) { return (int)sel.scroll < (int)sel.count - SEL_ROWS; }

// tabs: drawn before (under) the window frame
static void sel_draw_tabs(SDL_Surface *ov)
{
	if (sel_can_up())
		blit_blend(mw.frame, 0, 240, TAB_W, TAB_H, ov, TAB_X, TAB_UP_Y);
	if (sel_can_down())
		blit_blend(mw.frame, TAB_W, 240, TAB_W, TAB_H, ov, TAB_X, TAB_DN_Y);
	if (sel.press == 1 && sel_can_up())
		blit_blend(mw.frame, 0x200, 240, 32, TAB_H, ov, TRI_X, TAB_UP_Y);
	if (sel.press == 2 && sel_can_down())
		blit_blend(mw.frame, 0x220, 240, 32, TAB_H, ov, TRI_X, TAB_DN_Y);
}

// AI5WIN.exe 0x401610 / 0x425d60: the row under the cursor is the text
// surface band drawn inverted and opaque: a white bar with dark letters
uint8_t *nonomura_alpha_plane(unsigned i);
static void sel_draw_highlight(SDL_Surface *ov)
{
	if (sel.hover < 0 || sel.hover >= SEL_ROWS || sel.scroll + sel.hover >= sel.count)
		return;
	SDL_Surface *ts = gfx_get_surface(TEXT_SURFACE);
	uint8_t *alpha = nonomura_alpha_plane(TEXT_SURFACE);
	int y0 = ROW_Y(sel.hover);
	SDL_LockSurface(ov);
	SDL_LockSurface(ts);
	// the bar is 19 pixels high (compared with the original)
	for (int y = y0; y < y0 + ROW_H - 1 && y < ov->h && y < ts->h; y++) {
		uint32_t *p = (uint32_t*)((uint8_t*)ov->pixels + y * ov->pitch);
		uint8_t *tp = (uint8_t*)ts->pixels + y * ts->pitch;
		for (int x = ROW_X; x < ROW_X + ROW_W && x < ov->w && x < ts->w; x++) {
			uint8_t r = 0, g = 0, b = 0;
			if (alpha && alpha[y * ts->w + x]) {
				uint32_t px = 0;
				memcpy(&px, tp + x * ts->format->BytesPerPixel, ts->format->BytesPerPixel);
				SDL_GetRGB(px, ts->format, &r, &g, &b);
			}
			p[x] = SDL_MapRGBA(ov->format, 255 - r, 255 - g, 255 - b, 255);
		}
	}
	SDL_UnlockSurface(ts);
	SDL_UnlockSurface(ov);
}

static int sel_hit(void)
{
	unsigned x, y;
	cursor_get_pos(&x, &y);
	if ((int)x >= ROW_X && (int)x < ROW_X + ROW_W && (int)y >= ROW_Y(0)
			&& (int)y < ROW_Y(SEL_ROWS)) {
		int r = (y - ROW_Y(0)) / ROW_H;
		return sel.scroll + r < sel.count ? r : -1;
	}
	if ((int)x >= TAB_X && (int)x < TAB_X + TAB_W) {
		if (sel_can_up() && (int)y >= TAB_UP_Y && (int)y < TAB_UP_Y + TAB_H)
			return 10;
		if (sel_can_down() && (int)y >= TAB_DN_Y && (int)y < TAB_DN_Y + TAB_H)
			return 11;
	}
	return -1;
}

static void sel_set_hover(int h)
{
	if (h != sel.hover) {
		sel.hover = h;
		mw.dirty = true;
	}
}

static void sel_scroll(int d, int press)
{
	int s = (int)sel.scroll + d;
	if (s < 0 || s > (int)sel.count - SEL_ROWS)
		return;
	sel.scroll = s;
	sel.press = press;
	sel_draw_rows();
	k8_mesw_update();
	if (press) {
		vm_peek();
		vm_delay(80);
		sel.press = 0;
		mw.dirty = true;
	}
}

static void sel_cursor_to_row(int r)
{
	cursor_set_pos(ROW_X + 40, ROW_Y(r) + ROW_H / 2);
	sel_set_hover(r);
}

// AI5WIN.exe 0x401e20: Up / Down move the highlight, scrolling at the ends
static void sel_key(bool up)
{
	int last = min((int)sel.count - (int)sel.scroll - 1, SEL_ROWS - 1);
	int r = sel.hover >= 0 && sel.hover < SEL_ROWS ? sel.hover : -1;
	if (up) {
		if (r == 0 && sel_can_up()) {
			sel_scroll(-1, 0);
		} else {
			r = r < 0 ? last : max(r - 1, 0);
		}
	} else {
		if (r == SEL_ROWS - 1 && sel_can_down()) {
			sel_scroll(1, 0);
		} else {
			r = r < 0 ? 0 : min(r + 1, last);
		}
	}
	if (r >= 0)
		sel_cursor_to_row(r);
}

static unsigned adv_select(int type, unsigned group, bool cancel_ok)
{
	memset(&sel, 0, sizeof(sel));
	sel.type = type;
	sel.group = group < NR_GROUPS ? group : 0;
	sel.hover = -1;
	if (type == SEL_CHOICE) {
		sel.count = groups[sel.group].n;
		mem_set_sysvar16(mes_sysvar16_nr_menu_entries, sel.count);
		if (!sel.count)
			return 0xffff;
		if (getenv("K8_DEBUG_MES"))
			NOTICE("choice list: group %u, %u entries", sel.group, sel.count);
	} else {
		sel.count = 6;
	}
	sel.active = true;
	mw_init();
	mw.window = true;
	mw.hidden = false;
	sel_draw_rows();
	k8_mesw_update();

	unsigned result = 0xffff;
	input_wait_until_up(INPUT_ACTIVATE);
	input_wait_until_up(INPUT_CANCEL);
	cursor_set_direction(CURSOR_DIR_NONE);
	while (true) {
		sel_set_hover(sel_hit());
		enum cursor_direction wheel = cursor_get_direction();
		if (wheel != CURSOR_DIR_NONE) {
			cursor_set_direction(CURSOR_DIR_NONE);
			sel_scroll(wheel == CURSOR_DIR_UP ? -1 : 1, 0);
		}
		if (input_down(INPUT_ACTIVATE)) {
			input_wait_until_up(INPUT_ACTIVATE);
			int h = sel_hit();
			if (h == 10) {
				sel_scroll(-1, 1);
			} else if (h == 11) {
				sel_scroll(1, 2);
			} else if (h >= 0) {
				unsigned i = sel.scroll + h;
				if (type == SEL_CHOICE) {
					result = groups[sel.group].no[i] + 1;
					break;
				}
				if (type == SEL_SAVE || mem_get_sysvar16(150 + i * 3)) {
					result = i;
					break;
				}
			}
		} else if (input_down(INPUT_CANCEL)) {
			input_wait_until_up(INPUT_CANCEL);
			if (cancel_ok) {
				result = type == SEL_CHOICE ? 0 : 0xffff;
				break;
			}
			sel.active = false;
			system_menu();
			sel.active = true;
			mw.dirty = true;
		} else if (input_down(INPUT_UP)) {
			input_wait_until_up(INPUT_UP);
			sel_key(true);
		} else if (input_down(INPUT_DOWN)) {
			input_wait_until_up(INPUT_DOWN);
			sel_key(false);
		}
		k8_mesw_update();
		vm_peek();
		vm_delay(16);
	}
	sel.active = false;
	sel.hover = -1;
	mw.dirty = true;
	if (getenv("K8_DEBUG_MES"))
		NOTICE("select kind %d -> %u", type, result);
	return result;
}

void k8_mesw_show(bool on)
{
	mw.window = on;
	if (!memory_raw[0x80 + 4001]) {
		mw.days = on;
		mw.tm = on;
	}
	mw.dirty = true;
	k8_mesw_update();
}

/*
 * The item window, class CItemSelect (AI5WIN.exe vtables 0x47d228 / 0x47d250;
 * setup 0x431290, result 0x431350, mouse 0x4313d0, click 0x431570, draw
 * 0x431a70 / 0x431bc0), opened by Util(1,30,mode) through LIBLARY sub 34.
 * 336x144 at (152,128), parts from okaipart.mmo (green is transparent).
 * The items are the bytes var4[3041...] up to 0xff; with none the original
 * does not open and writes nothing.
 *   mode 0    list, EXIT only
 *   mode 1    list to buy from (not an item you already have 15 / 1 of)
 *   mode 2    list of your things to use (only items you have)
 *   mode 3    only the YES / NO bar
 *   mode 4, 5 list and OK! / NO!
 * Result in var16[21]: modes 1 / 2 the row + 1 (also var16[13] = item,
 * var32[9] = row) or count + 1 for EXIT; the others 1 (left button or EXIT)
 * or 2 (right button). Without this GIVEME.MES (mode 5) loops forever.
 */
#define ITEM_X 152
#define ITEM_Y 128
#define ITEM_ROWS 3
enum { HIT_NONE = -1, HIT_UP = 0x100, HIT_DOWN, HIT_EXIT = 0x200, HIT_LEFT, HIT_RIGHT };

static struct {
	bool active;
	unsigned mode, count, scroll;
	int hover, press;
	SDL_Surface *sheet, *win;
} item;

static bool item_is_active(void)
{
	return item.active;
}

static uint8_t item_id(unsigned i)
{
	return memory_raw[0x80 + 3041 + i];
}

// AI5WIN.exe 0x431fa0: how many you have, the unit word, the price tag
// (0xff = cannot be picked); items 1-24 from the table at 0x47b22c
static void item_info(unsigned id, unsigned *have, unsigned *unit, unsigned *price)
{
	static const struct { uint16_t var; uint8_t unit, price; } tbl[24] = {
		{287,1,5}, {316,2,2}, {317,3,5}, {318,4,9}, {319,3,14}, {288,5,0},
		{289,5,0}, {290,5,1}, {291,5,3}, {292,5,6}, {293,0,6}, {294,0,4},
		{295,0,7}, {296,0,8}, {297,8,9}, {298,8,10}, {299,0,11}, {300,0,12},
		{301,0,13}, {302,0,14}, {320,8,8}, {321,8,2}, {322,6,0}, {323,7,11},
	};
	bool buy = item.mode == 1 || item.mode == 3 || item.mode == 4;
	if (id >= 1 && id <= 24) {
		*have = memory_raw[0x80 + tbl[id - 1].var];
		*unit = tbl[id - 1].unit;
		*price = buy && *have >= 15 ? 0xff : tbl[id - 1].price;
	} else if (id >= 25 && id < 45) {
		*have = memory_raw[0x80 + 390 + id];
		*unit = *have ? 0x11 : 0x10;
		*price = buy && *have ? 0xff : 8;
	} else {
		*have = 0;
		*unit = 0x12;
		*price = 0;
	}
}

static bool item_can_pick(unsigned row)
{
	if ((item.mode != 1 && item.mode != 2) || item.scroll + row >= item.count)
		return false;
	unsigned have, unit, price;
	item_info(item_id(item.scroll + row), &have, &unit, &price);
	return price != 0xff && (item.mode != 2 || have);
}

static void item_part(int sx, int sy, int w, int h, int dx, int dy)
{
	piece(item.win, item.sheet, sx, sy, w, h, dx, dy);
}

static void item_invert(SDL_Surface *s, int x, int y, int w, int h)
{
	for (int row = y; row < y + h && row < s->h; row++) {
		uint8_t *px = (uint8_t*)s->pixels + row * s->pitch + x * 4;
		for (int col = 0; col < w && x + col < s->w; col++, px += 4) {
			px[0] ^= 0xff;
			px[1] ^= 0xff;
			px[2] ^= 0xff;
		}
	}
}

static void item_draw(SDL_Surface *ov)
{
	if (!item.win)
		return;
	SDL_FillRect(item.win, NULL, SDL_MapRGBA(item.win->format, 0, 255, 0, 255));
	if (item.mode != 3) {
		item_part(0, 768, 336, 144, 0, 0);
		for (unsigned r = 0; r < ITEM_ROWS; r++) {
			int y = r * 32 + 8;
			if (item.scroll + r >= item.count) {
				item_part(224, 704, 288, 32, 8, y);
				continue;
			}
			unsigned id = item_id(item.scroll + r), have, unit, price;
			item_info(id, &have, &unit, &price);
			item_part((id - 1) / 19 * 200, (id - 1) % 19 * 32, 200, 32, 8, y);
			if (unit < 0x10) {
				item_part(have * 32, 640, 16, 32, 208, y);
				item_part(408 + unit * 16, 816, 16, 32, 224, y);
			} else {
				item_part(have * 32, 640, 32, 32, 208, y);
			}
			if (price != 0xff)
				item_part(price % 11 * 56, (price / 11 + 21) * 32, 56, 32, 240, y);
			else
				item_part(560, 704, 56, 32, 240, y);
			if (item.hover == (int)r && item_can_pick(r)) {
				// a frame; its inside is green, keep what is under it
				SDL_Rect sr = { 0, 736, 288, 32 }, dr = { 8, y, 288, 32 };
				SDL_SetColorKey(item.sheet, SDL_TRUE,
						SDL_MapRGB(item.sheet->format, 0, 255, 0));
				SDL_BlitSurface(item.sheet, &sr, item.win, &dr);
				SDL_SetColorKey(item.sheet, SDL_FALSE, 0);
			}
		}
		// arrows: 336 = cannot scroll, 360 = can, 384 = pressed
		bool up = item.scroll > 0, down = item.scroll + ITEM_ROWS < item.count;
		item_part(!up ? 336 : item.press == HIT_UP ? 384 : 360, 768, 24, 56, 304, 8);
		item_part(!down ? 336 : item.press == HIT_DOWN ? 384 : 360, 824, 24, 56, 304, 72);
	}
	if (item.mode <= 2) {
		item_part(408, 768, 64, 24, 136, 112);
		if (item.hover == HIT_EXIT)
			item_invert(item.win, 136, 112, 64, 24);
	} else {
		item_part(336, 880, 288, 40, 8, 104);
		if (item.mode != 3) {
			item_part(472, item.press == HIT_LEFT ? 848 : 744, 64, 24, 56, 112);
			item_part(536, item.press == HIT_RIGHT ? 848 : 744, 64, 24, 184, 112);
		}
		if (item.hover == HIT_LEFT)
			item_invert(item.win, 56, 112, 64, 24);
		if (item.hover == HIT_RIGHT)
			item_invert(item.win, 184, 112, 64, 24);
	}
	SDL_SetColorKey(item.win, SDL_TRUE, SDL_MapRGB(item.win->format, 0, 255, 0));
	SDL_SetSurfaceBlendMode(item.win, SDL_BLENDMODE_NONE);
	SDL_Rect dr = { ITEM_X, ITEM_Y, 336, 144 };
	SDL_BlitSurface(item.win, NULL, ov, &dr);
}

static int item_hit(void)
{
	unsigned ux, uy;
	cursor_get_pos(&ux, &uy);
	int x = (int)ux - ITEM_X, y = (int)uy - ITEM_Y;
	if (item.mode != 3) {
		if (x >= 304 && x < 328 && y >= 8 && y < 64)
			return HIT_UP;
		if (x >= 304 && x < 328 && y >= 72 && y < 128)
			return HIT_DOWN;
		if (x >= 8 && x < 296 && y >= 8 && y < 8 + ITEM_ROWS * 32)
			return (y - 8) / 32;
	}
	if (y >= 112 && y < 136) {
		if (item.mode <= 2)
			return x >= 136 && x < 200 ? HIT_EXIT : HIT_NONE;
		if (x >= 56 && x < 120)
			return HIT_LEFT;
		if (x >= 184 && x < 248)
			return HIT_RIGHT;
	}
	return HIT_NONE;
}

static void item_redraw(void)
{
	mw.dirty = true;
	k8_mesw_update();
}

static void item_select(unsigned mode)
{
	unsigned count = 0;
	while (count < 255 && item_id(count) != 0xff)
		count++;
	if (!count) {
		WARNING("kakyuusei2008: item window with an empty list (mode %u)", mode);
		return;
	}
	mw_init();
	if (!item.sheet)
		item.sheet = cg_surface("okaipart.mmo");
	if (!item.win)
		item.win = SDL_CreateRGBSurfaceWithFormat(0, 336, 144, 32, SDL_PIXELFORMAT_RGBA32);
	if (!item.sheet || !item.win)
		return;
	item.mode = mode;
	item.count = count;
	item.scroll = min((unsigned)mem_get_var16(16), count > ITEM_ROWS ? count - ITEM_ROWS : 0);
	item.hover = HIT_NONE;
	item.press = HIT_NONE;
	item.active = true;
	if (getenv("K8_DEBUG_MES"))
		NOTICE("item window: mode %u, %u items", mode, count);

	int picked = HIT_NONE;
	item_redraw();
	input_wait_until_up(INPUT_ACTIVATE);
	input_wait_until_up(INPUT_CANCEL);
	while (picked == HIT_NONE) {
		int h = item_hit();
		if (h != item.hover) {
			item.hover = h;
			mw.dirty = true;
		}
		if (input_down(INPUT_ACTIVATE)) {
			input_wait_until_up(INPUT_ACTIVATE);
			h = item_hit();
			if (h == HIT_UP && item.scroll > 0) {
				item.scroll--;
			} else if (h == HIT_DOWN && item.scroll + ITEM_ROWS < count) {
				item.scroll++;
			} else if (h >= 0 && h < ITEM_ROWS ? item_can_pick(h)
					: h == HIT_EXIT || h == HIT_LEFT || h == HIT_RIGHT) {
				picked = h;
			}
			if (h != HIT_NONE) {
				item.press = h;
				item_redraw();
				vm_peek();
				vm_delay(80);
				item.press = HIT_NONE;
				mw.dirty = true;
			}
		} else if (input_down(INPUT_CANCEL)) {
			input_wait_until_up(INPUT_CANCEL);
			item.active = false;
			system_menu();
			item.active = true;
			mw.dirty = true;
		}
		k8_mesw_update();
		vm_peek();
		vm_delay(16);
	}
	item.active = false;
	item_redraw();

	// AI5WIN.exe 0x431350
	unsigned result;
	if (mode == 1 || mode == 2) {
		if (picked == HIT_EXIT) {
			result = count + 1;
			mem_set_var16(13, 0);
		} else {
			unsigned row = item.scroll + picked;
			result = row + 1;
			mem_set_var16(13, item_id(row));
			mem_set_var32(9, row);
		}
		mem_set_var16(16, item.scroll);
	} else {
		result = picked == HIT_RIGHT ? 2 : 1;
	}
	mem_set_var16(21, result);
	if (getenv("K8_DEBUG_MES"))
		NOTICE("item window mode %u -> %u", mode, result);
}

static const char *str_param(struct param_list *params, unsigned i)
{
	if (i < params->nr_params && params->params[i].type == MES_PARAM_STRING)
		return params->params[i].str;
	return "";
}

void k8_util_mesw(struct param_list *params)
{
	unsigned op = vm_expr_param(params, 1);
	bool on = params->nr_params > 2 && params->params[2].type != MES_PARAM_STRING
		&& vm_expr_param(params, 2) != 0;
	switch (op) {
	case 0:
	case 10:
	case 11:
		break;
	case 1:
		// AI5WIN.exe 0x434680: the window (and the boxes, unless
		// var4[4001] keeps them hidden) shown (p != 0) or hidden
		k8_mesw_show(on);
		break;
	case 2: mw.window = on; break;
	case 3: mw.days = on; break;
	case 4: mw.tm = on; break;
	case 5: mw.low = on; break;
	case 12: set_face(str_param(params, 2)); break;
	case 21:
		// AI5WIN.exe 0x4342d0 mode 1
		mem_set_var16(18, adv_select(SEL_CHOICE, vm_expr_param(params, 2),
					vm_expr_param(params, 2) != 0));
		new_page();
		break;
	case 22:
	case 23:
		// modes 3 / 4: save / load slot
		mem_set_var16(18, adv_select(op == 22 ? SEL_SAVE : SEL_LOAD, 0, true));
		new_page();
		break;
	case 20:
		// the wait (CMesWnd's select loop, init 0x434a50) shows window B
		mw.window = true;
		// test: K8_DEBUG_FACE=kao14.mmo shows window A with that face
		if (getenv("K8_DEBUG_FACE") && !mw.face) {
			set_face(getenv("K8_DEBUG_FACE"));
			memory_raw[0x80 + 2809] = 1;
			mw.low = true;
		}
		mw.dirty = true;
		k8_mesw_update();
		wait_message();
		new_page();
		break;
	case 30:
		// AI5WIN.exe 0x4342d0 mode 2 (LIBLARY sub 34): the item window
		item_select(params->nr_params > 2 ? vm_expr_param(params, 2) : 0);
		break;
	case 31:
		// LIBLARY sub 35: takes the window away; ours is already closed
		break;
	default:
		WARNING("kakyuusei2008: Util(1,%u) not implemented", op);
		break;
	}
	mw.dirty = true;
	k8_mesw_update();
}
