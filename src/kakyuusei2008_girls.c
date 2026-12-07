/* Copyright (C) 2026 ai5-sdl2 contributors
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "nulib.h"
#include "nulib/little_endian.h"
#include "ai5/mes.h"

#include "cursor.h"
#include "game.h"
#include "gfx.h"
#include "input.h"
#include "memory.h"
#include "vm.h"
#include "vm_private.h"

/*
 * Kakyuusei (2008): the girls' memories (title menu), Util(1210), class
 * CGirls of AI5WIN.exe (vtable 0x47cf0c: init 0x42daa0, update 0x42dae0,
 * click 0x42de40, cancel 0x42de80, keys 0x42deb0 / 0x42df10 / 0x42df70 /
 * 0x42dfd0, enabled 0x42dba0, highlight 0x42e030, cursor 0x42e700).
 * GIRLS.MES draws the room with the girls whose route was cleared
 * (girlsk.mmo in surface 1, var4[2560-2572]), loads the highlighted pictures
 * (girlsk2.mmo, with the name labels) in surface 2 and the click areas
 * (girls.a6) at mpx_offset. The girl under the cursor is drawn from
 * surface 2, the one left from surface 1 (green = transparent).
 * Result in var16[13]: 1-13 a girl, 14 the poster (always), 15 cancel.
 */

#define SRC_OFF 1
#define SRC_ON  2
#define SCREEN  0
#define KEY     0x00ff00

struct a6_rect { uint16_t id, x1, y1, x2, y2; };

// enabled when this var4 byte is 1 (AI5WIN.exe 0x42dba0), 0 = always
static bool openall_on(void)
{
	const char *v = getenv("AI5_OPEN_ALL");
	return !v || *v != '0';
}

static const uint16_t girl_var4[15] = {
	0, 2560, 2561, 2562, 2563, 2564, 2572, 2565, 2566, 2567, 2568, 2569, 2570, 2571, 0
};

// AI5WIN.exe 0x42e030: dx, dy, w, h, sx, sy; the same pieces for both states
// except girls 8 and 13
struct piece { int16_t dx, dy, w, h, sx, sy; };
static const struct piece piece_on[14] = {
	[1]  = { 0x78,  0x60,  0x48, 0x58, 0x88,  0 },
	[2]  = { 0x100, 0x158, 0x58, 0x38, 0x120, 0x60 },
	[3]  = { 0xf8,  0xb0,  0x40, 0x58, 0xd0,  0 },
	[4]  = { 0x22c, 0xf0,  0x4c, 0x4c, 0x98,  0x60 },
	[5]  = { 0xa8,  0x120, 0x40, 0x38, 0x158, 0 },
	[6]  = { 0x1b0, 0x30,  0x40, 0x48, 0x58,  0x60 },
	[7]  = { 0x120, 0x120, 0x40, 0x58, 0x198, 0 },
	[8]  = { 0x1f0, 0xe0,  0x3c, 0x4c, 0xe4,  0x60 },
	[9]  = { 0x178, 0x130, 0x58, 0x50, 0,     0x60 },
	[10] = { 0x10,  0xa0,  0x48, 0x58, 0,     0 },
	[11] = { 0x78,  0xb8,  0x40, 0x50, 0x48,  0 },
	[12] = { 0x178, 0xb0,  0x48, 0x50, 0x110, 0 },
	[13] = { 0x18,  0x108, 0x60, 0x68, 0x178, 0x60 },
};
static const struct piece piece_off_8  = { 0x1f0, 0xd8,  0x3c, 0x58, 0xe4,  0x60 };
static const struct piece piece_off_13 = { 0,     0x108, 0x60, 0x68, 0x178, 0x60 };

static struct {
	struct a6_rect rect[24];
	unsigned nr_rects;
	int hover;
} girls;

static bool enabled(int id)
{
	if (id < 1 || id > 14)
		return false;
	// test: K8_DEBUG_GIRLS_ALL=1 shows every girl
	return !girl_var4[id] || memory_raw[0x80 + girl_var4[id]] == 1 || getenv("K8_DEBUG_GIRLS_ALL") || openall_on();
}

static void load_rects(void)
{
	girls.nr_rects = 0;
	size_t off = offsetof(struct memory, file_data) + mem_get_sysvar32(mes_sysvar32_mpx_offset);
	for (; off + 10 <= sizeof(struct memory) && girls.nr_rects < 24; off += 10) {
		uint16_t id = le_get16(memory_raw, off);
		if (id == 0xffff)
			break;
		girls.rect[girls.nr_rects++] = (struct a6_rect) {
			id, le_get16(memory_raw, off + 2), le_get16(memory_raw, off + 4),
			le_get16(memory_raw, off + 6), le_get16(memory_raw, off + 8)
		};
	}
}

static int hit(void)
{
	unsigned x, y;
	cursor_get_pos(&x, &y);
	for (unsigned i = 0; i < girls.nr_rects; i++) {
		struct a6_rect *r = &girls.rect[i];
		if (x >= r->x1 && x <= r->x2 && y >= r->y1 && y <= r->y2)
			return r->id;
	}
	return -1;
}

static void draw_girl(int id, bool on)
{
	if (id < 1 || id > 13 || !enabled(id))
		return;
	const struct piece *p = &piece_on[id];
	if (!on && id == 8)
		p = &piece_off_8;
	else if (!on && id == 13)
		p = &piece_off_13;
	gfx_copy_masked(p->sx, p->sy, p->w, p->h, on ? SRC_ON : SRC_OFF, p->dx, p->dy,
			SCREEN, KEY);
}

static void set_hover(int id)
{
	if (id == girls.hover)
		return;
	if (girls.hover != -1)
		draw_girl(girls.hover, false);
	girls.hover = id;
	if (id != -1)
		draw_girl(id, true);
}

// AI5WIN.exe 0x42e700
static void cursor_to(int id)
{
	for (unsigned i = 0; i < girls.nr_rects; i++) {
		struct a6_rect *r = &girls.rect[i];
		if (r->id == id) {
			cursor_set_pos((r->x1 + r->x2) / 2, (r->y1 + r->y2) / 2);
			return;
		}
	}
}

// AI5WIN.exe 0x42deb0 ...: the previous / next girl that can be picked
static void key_move(int dir)
{
	int id = girls.hover > 0 ? girls.hover : (dir < 0 ? 1 : 14);
	do {
		id += dir;
		if (id < 1)
			id = 14;
		else if (id > 14)
			id = 1;
	} while (!enabled(id));
	cursor_to(id);
	set_hover(id);
}

void k8_util_girls(struct param_list *params)
{
	(void)params;
	memset(&girls, 0, sizeof(girls));
	girls.hover = -1;
	load_rects();

	int result = 0;
	input_wait_until_up(INPUT_ACTIVATE);
	input_wait_until_up(INPUT_CANCEL);
	while (!result) {
		set_hover(hit());
		if (input_down(INPUT_ACTIVATE)) {
			input_wait_until_up(INPUT_ACTIVATE);
			int id = hit();
			if (enabled(id))
				result = id;
		} else if (input_down(INPUT_CANCEL)) {
			input_wait_until_up(INPUT_CANCEL);
			result = 15;
		} else if (input_down(INPUT_UP) || input_down(INPUT_LEFT)) {
			input_wait_until_up(input_down(INPUT_UP) ? INPUT_UP : INPUT_LEFT);
			key_move(-1);
		} else if (input_down(INPUT_DOWN) || input_down(INPUT_RIGHT)) {
			input_wait_until_up(input_down(INPUT_DOWN) ? INPUT_DOWN : INPUT_RIGHT);
			key_move(1);
		}
		vm_peek();
		vm_delay(16);
	}
	mem_set_var16(13, result);
	if (getenv("K8_DEBUG_MES"))
		NOTICE("girls -> %d", result);
}
