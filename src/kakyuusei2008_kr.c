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
#include <strings.h>

#include "nulib.h"

#include "gfx.h"
#include "gfx_private.h"
#include "encoding.h"

/*
 * Kakyuusei (2008): pictures the Korean patch left in Japanese, redrawn in
 * Korean when the game runs in Korean mode (patched in the surface right
 * after the script loaded the picture):
 *  - girlsk2.mmo: the 13 name signs ("麗子 の思い出") of the girls' room
 *  - music.gp8: the tape list shown before a page tab is clicked (the patch
 *    made the Korean pages in musicp1.gp8, the script loads it into surface 9)
 *  - the slot machine buttons (slotan.mmo, スタート / ストップ): see
 *    k8_kr_slot_buttons()
 */

static const struct sign { int x, y; const char *name; } signs[] = {
	{ 19, 4, "시즈카" }, { 86, 5, "마호코" }, { 149, 8, "레이코" }, { 219, 8, "미즈호" },
	{ 292, 4, "미나츠" }, { 359, 25, "료코" }, { 418, 38, "나나" },
	{ 9, 137, "아이" }, { 99, 100, "티나" }, { 158, 103, "마유미" }, { 237, 99, "미유키" },
	{ 323, 112, "미코" }, { 390, 104, "마키" },
};
#define SIGN_W 47
#define SIGN_H 28

// draws text (a few Hangul syllables; every glyph is one size wide, a space half)
static void sign_text(unsigned surf, int cx, int y, int size, const char *text)
{
	gfx_text_set_size(size, 0);
	int w = 0;
	for (const char *p = text; *p; ) {
		if (*p == ' ') { w += size / 2; p++; continue; }
		w += size;
		p++;
		while (((uint8_t)*p & 0xc0) == 0x80)
			p++;
	}
	int x = cx - w / 2;
	for (const char *p = text; *p; ) {
		if (*p == ' ') { x += size / 2; p++; continue; }
		uint32_t ch = 0;
		int n = ((uint8_t)*p >= 0xe0) ? 3 : ((uint8_t)*p >= 0xc0) ? 2 : 1;
		ch = n == 3 ? ((p[0] & 0x0f) << 12) | ((p[1] & 0x3f) << 6) | (p[2] & 0x3f)
			: n == 2 ? ((p[0] & 0x1f) << 6) | (p[1] & 0x3f) : (uint8_t)p[0];
		gfx_text_draw_glyph(x, y, surf, ch);
		x += size;
		p += n;
	}
}

static void patch_girls(unsigned surf)
{
	uint32_t bg, fg;
	gfx_text_get_colors(&bg, &fg);
	gfx_text_set_colors(0xf7f7f7, 0x202020);
	for (unsigned i = 0; i < sizeof(signs) / sizeof(signs[0]); i++) {
		const struct sign *s = &signs[i];
		gfx_fill(s->x - 1, s->y, SIGN_W + 2, SIGN_H, surf, 0xf7f7f7);
		sign_text(surf, s->x + SIGN_W / 2, s->y + 2, 13, s->name);
		sign_text(surf, s->x + SIGN_W / 2, s->y + 16, 10, "의 추억");
	}
	gfx_text_set_colors(bg, fg);
}

// called after System.function[9] loaded the picture `name` into surface dst
void k8_kr_picture(const char *name, unsigned dst)
{
	if (!text_encoding_is_cp949())
		return;
	char base[32];
	snprintf(base, sizeof(base), "%s", name);
	char *dot = strrchr(base, '.');
	if (dot)
		*dot = 0;
	if (!strcasecmp(base, "girlsk2")) {
		patch_girls(dst);
	} else if (!strcasecmp(base, "music")) {
		// page 1 of the Korean tape list (musicp1, surface 9) into the list
		// area of the base picture
		gfx_copy(0, 0, 224, 400, 9, 416, 0, dst);
	}
}

/*
 * Slot machine buttons. The slot picture (slot.mmo, in surface 0) already has
 * the Korean buttons "시작" / "정지", but the sheet the machine draws its
 * buttons from (slotan.mmo, surface 8: rows pushed 0 / lit 0x48 / normal 0x90,
 * 64x72 cells) has スタート / ストップ. The normal row is replaced by what the
 * screen shows; in the other rows the text area (the dark pixels of the
 * Japanese normal cell, grown by 2) takes the Korean pixels mapped to that
 * row's colors (a linear fit per channel over the pixels outside the text).
 */
#include <SDL.h>

static uint32_t px_get(SDL_Surface *s, int x, int y)
{
	uint8_t *p = (uint8_t *)s->pixels + y * s->pitch + x * s->format->BytesPerPixel;
	uint32_t v = 0;
	memcpy(&v, p, s->format->BytesPerPixel);
	return v;
}

static void px_set(SDL_Surface *s, int x, int y, uint32_t v)
{
	uint8_t *p = (uint8_t *)s->pixels + y * s->pitch + x * s->format->BytesPerPixel;
	memcpy(p, &v, s->format->BytesPerPixel);
}

#define CW 64
#define CH 72

static void fit(const int *x, const int *y, int n, float *a, float *b)
{
	double sx = 0, sy = 0, sxx = 0, sxy = 0;
	for (int i = 0; i < n; i++) {
		sx += x[i]; sy += y[i]; sxx += (double)x[i] * x[i]; sxy += (double)x[i] * y[i];
	}
	double d = n * sxx - sx * sx;
	if (n < 8 || d < 1e-6) {
		*a = 1; *b = 0;
		return;
	}
	*a = (n * sxy - sx * sy) / d;
	*b = (sy - *a * sx) / n;
}

static void patch_button(SDL_Surface *sheet, SDL_Surface *scr, int src_x, int scr_x)
{
	static const int rows[2] = { 0, 0x48 };
	SDL_PixelFormat *f = sheet->format;
	uint32_t jn[CW * CH];   // Japanese normal cell
	uint32_t ko[CW * CH];   // Korean normal cell (the screen)
	for (int y = 0; y < CH; y++) {
		for (int x = 0; x < CW; x++) {
			jn[y * CW + x] = px_get(sheet, src_x + x, 0x90 + y);
			ko[y * CW + x] = px_get(scr, scr_x + x, 216 + y);
		}
	}
	// text area of the Japanese normal cell: dark pixels, grown by 2
	static bool dark[CW * CH], text[CW * CH];
	for (int i = 0; i < CW * CH; i++) {
		uint8_t r, g, b;
		SDL_GetRGB(jn[i], f, &r, &g, &b);
		bool d = (r * 77 + g * 151 + b * 28) >> 8 < 90;
		// also every pixel where the Korean button differs from the Japanese one
		uint8_t kr_, kg_, kb_;
		SDL_GetRGB(ko[i], f, &kr_, &kg_, &kb_);
		if (abs((int)r - kr_) + abs((int)g - kg_) + abs((int)b - kb_) > 36)
			d = true;
		dark[i] = d;
	}
	for (int y = 0; y < CH; y++)
		for (int x = 0; x < CW; x++) {
			bool t = false;
			for (int dy = -2; dy <= 2 && !t; dy++)
				for (int dx = -2; dx <= 2 && !t; dx++) {
					int xx = x + dx, yy = y + dy;
					if (xx >= 0 && xx < CW && yy >= 0 && yy < CH && dark[yy * CW + xx])
						t = true;
				}
			text[y * CW + x] = t;
		}
	// only the middle band holds text (the dark rim of the button is not text)
	for (int y = 0; y < CH; y++)
		for (int x = 0; x < CW; x++)
			if (y < 12 || y > 60 || x < 3 || x > 61)
				text[y * CW + x] = false;
	for (int r = 0; r < 2; r++) {
		uint32_t jr[CW * CH];
		for (int y = 0; y < CH; y++)
			for (int x = 0; x < CW; x++)
				jr[y * CW + x] = px_get(sheet, src_x + x, rows[r] + y);
		float a[3], b[3];
		for (int c = 0; c < 3; c++) {
			static int xs[CW * CH], ys[CW * CH];
			int n = 0;
			for (int i = 0; i < CW * CH; i++) {
				if (text[i])
					continue;
				uint8_t p[3], q[3];
				SDL_GetRGB(jn[i], f, &p[0], &p[1], &p[2]);
				SDL_GetRGB(jr[i], f, &q[0], &q[1], &q[2]);
				xs[n] = p[c];
				ys[n++] = q[c];
			}
			fit(xs, ys, n, &a[c], &b[c]);
		}
		for (int y = 0; y < CH; y++)
			for (int x = 0; x < CW; x++) {
				if (!text[y * CW + x])
					continue;
				uint8_t p[3];
				SDL_GetRGB(ko[y * CW + x], f, &p[0], &p[1], &p[2]);
				int v[3];
				// the dark text itself stays dark in every state
				bool core = ((p[0] * 77 + p[1] * 151 + p[2] * 28) >> 8) < 110;
				for (int c = 0; c < 3; c++) {
					v[c] = core ? p[c] : (int)(a[c] * p[c] + b[c] + 0.5f);
					v[c] = v[c] < 0 ? 0 : v[c] > 255 ? 255 : v[c];
				}
				px_set(sheet, src_x + x, rows[r] + y, SDL_MapRGB(f, v[0], v[1], v[2]));
			}
	}
	for (int y = 0; y < CH; y++)
		for (int x = 0; x < CW; x++)
			px_set(sheet, src_x + x, 0x90 + y, ko[y * CW + x]);
}

// called when the slot machine starts (the screen holds the Korean buttons)
void k8_kr_slot_buttons(void)
{
	static bool done;
	if (done || !text_encoding_is_cp949())
		return;
	SDL_Surface *sheet = gfx_get_surface(8), *scr = gfx_get_surface(0);
	if (!sheet || !scr || sheet->format->BytesPerPixel != scr->format->BytesPerPixel)
		return;
	static const int src_x[4] = { 0, 0x40, 0x88, 0xc8 };
	static const int scr_x[4] = { 64, 200, 288, 368 };
	for (int i = 0; i < 4; i++)
		patch_button(sheet, scr, src_x[i], scr_x[i]);
	done = true;
}
