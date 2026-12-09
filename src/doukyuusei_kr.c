/* Copyright (C) 2026 ai5-sdl2 contributors
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <strings.h>

#include "nulib.h"

#include "gfx.h"
#include "gfx_private.h"
#include "encoding.h"

/*
 * Doukyuusei (1): the Korean patch left the three mini maps in Japanese
 * (smp_f = the school floors, smp_s = the houses, smp_y = the shops and the
 * station): the hint at the bottom of each picture ("行きたい場所をクリック
 * して下さい") and the name bubbles that pop up when the mouse is over a
 * place (smp_fp / smp_sp / smp_yp, 135x39 cells; the rectangles below are the
 * white inside of each bubble). Both are drawn again in Korean right after
 * the script loaded the picture (Korean mode only). The names follow the
 * Korean patch's script (Senpu, Yabuki, Toa..., "-ne jip") and a Korean
 * walkthrough of the maps.
 */

struct bubble {
	const char *name;
	short x0, y0, x1, y1;
};

static const struct bubble bubbles_sp[] = {
	{ "공사 현장", 281, 162, 400, 185 },
	{ "건너편 집", 414, 162, 533, 185 },
	{ "우리 집", 6, 209, 125, 232 },
	{ "센푸 학원", 149, 209, 268, 232 },
	{ "센푸역", 285, 209, 404, 232 },
	{ "찻집", 414, 202, 533, 225 },
	{ "약국", 550, 202, 669, 225 },
	{ "꽃집", 6, 242, 125, 265 },
	{ "러브호텔", 142, 242, 261, 265 },
	{ "작은 공원", 278, 249, 397, 272 },
	{ "후지타 제작소", 421, 242, 540, 265 },
	{ "토와타리 의원", 550, 242, 669, 265 },
	{ "마이네 집", 6, 282, 125, 305 },
	{ "사토미네 집", 149, 289, 268, 312 },
	{ "미사네 집", 285, 282, 404, 305 },
	{ "미호네 집", 414, 282, 533, 305 },
	{ "쿠루미네 집", 557, 282, 676, 305 },
	{ "카즈야네 집", 13, 322, 132, 345 },
	{ "켄지네 집", 142, 322, 261, 345 },
	{ "마타로네 집", 285, 322, 404, 345 },
	{ "부티크", 414, 322, 533, 345 },
	{ "레이코네 집", 550, 322, 669, 345 },
	{ "치하루네 집", 6, 362, 125, 385 },
	{ "4차원의 집(+)", 142, 369, 261, 392 },
	{ "4차원의 집(-)", 278, 369, 397, 392 },
	{ "점쟁이 할망구 집", 421, 362, 540, 385 },
	{ "영매사의 집", 553, 362, 672, 385 },
	{ "아이하라 건설", 13, 402, 132, 425 },
	{ "아이하라 건설 주차장", 145, 402, 264, 425 },
	{ "고약한 할망구 집", 278, 402, 397, 425 },
	{ "퀴즈 타로의 집", 414, 409, 533, 432 },
	{ "퀴즈 지로의 집", 550, 402, 669, 425 },
	{ "퀴즈 사부로의 집", 6, 442, 125, 465 },
	{ "퀴즈 시로의 집", 142, 442, 261, 465 },
	{ "퀴즈 고로의 집", 279, 442, 398, 465 },
	{ "건설 현장", 414, 442, 533, 465 },
	{ "공터", 554, 442, 673, 465 },
};

static const struct bubble bubbles_fp[] = {
	{ "운동장으로", 9, 22, 128, 45 },
	{ "2층으로", 9, 62, 128, 85 },
	{ "3층으로", 9, 102, 128, 125 },
	{ "4층으로", 9, 142, 128, 165 },
	{ "옥상으로", 9, 182, 128, 205 },
	{ "3층으로", 9, 229, 128, 252 },
	{ "2층으로", 9, 269, 128, 292 },
	{ "1층으로", 9, 309, 128, 332 },
	{ "1학년 A반", 13, 349, 132, 372 },
	{ "2학년 A반", 13, 389, 132, 412 },
	{ "3학년 A반", 13, 429, 132, 452 },
	{ "3학년 C반", 149, 29, 268, 52 },
	{ "방송 스튜디오", 149, 69, 268, 92 },
	{ "1학년 B반", 142, 109, 261, 132 },
	{ "2학년 B반", 142, 149, 261, 172 },
	{ "3학년 B반", 142, 189, 261, 212 },
	{ "3학년 D반", 142, 229, 261, 252 },
	{ "보건실", 149, 262, 268, 285 },
	{ "용구실", 149, 302, 268, 325 },
	{ "방송실", 149, 342, 268, 365 },
	{ "미술실", 149, 382, 268, 405 },
	{ "남자 화장실", 149, 422, 268, 445 },
	{ "여자 화장실", 285, 22, 404, 45 },
	{ "1학년 C반", 278, 62, 397, 85 },
	{ "2학년 C반", 278, 102, 397, 125 },
	{ "교무실", 278, 142, 397, 165 },
	{ "음악실", 278, 182, 397, 205 },
};

static const struct bubble bubbles_yp[] = {
	{ "캣츠 아이", 6, 94, 125, 117 },
	{ "놀이공원", 149, 101, 268, 124 },
	{ "나츠코 아파트", 285, 94, 404, 117 },
	{ "매표소", 13, 134, 132, 157 },
	{ "바", 142, 134, 261, 157 },
	{ "영화관", 285, 134, 404, 157 },
	{ "야부키 레지던스", 6, 174, 125, 197 },
	{ "야부키 공원", 149, 181, 268, 204 },
	{ "야부키초 역", 13, 214, 132, 237 },
	{ "불고기집", 142, 214, 261, 237 },
};

// the 15 bit color format of this game's text and fills (gfx_decode_bgr555:
// red in the high bits)
#define BGR555(r, g, b) ((((r) >> 3) << 10) | (((g) >> 3) << 5) | ((b) >> 3))

// digits and Latin letters are about 0.6 of a Hangul glyph wide
static int ascii_w(int size)
{
	return size * 6 / 10;
}

static int text_w(const char *text, int size)
{
	int w = 0;
	for (const char *p = text; *p; ) {
		if (*p == ' ') { w += size / 2; p++; continue; }
		if ((uint8_t)*p < 0x80) { w += ascii_w(size); p++; continue; }
		w += size;
		p++;
		while (((uint8_t)*p & 0xc0) == 0x80)
			p++;
	}
	return w;
}

// draws the text (UTF-8, Hangul and ASCII) centered at cx, top at y; bold
// draws it twice, one pixel apart
static void draw_text(unsigned surf, int cx, int y, int size, const char *text, bool bold)
{
	gfx_text_set_size(size, 0);
	int x = cx - text_w(text, size) / 2;
	for (const char *p = text; *p; ) {
		if (*p == ' ') { x += size / 2; p++; continue; }
		uint32_t ch;
		int n = ((uint8_t)*p >= 0xe0) ? 3 : ((uint8_t)*p >= 0xc0) ? 2 : 1;
		ch = n == 3 ? ((p[0] & 0x0f) << 12) | ((p[1] & 0x3f) << 6) | (p[2] & 0x3f)
			: n == 2 ? ((p[0] & 0x1f) << 6) | (p[1] & 0x3f) : (uint8_t)p[0];
		gfx_text_draw_glyph(x, y, surf, ch);
		if (bold)
			gfx_text_draw_glyph(x + 1, y, surf, ch);
		x += n == 1 ? ascii_w(size) : size;
		p += n;
	}
}

static void fill_rgb(unsigned surf, int x, int y, int w, int h, uint8_t r, uint8_t g, uint8_t b)
{
	SDL_Surface *s = gfx_get_surface(surf);
	for (int j = y; j < y + h; j++) {
		uint8_t *p = (uint8_t *)s->pixels + j * s->pitch + x * 3;
		for (int i = 0; i < w; i++, p += 3) {
			p[0] = r; p[1] = g; p[2] = b;
		}
	}
	gfx_dirty(surf, x, y, w, h);
}

static void patch_bubbles(unsigned surf, const struct bubble *list, unsigned n)
{
	uint32_t bg, fg;
	gfx_text_get_colors(&bg, &fg);
	gfx_text_set_colors(BGR555(248, 248, 248), BGR555(248, 72, 8));
	for (unsigned i = 0; i < n; i++) {
		const struct bubble *b = &list[i];
		int w = b->x1 - b->x0, h = b->y1 - b->y0;
		fill_rgb(surf, b->x0, b->y0, w, h, 248, 248, 248);
		int size = 15;
		while (size > 9 && text_w(b->name, size) + 6 > w)
			size--;
		draw_text(surf, (b->x0 + b->x1) / 2, (b->y0 + b->y1) / 2 - size / 2 - 1, size, b->name, true);
	}
	gfx_text_set_colors(bg, fg);
}

/*
 * The hint under the maps: a band of the picture's blue gradient (it only
 * changes along x) with the yellow text and its dark outline. The band is
 * filled with the gradient measured at its two ends, then the Korean hint is
 * written (the outline comes from the text drawing: the "background" color).
 */
#define HINT_X0 146
#define HINT_X1 494
#define HINT_Y0 446
#define HINT_Y1 480

static void patch_hint(unsigned surf)
{
	SDL_Surface *s = gfx_get_surface(surf);
	if (s->w < HINT_X1 || s->h < HINT_Y1)
		return;
	for (int y = HINT_Y0; y < HINT_Y1; y++) {
		uint8_t *row = (uint8_t *)s->pixels + y * s->pitch;
		const uint8_t *l = row + (HINT_X0 - 6) * 3, *r = row + (HINT_X1 + 6) * 3;
		for (int x = HINT_X0; x < HINT_X1; x++) {
			int t = x - HINT_X0, span = HINT_X1 - HINT_X0;
			uint8_t *p = row + x * 3;
			for (int c = 0; c < 3; c++)
				p[c] = l[c] + (r[c] - l[c]) * t / span;
		}
	}
	gfx_dirty(surf, HINT_X0, HINT_Y0, HINT_X1 - HINT_X0, HINT_Y1 - HINT_Y0);
	uint32_t bg, fg;
	gfx_text_get_colors(&bg, &fg);
	gfx_text_set_colors(BGR555(16, 64, 104), BGR555(232, 200, 16));
	draw_text(surf, 320, 453, 20, "가고 싶은 곳을 클릭해 주세요", false);
	gfx_text_set_colors(bg, fg);
}

// called after System.load_image loaded the picture `name` into surface dst
void dk1_kr_picture(const char *name, unsigned dst)
{
	if (!text_encoding_is_cp949())
		return;
	if (!strcasecmp(name, "smp_sp.g16"))
		patch_bubbles(dst, bubbles_sp, sizeof(bubbles_sp) / sizeof(bubbles_sp[0]));
	else if (!strcasecmp(name, "smp_fp.g16"))
		patch_bubbles(dst, bubbles_fp, sizeof(bubbles_fp) / sizeof(bubbles_fp[0]));
	else if (!strcasecmp(name, "smp_yp.g16"))
		patch_bubbles(dst, bubbles_yp, sizeof(bubbles_yp) / sizeof(bubbles_yp[0]));
	else if (!strcasecmp(name, "smp_f.g16") || !strcasecmp(name, "smp_s.g16")
			|| !strcasecmp(name, "smp_y.g16"))
		patch_hint(dst);
}
