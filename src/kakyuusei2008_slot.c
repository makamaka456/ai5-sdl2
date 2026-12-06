/* Copyright (C) 2026 ai5-sdl2 contributors
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include <stdlib.h>
#include <stddef.h>
#include <string.h>

#include "nulib.h"
#include "nulib/little_endian.h"
#include "ai5/mes.h"

#include "audio.h"
#include "cursor.h"
#include "game.h"
#include "gfx.h"
#include "input.h"
#include "memory.h"
#include "vm.h"
#include "vm_private.h"

/*
 * Kakyuusei (2008): the slot machine of the game center, Util(1200), class
 * CSlot of AI5WIN.exe (vtable 0x47e198: init 0x440000, update 0x440380,
 * click 0x441160, keys 0x441630 / 0x441670 / 0x4416b0 / 0x441710).
 * SLOT.MES / SLOT2.MES prepare it:
 *   surface 2   slotan2.mmo, the reel digits 0-9 (72x128, 8 per row, rows
 *               129 pixels apart)
 *   surface 8   slotan.mmo, the buttons (64x72): start at x 0, the stops at
 *               x 0x40 / 0x88 / 0xc8; row y 0 = pushed, 0x48 = lit (a stop
 *               that was used), 0x90 = normal
 *   mpx_offset  slot.a6: the button rectangles (1 start, 2-4 stops)
 *   var4[10-12] the reel positions, written back at the end; the script
 *               pays out when the three are equal
 * Screen (surface 0): reels at (200,61) / (284,61) / (368,61), buttons at
 * (64,216), (200,216), (288,216), (368,216).
 *
 * Start: the reels spin one digit per frame, COMICAL.WAV plays. Each stop
 * button gives its reel the next stop order (1-3); a stopping reel waits
 * 2 frames more after every digit and stops once the wait is over
 * 10 x order frames: the first one at once, the second only on the digit of
 * the first, the third when the two others stand still or on the digit of
 * the first. The screen ends when all three stand still.
 */

#define SRC_DIGITS  2
#define SRC_BUTTONS 8
#define SCREEN      0
#define BTN_W       64
#define BTN_H       72
#define ROW_PUSHED  0
#define ROW_LIT     0x48
#define ROW_NORMAL  0x90
#define DIGIT_W     72
#define DIGIT_H     128
#define REEL_Y      61
#define BTN_Y       216

static const int reel_x[3] = { 200, 284, 368 };
static const int stop_src_x[3] = { 0x40, 0x88, 0xc8 };
static const int stop_x[3] = { 200, 288, 368 };

void k8_kr_slot_buttons(void);

struct a6_rect { uint16_t id, x1, y1, x2, y2; };

static struct {
	struct a6_rect rect[16];
	unsigned nr_rects;
	bool spinning;
	unsigned counter;
	uint8_t delay[3];
	int order[3], pos[3], timer[3];
	bool start_pushed, stop_pushed[3];
} slot;

static void load_rects(void)
{
	slot.nr_rects = 0;
	// System.function[8] loads data files into file_data
	size_t off = offsetof(struct memory, file_data) + mem_get_sysvar32(mes_sysvar32_mpx_offset);
	for (; off + 10 <= sizeof(struct memory) && slot.nr_rects < 16; off += 10) {
		uint16_t id = le_get16(memory_raw, off);
		if (id == 0xffff)
			break;
		slot.rect[slot.nr_rects++] = (struct a6_rect) {
			id, le_get16(memory_raw, off + 2), le_get16(memory_raw, off + 4),
			le_get16(memory_raw, off + 6), le_get16(memory_raw, off + 8)
		};
	}
}

static int hit(void)
{
	unsigned x, y;
	cursor_get_pos(&x, &y);
	for (unsigned i = 0; i < slot.nr_rects; i++) {
		struct a6_rect *r = &slot.rect[i];
		if (x >= r->x1 && x <= r->x2 && y >= r->y1 && y <= r->y2)
			return r->id;
	}
	return -1;
}

// AI5WIN.exe 0x441770: keys put the cursor on a button
static void cursor_to(int id)
{
	for (unsigned i = 0; i < slot.nr_rects; i++) {
		struct a6_rect *r = &slot.rect[i];
		if (r->id == id) {
			cursor_set_pos((r->x1 + r->x2) / 2, (r->y1 + r->y2) / 2);
			return;
		}
	}
}

static void draw_button(int src_x, int row, int dst_x)
{
	gfx_copy(src_x, row, BTN_W, BTN_H, SRC_BUTTONS, dst_x, BTN_Y, SCREEN);
}

static void draw_reels(void)
{
	for (int i = 0; i < 3; i++) {
		int p = slot.pos[i];
		gfx_copy((p & 7) * DIGIT_W, (p >> 3) * 129, DIGIT_W, DIGIT_H, SRC_DIGITS,
				reel_x[i], REEL_Y, SCREEN);
	}
}

// AI5WIN.exe 0x440380: one frame of a reel
static void reel_tick(int i)
{
	int j = i == 0 ? 1 : 0, k = i == 2 ? 1 : 2;
	if (slot.delay[i] == 0xff)
		return;
	if (slot.timer[i])
		slot.timer[i]--;
	if (slot.timer[i])
		return;
	if (++slot.pos[i] > 9)
		slot.pos[i] = 0;
	if (slot.order[i])
		slot.delay[i] += 2;
	if (slot.order[i] * 10 < slot.delay[i]) {
		if (slot.order[i] == 1
				|| (slot.order[i] == 3 && slot.delay[j] == 0xff && slot.delay[k] == 0xff)
				|| (slot.order[j] == 1 && slot.pos[i] == slot.pos[j])
				|| (slot.order[k] == 1 && slot.pos[i] == slot.pos[k])) {
			slot.delay[i] = 0xff;
			return;
		}
	}
	slot.timer[i] = slot.delay[i];
}

static bool button_held(void)
{
	return input_down(INPUT_ACTIVATE);
}

// buttons pushed with the mouse go back up when it is released
static void release_buttons(void)
{
	if (button_held())
		return;
	if (slot.start_pushed) {
		draw_button(0, ROW_NORMAL, 0x40);
		slot.start_pushed = false;
	}
	for (int i = 0; i < 3; i++) {
		if (slot.stop_pushed[i]) {
			draw_button(stop_src_x[i], ROW_LIT, stop_x[i]);
			slot.stop_pushed[i] = false;
		}
	}
}

// AI5WIN.exe 0x441160
static void click(int id)
{
	if (!slot.spinning) {
		if (id != 1)
			return;
		draw_button(0, ROW_PUSHED, 0x40);
		slot.start_pushed = true;
		memset(slot.order, 0, sizeof(slot.order));
		memset(slot.pos, 0, sizeof(slot.pos));
		slot.counter = 1;
		slot.spinning = true;
		audio_bgm_play("comical.wav", false);
		return;
	}
	if (id < 2 || id > 4)
		return;
	int i = id - 2;
	if (slot.order[i])
		return;
	draw_button(stop_src_x[i], ROW_PUSHED, stop_x[i]);
	slot.stop_pushed[i] = true;
	slot.order[i] = slot.counter++;
}

static void key_move(int dir)
{
	int h = hit();
	int id;
	if (!slot.spinning)
		id = 1;
	else if (dir == 0)
		id = 2;
	else if (dir < 0)
		id = h == 4 ? 3 : 2;
	else
		id = h == 2 ? 3 : h == 3 || h == 4 ? 4 : 2;
	cursor_to(id);
}

void k8_util_slot(struct param_list *params)
{
	(void)params;
	k8_kr_slot_buttons();
	memset(&slot, 0, sizeof(slot));
	load_rects();
	for (int i = 0; i < 3; i++) {
		slot.pos[i] = memory_raw[0x80 + 10 + i];
		draw_button(stop_src_x[i], ROW_NORMAL, stop_x[i]);
	}

	input_wait_until_up(INPUT_ACTIVATE);
	while (true) {
		if (button_held()) {
			click(hit());
		} else if (input_down(INPUT_UP) || input_down(INPUT_DOWN)) {
			bool up = input_down(INPUT_UP);
			input_wait_until_up(up ? INPUT_UP : INPUT_DOWN);
			key_move(0);
		} else if (input_down(INPUT_LEFT)) {
			input_wait_until_up(INPUT_LEFT);
			key_move(-1);
		} else if (input_down(INPUT_RIGHT)) {
			input_wait_until_up(INPUT_RIGHT);
			key_move(1);
		}
		if (slot.spinning) {
			for (int i = 0; i < 3; i++)
				reel_tick(i);
			draw_reels();
			if (slot.delay[0] == 0xff && slot.delay[1] == 0xff && slot.delay[2] == 0xff)
				break;
		}
		release_buttons();
		vm_peek();
		vm_delay(16);
	}
	// AI5WIN.exe 0x441840: wait for the button to be released
	while (button_held()) {
		vm_peek();
		vm_delay(16);
	}
	release_buttons();
	for (int i = 0; i < 3; i++)
		memory_raw[0x80 + 10 + i] = slot.pos[i];
	if (getenv("K8_DEBUG_SLOT"))
		NOTICE("slot: %d %d %d", slot.pos[0], slot.pos[1], slot.pos[2]);
}
