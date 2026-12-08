/* Copyright (C) 2026 ai5-sdl2 contributors
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include <string.h>

#include "nulib.h"
#include "nulib/little_endian.h"
#include "ai5/arc.h"
#include "ai5/cg.h"

#include "asset.h"
#include "cursor.h"
#include "game.h"
#include "gfx.h"
#include "input.h"
#include "memory.h"
#include "vm.h"
#include "vm_private.h"

/*
 * Kakyuusei (2008): the title menu, Util(1000), class CTitle of AI5WIN.exe
 * (vtable 0x47e2c8: prepare 0x4436a0, init 0x443d10, hover 0x443dd0,
 * click 0x443e60, cancel 0x443f90, up 0x443490, down 0x443670; the loop of
 * every such screen is 0x43fd80).
 *
 * Pictures: LOGOBKC.mmo (background) in surface 1, menu.mmo (672x1024, all
 * buttons in their normal and highlighted state, the digits of the save
 * dates) in surface 9; the menu is drawn on surface 0 (640x400).
 *
 * Buttons (data.arc menu*.a6): 1 continue, 2 new game, 3 change the name,
 * 4 girls, 5 music. Which set is shown depends on
 *   saves:   a save slot has a date (System.var16[150 + 3*slot] != 0)
 *   cleared: var4[2560..2572] has a non-zero byte, or AI5_OPEN_ALL is on
 * "Continue" switches to the slot list (menu6.a6, six slots); right click
 * goes back.
 * Result: var16[21] = button (1 = load), var16[18] = slot (0..5) for a load.
 */

bool k8_take_title_only_date(void);

#define SRC_BG   1
#define SRC_MENU 9
#define SCREEN   0
#define BTN_X    152
#define BTN_W    336
#define KEY      0x00ff00

struct a6_rect { uint16_t id, x1, y1, x2, y2; };

static struct {
	bool saves, cleared, slots;
	struct a6_rect rect[8];
	unsigned nr_rects;
	int hover;
	bool done;
} title;

static void load_mmo(const char *name, unsigned surface)
{
	struct cg *cg = asset_cg_load(name);
	if (!cg) {
		WARNING("kakyuusei2008: \"%s\" not found", name);
		return;
	}
	cg->metrics.x = 0;
	cg->metrics.y = 0;
	gfx_draw_cg(surface, cg);
	cg_free(cg);
}

static void load_a6(const char *name)
{
	title.nr_rects = 0;
	struct archive_data *d = asset_data_load(name);
	if (!d) {
		WARNING("kakyuusei2008: \"%s\" not found", name);
		return;
	}
	for (size_t off = 0; off + 10 <= d->size && title.nr_rects < 8; off += 10) {
		uint16_t id = le_get16(d->data, off);
		if (id == 0xffff)
			break;
		title.rect[title.nr_rects++] = (struct a6_rect) {
			id, le_get16(d->data, off + 2), le_get16(d->data, off + 4),
			le_get16(d->data, off + 6), le_get16(d->data, off + 8)
		};
	}
	archive_data_release(d);
}

static uint16_t slot_value(unsigned slot, unsigned i)
{
	return mem_get_sysvar16(150 + slot * 3 + i);
}

static void copy_key(int dx, int dy, int w, int h, int sx, int sy)
{
	gfx_copy_masked(sx, sy, w, h, SRC_MENU, dx, dy, SRC_MENU, KEY);
}

// AI5WIN.exe 0x4436a0: the in-game date and time of each slot, drawn twice
// into the slot buttons of menu.mmo (normal at y-0x130, highlighted at y)
static void draw_slot_dates(void)
{
	for (unsigned slot = 0; slot < 6; slot++) {
		unsigned ys[2] = { 0x240 + slot * 0x30 - 0x130, 0x240 + slot * 0x30 };
		unsigned md = slot_value(slot, 0), hm = slot_value(slot, 1), wd = slot_value(slot, 2);
		unsigned month = md / 100, day = md % 100, hour = hm / 100, min = hm % 100;
		for (unsigned k = 0; k < 2; k++) {
			int y = ys[k];
			if (!month) {
				// "no record"
				copy_key(0x180, y, 0xf0, 0x20, 0, 0x300);
				continue;
			}
			title.saves = true;
			if (month > 12)
				month -= 12;
			if (month > 9)
				copy_key(0x168, y, 0x10, 0x20, (month / 10) * 0x10, 0x2c0);
			copy_key(0x178, y, 0x10, 0x20, (month % 10) * 0x10, 0x2c0);
			copy_key(0x188, y, 0x18, 0x20, 0xa0, 0x2c0); // month
			if (day > 9)
				copy_key(0x1a0, y, 0x10, 0x20, (day / 10) * 0x10, 0x2c0);
			copy_key(0x1b0, y, 0x10, 0x20, (day % 10) * 0x10, 0x2c0);
			copy_key(0x1c0, y, 0x18, 0x20, 0xb8, 0x2c0); // day
			copy_key(0x1d8, y, 0x28, 0x20, (wd % 7) * 0x28, 0x2e0); // weekday
			copy_key(0x200, y, 0x30, 0x20, hour < 12 ? 0x100 : 0xd0, 0x2c0); // AM/PM
			unsigned h12 = hour > 12 ? hour - 12 : hour;
			if (h12 > 9)
				copy_key(0x230, y, 0x10, 0x20, (h12 / 10) * 0x10, 0x2c0);
			copy_key(0x240, y, 0x10, 0x20, (h12 % 10) * 0x10, 0x2c0);
			copy_key(0x250, y, 8, 0x20, 0x130, 0x2c0); // ':'
			copy_key(600, y, 0x10, 0x20, (min / 10) * 0x10, 0x2c0);
			copy_key(0x268, y, 0x10, 0x20, (min % 10) * 0x10, 0x2c0);
		}
	}
}

// AI5WIN.exe 0x4442b0: background + the button block
static void draw_menu(void)
{
	gfx_copy(0, 0, 640, 400, SRC_BG, 0, 0, SCREEN);
	if (title.slots)
		gfx_copy(0x150, 0x100, BTN_W, 0x130, SRC_MENU, BTN_X, 0x30, SCREEN);
	else if (title.saves && title.cleared)
		gfx_copy(0, 0x1c0, BTN_W, 0x100, SRC_MENU, BTN_X, 0x48, SCREEN);
	else if (title.saves)
		gfx_copy(0, 0x80, BTN_W, 0xa0, SRC_MENU, BTN_X, 0x78, SCREEN);
	else if (title.cleared)
		gfx_copy(0, 0x360, BTN_W, 0xa0, SRC_MENU, BTN_X, 0x78, SCREEN);
	else
		gfx_copy(0, 0, BTN_W, 0x40, SRC_MENU, BTN_X, 0xa8, SCREEN);
	title.hover = -1;
}

// AI5WIN.exe 0x444650: a button in its normal (on = false) or highlighted state
static void draw_button(int id, bool on)
{
	if (id < 0)
		return;
	int dy, sx = 0, sy, h = 0x30;
	if (title.slots) {
		if (!slot_value(id - 1, 0))
			on = false;
		dy = id * 0x30 + 8;
		sx = 0x150;
		sy = id * 0x30 + (on ? 0x130 : 0) + 0xd8;
	} else if (title.saves && title.cleared) {
		if (id == 6)
			return;
		dy = (id - 1) * 0x30 + 0x50;
		sx = on ? 0x150 : 0;
		sy = (id - 1) * 0x30 + (on ? 8 : 0x1c8);
	} else if (title.saves) {
		switch (id) {
		case 1: dy = 0x78; h = 0x38; sy = on ? 0x120 : 0x80; break;
		case 2: dy = 0xb0; sy = on ? 0x158 : 0xb8; break;
		case 3: dy = 0xe0; sy = on ? 0x188 : 0xe8; break;
		default: return;
		}
	} else if (title.cleared) {
		switch (id) {
		case 2: dy = 0x80; sy = 0x368; break;
		case 4: dy = 0xb0; sy = 0x398; break;
		case 5: dy = 0xe0; sy = 0x3c8; break;
		default: return;
		}
		sx = on ? 0x150 : 0;
	} else {
		if (id != 2)
			return;
		dy = 0xa8;
		h = 0x40;
		sy = on ? 0x40 : 0;
	}
	gfx_copy(sx, sy, BTN_W, h, SRC_MENU, BTN_X, dy, SCREEN);
}

// AI5WIN.exe 0x443d10
static void title_init(void)
{
	const char *a6;
	if (title.slots)
		a6 = "menu6.a6";
	else if (title.saves)
		a6 = title.cleared ? "menu5.a6" : "menu3.a6";
	else
		a6 = title.cleared ? "menu3_2.a6" : "menu1.a6";
	load_a6(a6);
	draw_menu();
}

static int hit(unsigned x, unsigned y)
{
	for (unsigned i = 0; i < title.nr_rects; i++) {
		struct a6_rect *r = &title.rect[i];
		if (x >= r->x1 && x <= r->x2 && y >= r->y1 && y <= r->y2)
			return r->id;
	}
	return -1;
}

static void set_hover(int id)
{
	if (id == title.hover)
		return;
	draw_button(title.hover, false);
	title.hover = id;
	draw_button(title.hover, true);
}

static void select_button(int id)
{
	if (id < 0)
		return;
	if (!title.slots) {
		if (id == 1) {
			title.slots = true;
			title_init();
			return;
		}
		mem_set_var16(21, id);
		mem_set_var16(18, 0);
		title.done = true;
		return;
	}
	if (slot_value(id - 1, 0)) {
		mem_set_var16(21, 1);
		mem_set_var16(18, id - 1);
		title.done = true;
	}
}

// keyboard: move to the previous / next button and put the cursor on it
static void move_hover(int dir)
{
	if (!title.nr_rects)
		return;
	int cur = -1;
	for (unsigned i = 0; i < title.nr_rects; i++) {
		if (title.rect[i].id == title.hover)
			cur = i;
	}
	int n = title.nr_rects;
	int next = cur < 0 ? (dir > 0 ? 0 : n - 1) : (cur + dir + n) % n;
	struct a6_rect *r = &title.rect[next];
	cursor_set_pos((r->x1 + r->x2) / 2, (r->y1 + r->y2) / 2);
	set_hover(r->id);
}

void k8_title_menu(struct param_list *params)
{
	memset(&title, 0, sizeof(title));
	// the launcher setting shows the gallery buttons; no flag is written
	title.cleared = openall_enabled();
	for (unsigned i = 2560; i <= 2572; i++) {
		if (mem_get_var4(i))
			title.cleared = true;
	}
	if (k8_take_title_only_date()) {
		// see kakyuusei2008.c: slot 1 has no save after all
		for (unsigned i = 0; i < 3; i++)
			mem_set_sysvar16(150 + i, 0);
	}
	load_mmo("LOGOBKC.mmo", SRC_BG);
	load_mmo("menu.mmo", SRC_MENU);
	draw_slot_dates();
	title_init();

	input_wait_until_up(INPUT_ACTIVATE);
	input_wait_until_up(INPUT_CANCEL);
	while (!title.done) {
		unsigned x, y;
		cursor_get_pos(&x, &y);
		set_hover(hit(x, y));
		if (input_down(INPUT_ACTIVATE)) {
			input_wait_until_up(INPUT_ACTIVATE);
			cursor_get_pos(&x, &y);
			select_button(hit(x, y));
		} else if (input_down(INPUT_CANCEL)) {
			input_wait_until_up(INPUT_CANCEL);
			if (title.slots) {
				title.slots = false;
				title_init();
			}
		} else if (input_down(INPUT_UP)) {
			input_wait_until_up(INPUT_UP);
			move_hover(-1);
		} else if (input_down(INPUT_DOWN)) {
			input_wait_until_up(INPUT_DOWN);
			move_hover(1);
		}
		vm_peek();
		vm_delay(16);
	}
}
