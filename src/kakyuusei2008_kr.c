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
 *  - the town mini map: the place names under the highlighted buildings
 *    (smp1koma.mmo and its time of day variants): patch_places()
 *  - the school mini map signs (smp2koma.mmo): patch_school()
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

/*
 * The town mini map (smp1koma.mmo / smp1k_2.mmo / smp1k_3.mmo, the same 36
 * cells in three times of day): every place that is highlighted has its name
 * on a dark bar under it, written in Japanese. The bar (bx..) is the old one;
 * it is painted over with a bar of the same color and the Korean name is
 * written in it, a little wider if the name needs it but inside the cell
 * piece (mx..). Names follow the Korean patch's town map (Utsuki, "-ne jip").
 */
static const struct place {
	const char *name;
	short bx0, by0, bx1, by1;
	short mx0, my0, mx1, my1;
} places[] = {
	{ "스타시어", 0, 64, 80, 80, 0, 0, 80, 80 },
	{ "스타쉽", 168, 63, 255, 80, 168, 0, 256, 80 },
	{ "가든 수영장", 336, 88, 504, 104, 336, 0, 576, 104 },
	{ "우츠키 아동공원", 674, 75, 784, 95, 672, 0, 784, 96 },
	{ "도저비스트", 0, 239, 104, 256, 0, 168, 104, 256 },
	{ "해피 스트라이크", 168, 237, 280, 256, 168, 168, 280, 256 },
	{ "러브러브", 338, 260, 432, 280, 336, 168, 432, 280 },
	{ "레이코네 집", 504, 251, 576, 271, 504, 168, 576, 272 },
	{ "강호앞 가게", 674, 217, 722, 235, 672, 168, 728, 240 },
	{ "라이징 맨션", 0, 431, 128, 448, 0, 336, 128, 448 },
	{ "미라클 극장", 168, 395, 240, 415, 168, 336, 240, 416 },
	{ "우츠키역", 336, 401, 440, 421, 336, 336, 440, 424 },
	{ "카트레아", 504, 385, 568, 405, 504, 336, 568, 408 },
	{ "유비키리 신사", 674, 447, 763, 464, 672, 336, 768, 464 },
	{ "아이네 집", 4, 549, 52, 567, 0, 504, 56, 568 },
	{ "신지네 집", 168, 551, 235, 568, 168, 504, 240, 568 },
	{ "마호코네 집", 336, 544, 407, 564, 336, 504, 408, 568 },
	{ "괴상한 지지의 가게", 504, 553, 616, 573, 504, 504, 616, 576 },
	{ "우츠키 도서관", 676, 575, 764, 592, 672, 504, 768, 592 },
	{ "마유미네 집", 0, 717, 74, 736, 0, 672, 80, 736 },
	{ "미즈호네 집", 168, 717, 232, 736, 168, 672, 232, 736 },
	{ "하루히코네 집", 372, 743, 472, 760, 336, 672, 472, 760 },
	{ "우츠키 학원", 506, 771, 614, 791, 504, 672, 616, 792 },
	{ "세계제일공원", 678, 783, 816, 800, 672, 672, 816, 800 },
	{ "나나네 집", 0, 877, 72, 896, 0, 840, 72, 896 },
	{ "미노루네 집", 168, 890, 222, 910, 168, 840, 224, 912 },
	{ "료코네 집", 336, 887, 400, 904, 336, 840, 400, 904 },
	{ "우츠키 고교 기숙사", 504, 909, 600, 928, 504, 840, 600, 928 },
	{ "괴상한 바바의 가게", 672, 915, 768, 935, 672, 840, 768, 936 },
	{ "대중소 잡화점", 0, 1086, 64, 1104, 0, 1008, 64, 1104 },
	{ "지장 보살", 168, 1053, 240, 1072, 168, 1008, 240, 1072 },
	{ "도게자", 336, 1057, 416, 1077, 336, 1008, 416, 1080 },
	{ "우츠키 미술관", 510, 1074, 605, 1090, 504, 1008, 608, 1096 },
	{ "우츠키 종합병원", 672, 1079, 784, 1096, 672, 1008, 784, 1096 },
	{ "서서읽는 아가씨", 0, 1227, 88, 1247, 0, 1176, 88, 1248 },
	{ "스피드 약국", 168, 1227, 232, 1247, 168, 1176, 232, 1248 },
	{ "미유키네 집", 511, 48, 576, 64, 336, 0, 576, 104 },
};
#define PLACE_BAR 0x1e0000   // (0,0,30) in the order gfx_fill takes

static int text_w(const char *text, int size)
{
	int w = 0;
	for (const char *p = text; *p; ) {
		if (*p == ' ') { w += size / 2; p++; continue; }
		w += size;
		p++;
		while (((uint8_t)*p & 0xc0) == 0x80)
			p++;
	}
	return w;
}

static void patch_places(unsigned surf)
{
	uint32_t bg, fg;
	gfx_text_get_colors(&bg, &fg);
	gfx_text_set_colors(PLACE_BAR, 0xe6d2cd);
	for (unsigned i = 0; i < sizeof(places) / sizeof(places[0]); i++) {
		const struct place *pl = &places[i];
		int size = 12;
		while (size > 9 && text_w(pl->name, size) + 8 > pl->mx1 - pl->mx0 - 2)
			size--;
		int w = text_w(pl->name, size) + 8;
		int cx = (pl->bx0 + pl->bx1) / 2;
		int x0 = pl->bx0, x1 = pl->bx1;
		if (cx - w / 2 < x0)
			x0 = cx - w / 2;
		if (x0 + w > x1)
			x1 = x0 + w;
		if (x0 < pl->mx0 + 1)
			x0 = pl->mx0 + 1;
		if (x1 > pl->mx1 - 1)
			x1 = pl->mx1 - 1;
		gfx_fill(x0, pl->by0, x1 - x0, pl->by1 - pl->by0, surf, PLACE_BAR);
		sign_text(surf, (x0 + x1) / 2, (pl->by0 + pl->by1) / 2 - size / 2 - 1, size, pl->name);
	}
	gfx_text_set_colors(bg, fg);
}

/*
 * The school mini map (smp2koma.mmo, one big sheet of the floors): the
 * Japanese signs on it (toilets, roof, the rooms, the schoolyard) and the
 * hint "行きたい場所を選んでね". Each sign is a plate (or a dark bar for the
 * hint) at a fixed place; the plate is filled with its own color and the
 * Korean name written in it. Colors are in the order gfx_fill takes (0xBBGGRR).
 * The names follow the Korean patch's school map.
 */
static const struct sign_k {
	const char *name;
	short x0, y0, x1, y1;
	uint32_t fill, text;
} school_signs[] = {
	{ "남자 화장실", 282, 441, 336, 459, 0xfcf1da, 0x281e1e },
	{ "남자 화장실", 282, 541, 336, 559, 0xfcf1da, 0x281e1e },
	{ "남자 화장실", 282, 633, 336, 651, 0xfcf1da, 0x281e1e },
	{ "남자 화장실", 282, 733, 336, 751, 0xfcf1da, 0x281e1e },
	{ "남자 화장실", 282, 825, 336, 843, 0xfcf1da, 0x281e1e },
	{ "여자 화장실", 306, 488, 360, 506, 0xfcf1da, 0x281e1e },
	{ "여자 화장실", 306, 588, 360, 606, 0xfcf1da, 0x281e1e },
	{ "여자 화장실", 306, 680, 360, 698, 0xfcf1da, 0x281e1e },
	{ "여자 화장실", 306, 780, 360, 798, 0xfcf1da, 0x281e1e },
	{ "여자 화장실", 306, 872, 360, 890, 0xfcf1da, 0x281e1e },
	{ "옥상", 68, 916, 118, 933, 0xf2f3f2, 0x281e1e },
	{ "옥상", 311, 916, 361, 933, 0xf2f3f2, 0x281e1e },
	{ "옥상", 553, 916, 603, 933, 0xf2f3f2, 0x281e1e },
	{ "음악실", 476, 966, 525, 987, 0xfcf1da, 0x281e1e },
	{ "교장실", 162, 1018, 209, 1037, 0xfcf1da, 0x281e1e },
	{ "운동장", 216, 1082, 266, 1098, 0xfcf1da, 0x281e1e },
	{ "교무실", 73, 1114, 122, 1136, 0xe9e9dc, 0x281e1e },
	{ "미술실", 457, 1157, 507, 1178, 0xe9e9dc, 0x281e1e },
	{ "양호실", 242, 1211, 292, 1231, 0xe9e9dc, 0x281e1e },
	{ "방송실", 8, 1258, 57, 1278, 0xfcf1da, 0x281e1e },
	{ "시청각실", 260, 1304, 309, 1326, 0xfcf1da, 0x281e1e },
	{ "창고", 92, 1348, 142, 1371, 0xfcf1da, 0x281e1e },
	{ "가고 싶은 곳을 골라 줘", 350, 1076, 546, 1096, 0x174114, 0xebf0eb },
};

static void patch_school(unsigned surf)
{
	uint32_t bg, fg;
	gfx_text_get_colors(&bg, &fg);
	for (unsigned i = 0; i < sizeof(school_signs) / sizeof(school_signs[0]); i++) {
		const struct sign_k *k = &school_signs[i];
		int size = 12;
		while (size > 9 && text_w(k->name, size) + 4 > k->x1 - k->x0)
			size--;
		gfx_fill(k->x0, k->y0, k->x1 - k->x0, k->y1 - k->y0, surf, k->fill);
		gfx_text_set_colors(k->fill, k->text);
		sign_text(surf, (k->x0 + k->x1) / 2, (k->y0 + k->y1) / 2 - size / 2 - 1, size, k->name);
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
	} else if (!strcasecmp(base, "smp1koma") || !strcasecmp(base, "smp1k_2")
			|| !strcasecmp(base, "smp1k_3")) {
		patch_places(dst);
	} else if (!strcasecmp(base, "smp2koma")) {
		patch_school(dst);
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
