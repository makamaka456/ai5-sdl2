/* Korean labels for the Shuusaku UI pictures that the Korean patch left in
 * Japanese (the bath / meal icons and the day names). The game files are not
 * changed: the label area is painted over after the picture is loaded.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include <stdint.h>
#include <string.h>
#include <strings.h>

#include "nulib.h"
#include "ai5/cg.h"

#include "encoding.h"

#include "shuusaku.h"

#define SHADOW_COLOR 27

// 1 bit per pixel, bit 0 = leftmost
struct label { uint8_t w, h; uint64_t row[13]; };

static const struct label labels[] = {
	// 목욕
	{ 24, 12, { 0x0000003f01fe, 0x000000408102, 0x000000408102, 0x0000003f01fe,
		0x000000230030, 0x000000ffc3ff, 0x000000804201, 0x000000000000,
		0x0000007f81fe, 0x000000400100, 0x000000400100, 0x000000400100 } },
	// 식사
	{ 25, 12, { 0x000000400308, 0x000000420308, 0x00000043030c, 0x00000043031c,
		0x000000c30332, 0x000001c30323, 0x000000448000, 0x0000004cc1fc,
		0x000000484300, 0x000000400300, 0x000000400300, 0x000000400000 } },
	// 토/저녁
	{ 46, 12, { 0x3020c00403fc, 0x3e30cf840004, 0x3030cc020004, 0x3e30c40203fc,
		0x3030f6020004, 0x37e0c7010004, 0x0000c98103fc, 0x1fc0d0c08060,
		0x3000c0008060, 0x3000c0008fff, 0x3000c0004000, 0x000000004000 } },
	// 일/아침
	{ 45, 12, { 0x18e02182031e, 0x180022420323, 0x19f024210321, 0x188024210321,
		0x18c064210332, 0x1b30e420820c, 0x1018242081f8, 0x0fc026404300,
		0x1fe0238043f8, 0x18202000400c, 0x182020002004, 0x0fe0200023f8 } },
	// 일/저녁
	{ 45, 12, { 0x18106002031e, 0x1f1867c20323, 0x181866010321, 0x1f1862010321,
		0x18187b010332, 0x1bf06380820c, 0x000064c081f8, 0x0fe068604300,
		0x1800600043f8, 0x18006000400c, 0x180060002004, 0x0000000023f8 } },
	// 토
	{ 8, 13, { 0x00000000007f, 0x000000000001, 0x000000000001, 0x00000000003f,
		0x000000000001, 0x000000000001, 0x00000000007f, 0x000000000000,
		0x000000000008, 0x000000000008, 0x000000000008, 0x000000000008,
		0x0000000000ff } },
	// 일
	{ 8, 12, { 0x00000000004e, 0x000000000051, 0x000000000051, 0x000000000051,
		0x00000000004e, 0x000000000000, 0x00000000007f, 0x000000000040,
		0x00000000003f, 0x000000000001, 0x000000000001, 0x00000000003f } },
	// 월
	{ 8, 12, { 0x00000000004e, 0x000000000051, 0x00000000004e, 0x000000000060,
		0x00000000005f, 0x000000000044, 0x000000000000, 0x00000000003f,
		0x000000000020, 0x00000000003f, 0x000000000001, 0x00000000003f } },
};

struct patch { uint16_t x, y; uint8_t w, h, label; };

// propitem.gpx (640x160)
static const struct patch item_patches[] = {
	{ 14, 40, 53, 15, 0 },
	{ 74, 40, 53, 15, 0 },
	{ 150, 40, 53, 15, 1 },
	{ 210, 40, 53, 15, 1 },
	{ 270, 40, 53, 15, 1 },
	{ 281, 96, 54, 15, 1 },
	{ 337, 96, 54, 15, 0 },
	{ 1, 145, 54, 14, 2 },
	{ 57, 145, 54, 14, 3 },
	{ 113, 145, 54, 14, 4 },
};

#define ITEM_TEXT_COLOR 35
#define DAY_TEXT_COLOR 34

static void apply(struct cg *cg, const struct patch *p, uint8_t color)
{
	const struct label *l = &labels[p->label];
	const unsigned stride = cg->metrics.w;
	if (p->x + p->w > cg->metrics.w || p->y + p->h > cg->metrics.h)
		return;
	// the top left pixel of the area is its background colour
	const uint8_t bg = cg->pixels[p->y * stride + p->x];
	for (int y = 0; y < p->h; y++)
		memset(cg->pixels + (p->y + y) * stride + p->x, bg, p->w);

	const int ox = p->x + (p->w - l->w - 1) / 2;
	const int oy = p->y + (p->h - l->h - 1) / 2;
	// shadow first, then the letters
	for (int pass = 1; pass >= 0; pass--) {
		for (int y = 0; y < l->h; y++) {
			for (int x = 0; x < l->w; x++) {
				if (l->row[y] & (1ULL << x))
					cg->pixels[(oy + y + pass) * stride + ox + x + pass] =
						pass ? SHADOW_COLOR : color;
			}
		}
	}
}

void shuusaku_translate_cg(const char *name, struct cg *cg)
{
	if (!text_encoding_is_cp949() || !cg->palette)
		return;
	if (!strcasecmp(name, "propitem.gpx")) {
		for (int i = 0; i < ARRAY_SIZE(item_patches); i++)
			apply(cg, &item_patches[i], ITEM_TEXT_COLOR);
	} else if (!strcasecmp(name, "dialy.gpx")) {
		// day markers of the schedule: 3 columns of 12 hours. Column 0 is
		// Saturday (7 rows) then Monday, columns 1 and 2 are Sunday.
		for (int col = 0; col < 3; col++) {
			for (int row = 0; row < 12; row++) {
				struct patch p = {
					243 + 80 * col, 28 + 24 * row, 10, 16,
					col ? 6 : row < 7 ? 5 : 7
				};
				apply(cg, &p, DAY_TEXT_COLOR);
			}
		}
	}
}
