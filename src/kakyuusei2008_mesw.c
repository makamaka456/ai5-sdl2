/* Copyright (C) 2026 ai5-sdl2 contributors
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include <stdlib.h>
#include <string.h>

#include <SDL.h>

#include "nulib.h"
#include "ai5/cg.h"
#include "ai5/mes.h"

#include "ai5.h"
#include "asset.h"
#include "game.h"
#include "gfx.h"
#include "gfx_private.h"
#include "ini.h"
#include "input.h"
#include "memory.h"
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
 * message (0x4342d0; result in var16[18]), 30 / 31 (not used by the story
 * scripts' common path).
 */

#define OVERLAY 1
#define TEXT_SURFACE 7

void nonomura_alpha_clear(unsigned i, int x, int y, int w, int h);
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
		blit_blend(mw.frame, 0, 104, 608, 104, ov, 16, 280);
		nonomura_overlay_blend(ov, TEXT_SURFACE, 34, 316, 544, 60, 34, 316);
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
 * End of a message (0x4342d0 mode 0): wait for a click, Enter or Ctrl (skip),
 * or the auto mode delay ([Msg] IsAutoMes). Right click hides the window
 * until the next click.
 */
static void wait_message(void)
{
	if (getenv("K8_DEBUG_MES"))
		NOTICE("mesw wait (window %d days %d tm %d)", mw.window, mw.days, mw.tm);
	const char *autos = config_ini_get("Msg", "IsAutoMes");
	bool automes = autos && atoi(autos) == 1;
	unsigned t0 = SDL_GetTicks();
	while (true) {
		if (input_down(INPUT_CTRL)) {
			vm_peek();
			vm_delay(30);
			break;
		}
		if (input_down(INPUT_ACTIVATE)) {
			input_wait_until_up(INPUT_ACTIVATE);
			if (mw.hidden) {
				mw.hidden = false;
				mw.dirty = true;
				continue;
			}
			break;
		}
		if (input_down(INPUT_CANCEL)) {
			input_wait_until_up(INPUT_CANCEL);
			mw.hidden = !mw.hidden;
			mw.dirty = true;
		}
		if (automes && !mw.hidden && SDL_GetTicks() - t0 > 2500)
			break;
		vm_peek();
		vm_delay(16);
	}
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
		mw.window = true;
		break;
	case 2: mw.window = on; break;
	case 3: mw.days = on; break;
	case 4: mw.tm = on; break;
	case 5: mw.low = on; break;
	case 12: set_face(str_param(params, 2)); break;
	case 20:
	case 21:
	case 22:
	case 23:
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
	default:
		WARNING("kakyuusei2008: Util(1,%u) not implemented", op);
		break;
	}
	mw.dirty = true;
	k8_mesw_update();
}
