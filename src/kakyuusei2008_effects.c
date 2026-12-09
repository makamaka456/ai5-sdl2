/* Copyright (C) 2026 ai5-sdl2 contributors
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include <stdlib.h>
#include <string.h>

#include "nulib.h"
#include "nulib/little_endian.h"
#include "ai5/mes.h"
#include "ai5/cg.h"
#include "asset.h"
#include <stdio.h>

#include "cursor.h"
#include "game.h"
#include "gfx.h"
#include "ai5.h"
#include "ini.h"
#include "input.h"
#include "memory.h"
#include "vm.h"
#include "vm_private.h"

/*
 * Kakyuusei (2008): screen effects and small Util functions of AI5WIN.exe
 * (dispatch 0x4144e0):
 *   127   panorama of a big picture in surface 9 (0x416790)
 *   129   start / 130 stop the spinning background of the coffee cup ride
 *         (class CJetCorstar, task 0x4321e0)
 *   111   calendar (class CCalendar, 0x413b70 / 0x413f90)
 *   138   staff roll (class CStaffRoll, 0x4429c0 / 0x442a00)
 *   141   remember the time / 142 minutes and seconds since then (0x42da50)
 *   2     cross fade from the screen to surface 10 (0x414f20)
 *   1300  cross fade from the screen to surface 10 (0x417aa0)
 *   94, 133 are not in the dispatch of this EXE (no effect)
 */

#define SCREEN    0
#define BACK      10
#define SRC_BIG   9
#define KEY       0x00ff00

bool nonomura_ax_op(unsigned op, unsigned g, unsigned s, uint32_t off);

static void frame_wait(vm_timer_t *timer, unsigned ms)
{
	vm_peek();
	vm_timer_tick(timer, ms);
}

/*
 * Util(127, x, y, w, h, mode): the picture in surface 9 is w x h.
 *   0  copy the 640x400 view at (x,y) into the back buffer (10)
 *   7  scroll the screen from (x,y) to (w-640, h-400), 2 pixels per frame
 *      (15 ms), wait a second, scroll back (0x4168d0)
 *   8  let the player look around until a click or Enter: drag with the
 *      right button, Up / Down move by one pixel (0x416ef0)
 * The message window is hidden first (0x434680 with 0).
 */
void k8_mesw_show(bool on);

static void pano_show(int x, int y)
{
	gfx_copy(x, y, 640, 400, SRC_BIG, 0, 0, SCREEN);
}

static void pano_scroll(int x0, int y0, int x1, int y1)
{
	int dx = x1 - x0, dy = y1 - y0;
	int n = abs(dx) > abs(dy) ? abs(dx) : abs(dy);
	if (!n)
		return;
	double sx = 2.0 * dx / n, sy = 2.0 * dy / n;
	int steps = n / 2;
	vm_timer_t timer = vm_timer_create();
	for (int i = 1; i < steps; i++) {
		pano_show(x0 + (int)(sx * i + 0.5), y0 + (int)(sy * i + 0.5));
		frame_wait(&timer, 15);
	}
	pano_show(x1, y1);
	vm_peek();
	vm_delay(1000);
	timer = vm_timer_create();
	for (int i = steps - 1; i >= 0; i--) {
		pano_show(x0 + (int)(sx * i + 0.5), y0 + (int)(sy * i + 0.5));
		frame_wait(&timer, 15);
	}
	pano_show(x0, y0);
}

static int clamp_i(int v, int lo, int hi)
{
	return v < lo ? lo : v > hi ? hi : v;
}

static void pano_look(int x0, int y0, int x1, int y1)
{
	int x = x0, y = y0;
	unsigned lx, ly;
	cursor_get_pos(&lx, &ly);
	input_wait_until_up(INPUT_ACTIVATE);
	while (!input_down(INPUT_ACTIVATE)) {
		unsigned cx, cy;
		cursor_get_pos(&cx, &cy);
		int nx = x, ny = y;
		if (input_down(INPUT_CANCEL)) {
			nx = clamp_i(x - ((int)cx - (int)lx), min(x0, x1), max(x0, x1));
			ny = clamp_i(y - ((int)cy - (int)ly), min(y0, y1), max(y0, y1));
		}
		if (input_down(INPUT_UP))
			ny = clamp_i(y - 1, min(y0, y1), max(y0, y1));
		if (input_down(INPUT_DOWN))
			ny = clamp_i(y + 1, min(y0, y1), max(y0, y1));
		lx = cx;
		ly = cy;
		if (nx != x || ny != y) {
			if (getenv("K8_DEBUG_MES"))
				NOTICE("panorama view %d,%d", nx, ny);
			x = nx;
			y = ny;
			pano_show(x, y);
		}
		vm_peek();
		vm_delay(16);
	}
	input_wait_until_up(INPUT_ACTIVATE);
}

static void util_panorama(struct param_list *params)
{
	int x = vm_expr_param(params, 1), y = vm_expr_param(params, 2);
	int w = vm_expr_param(params, 3), h = vm_expr_param(params, 4);
	k8_mesw_show(false);
	switch (vm_expr_param(params, 5)) {
	case 0:
		gfx_copy(x, y, 640, 400, SRC_BIG, 0, 0, BACK);
		break;
	case 7:
		pano_scroll(x, y, w - 640, h - 400);
		break;
	case 8:
		pano_look(x, y, w - 640, h - 400);
		break;
	default:
		WARNING("kakyuusei2008: Util(127) mode %u", (unsigned)vm_expr_param(params, 5));
	}
}

/*
 * The coffee cup ride (CJetCorstar, a task run with the message loop,
 * AI5WIN.exe 0x4321e0): surface 9 holds the turning background (1800 lines,
 * the strips x 0-143 and 487-640 are used), surface 4 the cups (the rails at
 * x 92 and 487, 52 wide, green = transparent; the middle 345 pixels are
 * copied once). The strips move down by `speed` lines a frame, the speed
 * grows by one up to 65; at 64 the .ax animation (stream 0/1 at
 * data_offset) starts. Runs while System.flags & 2.
 */
static struct {
	bool active, first, ax_started;
	int y, speed;
	vm_timer_t timer;
} jet;

static void util_jet_start(void)
{
	jet.active = true;
	jet.first = true;
	jet.ax_started = false;
	jet.y = 0xea;
	jet.speed = 1;
	jet.timer = vm_timer_create();
	if (getenv("K8_DEBUG_MES"))
		NOTICE("coffee cup ride start");
}

static void jet_strip(int sx, int w)
{
	if (jet.y < 1400) {
		gfx_copy(sx, jet.y, w, 400, SRC_BIG, sx, 0, SCREEN);
	} else {
		int rem = 1800 - jet.y;
		gfx_copy(sx, jet.y, w, rem, SRC_BIG, sx, 0, SCREEN);
		gfx_copy(sx, 0, w, 400 - rem, SRC_BIG, sx, rem, SCREEN);
	}
}

void k8_effects_update(void)
{
	if (!jet.active || !(mem_get_sysvar16(mes_sysvar16_flags) & 2))
		return;
	// one step a frame of the original loop (assumed 16 ms, not measured)
	if (!vm_timer_tick_async(&jet.timer, 16))
		return;
	jet_strip(0, 0x8f);
	jet_strip(0x1e7, 0x99);
	gfx_copy_masked(0x5c, 0, 0x34, 400, 4, 0x5c, 0, SCREEN, KEY);
	if (jet.first) {
		gfx_copy(0x8f, 0, 0x159, 400, 4, 0x8f, 0, SCREEN);
		jet.first = false;
	}
	gfx_copy_masked(0x1e7, 0, 0x34, 400, 4, 0x1e7, 0, SCREEN, KEY);
	if (jet.speed < 0x41 && ++jet.speed == 0x40 && !jet.ax_started) {
		nonomura_ax_op(7, 0, 0, 0);
		nonomura_ax_op(0, 0, 1, mem_get_sysvar32(mes_sysvar32_data_offset));
		nonomura_ax_op(1, 0, 1, 0);
		jet.ax_started = true;
	}
	jet.y += jet.speed;
	if (jet.y > 0x707)
		jet.y = 0;
}


/*
 * Util(111): the calendar (CCalendar, AI5WIN.exe 0x413b70 / 0x413f90 /
 * 0x4142f0 / 0x4143a0; the loop is the common CSelect loop 0x43fd80: a left
 * click or Enter closes it, the right button does nothing).
 * The month picture (Ngatu.mmo, 640x400, only x 130-509 is shown) is made in
 * surface 8; the sheet of surface 4 holds the circle of today (marker.mmo at
 * x 380) and the 24x24 faces (calface.mmo at x 600, the type n at y 24n).
 * var16[7] = month * 100 + day (April = 4xx ... December = 12xx, January 13xx,
 * February 14xx, March 15xx). The faces mark the days of the girls' events
 * once their flag (var4[303-314]) is set; the circle is put around today.
 */
#define CAL_X 130
#define CAL_W 380
#define SRC_SHEET 4
#define SRC_CAL   8
#define SAVE_SCR  11

// first weekday (0 = Sunday) of April ... March
static const uint8_t cal_first[12] = { 1, 3, 6, 1, 4, 0, 2, 5, 0, 3, 6, 6 };

struct cal_mark { uint8_t month, flag_off, day, face; };
static const struct cal_mark cal_marks[] = {
	{ 1, 0xb0, 18, 1 }, { 2, 0xb7, 21, 9 }, { 2, 0xba, 20, 12 },
	{ 5, 0xb4, 1, 6 }, { 6, 0xb1, 12, 2 }, { 7, 0xb5, 8, 7 },
	{ 8, 0xb3, 11, 4 }, { 9, 0xb2, 28, 3 }, { 10, 0xb8, 20, 10 },
	{ 10, 0xb9, 3, 11 }, { 11, 0xaf, 14, 0 }, { 12, 0xb6, 1, 8 },
};

static bool cal_load(const char *name, unsigned dst, int x, int y)
{
	struct cg *cg = asset_cg_load(name);
	if (!cg) {
		WARNING("kakyuusei2008: \"%s\" not found", name);
		return false;
	}
	cg->metrics.x = x;
	cg->metrics.y = y;
	gfx_draw_cg(dst, cg);
	cg_free(cg);
	return true;
}

static void util_calendar(void)
{
	unsigned date = mem_get_var16(7);
	// test: K8_DEBUG_CAL=date shows that date with every event face
	const char *dbg = getenv("K8_DEBUG_CAL");
	if (dbg)
		date = atoi(dbg);
	// AI5WIN.exe 0x413f90: ranges of 100 per month (>= 1500 = March)
	static const uint8_t month_of[] = { 4, 5, 6, 7, 8, 9, 10, 11, 12, 1, 2, 3 };
	unsigned idx = date < 500 ? 0 : date > 1500 ? 11 : (date - 400) / 100;
	unsigned month = month_of[idx], first = cal_first[idx];
	char name[16];
	snprintf(name, sizeof(name), "%ugatu.mmo", month);

	gfx_copy(CAL_X, 0, CAL_W, 400, SCREEN, CAL_X, 0, SAVE_SCR);
	if (!cal_load(name, SRC_CAL, 0, 0))
		return;
	cal_load("calface.mmo", SRC_SHEET, 600, 0);
	cal_load("marker.mmo", SRC_SHEET, 380, 0);
	for (unsigned i = 0; i < sizeof(cal_marks) / sizeof(cal_marks[0]); i++) {
		const struct cal_mark *m = &cal_marks[i];
		if (m->month != month || (!dbg && memory_raw[0x100 + m->flag_off] != 1))
			continue;
		int n = first + m->day - 1;
		gfx_copy_masked(600, m->face * 24, 24, 24, SRC_SHEET, (n % 7) * 48 + 164,
				(n / 7) * 24 + 250, SRC_CAL, KEY);
	}
	int n = first + date % 100 - 1;
	gfx_copy_masked(380, 0, 48, 56, SRC_SHEET, (n % 7) * 48 + 154, (n / 7) * 24 + 240,
			SRC_CAL, KEY);
	gfx_copy(CAL_X, 0, CAL_W, 400, SRC_CAL, CAL_X, 0, SCREEN);

	input_wait_until_up(INPUT_ACTIVATE);
	while (!input_down(INPUT_ACTIVATE)) {
		vm_peek();
		vm_delay(16);
	}
	input_wait_until_up(INPUT_ACTIVATE);
	gfx_copy(CAL_X, 0, CAL_W, 400, SAVE_SCR, CAL_X, 0, SCREEN);
}

/*
 * Util(138): staff roll (CStaffRoll). The credits picture in surface 1
 * (1280x864, four columns of 320) scrolls up one line every 60 ms in the
 * left half of the screen over the picture of surface 2, as one strip
 * (the columns 860 lines apart); the top and bottom 64 lines fade into the
 * picture. 3272 steps, a click ends it.
 */
static void util_staff_roll(void)
{
	vm_timer_t timer = vm_timer_create();
	input_wait_until_up(INPUT_ACTIVATE);
	for (int t = 0; t <= 0xcc7; t++) {
		gfx_copy(0, 0, 640, 400, 2, 0, 0, SCREEN);
		for (int k = 0; k < 4; k++) {
			int top = 400 + k * 860 - t;
			int sy = 0, h = 864;
			if (top < 0) {
				sy = -top;
				h += top;
				top = 0;
			}
			if (top + h > 400)
				h = 400 - top;
			if (h > 0)
				gfx_copy_masked(k * 320, sy, 320, h, 1, 0, top, SCREEN, KEY);
		}
		for (int i = 0; i < 64; i++) {
			uint8_t a = 0xff - i * 4;
			gfx_blend(0, i, 640, 1, 2, 0, i, SCREEN, a);
			gfx_blend(0, 399 - i, 640, 1, 2, 0, 399 - i, SCREEN, a);
		}
		frame_wait(&timer, 60);
		if (input_down(INPUT_ACTIVATE)) {
			input_wait_until_up(INPUT_ACTIVATE);
			break;
		}
	}
}

/*
 * Util(1300, n): cross fade from the screen to surface 10, 15 ms a step;
 * the step comes from n and [DispEffect] IsPlay (0 / 1 / 2: slow to fast).
 */
static void util_fade(struct param_list *params)
{
	int n = vm_expr_param(params, 1);
	int k = 16;
	const char *play = config_ini_get("DispEffect", "IsPlay");
	if (play && atoi(play) == 1)
		k = 32;
	else if (play && atoi(play) == 2)
		k = 64;
	int d = (n * 3 / 15) * (256 / k);
	int step = d ? 256 / d : 255;
	if (step >= 256)
		step = 255;
	if (step < 1)
		step = 1;
	gfx_copy(0, 0, 640, 400, SCREEN, 0, 0, 11);
	vm_timer_t timer = vm_timer_create();
	for (int a = step; a < 256; a += step) {
		gfx_copy(0, 0, 640, 400, 11, 0, 0, SCREEN);
		gfx_blend(0, 0, 640, 400, BACK, 0, 0, SCREEN, a);
		frame_wait(&timer, 15);
	}
	gfx_copy(0, 0, 640, 400, BACK, 0, 0, SCREEN);
}

/*
 * Util(2, n[, color]) (AI5WIN.exe 0x4144e0 case 2 -> 0x414f20): cross fade
 * from the screen to surface 10, 15 ms a step. The step is 256 / n (n kept
 * in 1..256, at least 1), doubled when [DispEffect] IsPlay is 1. With a
 * third argument surface 10 is first filled with that color (0x425b10), so
 * Util(2,128,0xffffff) fades to white (the endings). START.MES uses
 * Util(2,64) for the ELF logo background (logobkm.mmo, then logobk.mmo).
 */
static void util_fade_to_back(struct param_list *params)
{
	int n = vm_expr_param(params, 1);
	if (n < 1)
		n = 1;
	if (n > 256)
		n = 256;
	int step = 256 / n;
	if (step < 1)
		step = 1;
	const char *play = config_ini_get("DispEffect", "IsPlay");
	if (play && atoi(play) == 1)
		step *= 2;
	if (params->nr_params > 2)
		gfx_fill(0, 0, 640, 400, BACK, vm_expr_param(params, 2));
	gfx_copy(0, 0, 640, 400, SCREEN, 0, 0, 11);
	vm_timer_t timer = vm_timer_create();
	for (int a = step; a < 256; a += step) {
		gfx_copy(0, 0, 640, 400, 11, 0, 0, SCREEN);
		gfx_blend(0, 0, 640, 400, BACK, 0, 0, SCREEN, a);
		frame_wait(&timer, 15);
	}
	gfx_copy(0, 0, 640, 400, BACK, 0, 0, SCREEN);
}

/*
 * Util(141) remembers the time (0x2138), Util(142) writes the minutes and
 * seconds since then as four digits into var4[18-21] (bytes 0x92-0x95),
 * at most 99:59 (the music room's play time).
 */
#define CLOCK_OFF 0x2138

static void util_clock(bool get)
{
	uint32_t now = vm_get_ticks();
	if (!get) {
		le_put32(memory_raw, CLOCK_OFF, now);
		return;
	}
	uint32_t t = now - le_get32(memory_raw, CLOCK_OFF);
	unsigned m = t / 60000, s = (t % 60000) / 1000;
	if (m > 99) {
		m = 99;
		s = 59;
	}
	memory_raw[0x92] = m / 10;
	memory_raw[0x93] = m % 10;
	memory_raw[0x94] = s / 10;
	memory_raw[0x95] = s % 10;
}

bool k8_util_effects(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 94:
	case 133:
		break;
	case 111: util_calendar(); break;
	case 127: util_panorama(params); break;
	case 129: util_jet_start(); break;
	case 130: jet.active = false; break;
	case 138: util_staff_roll(); break;
	case 141: util_clock(false); break;
	case 142: util_clock(true); break;
	case 2: util_fade_to_back(params); break;
	case 1300: util_fade(params); break;
	default: return false;
	}
	return true;
}
