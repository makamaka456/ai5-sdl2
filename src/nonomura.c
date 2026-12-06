/* Copyright (C) 2026 makamaka456
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, see <http://gnu.org/licenses/>.
 */

/*
 * Nonomura Byouin no Hitobito (野々村病院の人々, XP edition, AI5WIN.exe).
 *
 * Same script format and mostly the same system calls as Hana to Hebi
 * (hanahebi.c, compared machine code in docs/handoff-nonomura-ko.md), with
 * a smaller variable area and its own overlay regions (System.function[21]).
 *
 * Surfaces (from the scripts and AI5WIN.exe):
 *   0 screen, 1 background, 2/4/5 work, 3 choice list, 6 message window
 *   text (bands of 88 lines: 0 = text, 88 = shown copy / highlighted, 176
 *   = pressed), 7 message window frame (rows 0..87) and choice buttons,
 *   10 back buffer, 11 previous screen. Surfaces have an alpha plane
 *   (AI5WIN.exe keeps it at +0x14 of each surface).
 */

#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "nulib.h"
#include "nulib/little_endian.h"
#include "nulib/file.h"
#include "nulib/utfsjis.h"
#include "ai5/arc.h"
#include "ai5/cg.h"
#include "ai5/game.h"
#include "ai5/mes.h"

#include "ai5.h"
#include "asset.h"
#include "audio.h"
#include "cursor.h"
#include "encoding.h"
#include "game.h"
#include "gfx.h"
#include "gfx_private.h"
#include "input.h"
#include "memory.h"
#include "menu.h"
#include "savedata.h"
#include "sys.h"
#include "vm.h"
#include "vm_private.h"

// mem16 layout (AI5WIN.exe 0x405770; same order as Hana to Hebi, var4 is half)
// Kakyuusei (2008) runs on this code with var4 twice as big (like Hana to
// Hebi), so the sizes are variables (nonomura_set_layout); the defaults are
// Nonomura Byouin's.
#define MES_NAME_SIZE 0x80
#define NN_VAR4_SIZE  0x1000
#define NN_HEAP_OFF   0x1310                     // sysvar16[0] in AI5WIN.exe
#define NN_ARGS_OFF   0x3000
#define NN_MEM16_SIZE (NN_ARGS_OFF + VM_MAX_ARGS * 4)
static int nn_vol_max = 255; // value of the INI volumes at full volume
static unsigned nn_var4_size = NN_VAR4_SIZE;
static unsigned nn_heap_off = NN_HEAP_OFF;
static unsigned nn_args_off = NN_ARGS_OFF;
#define VAR4_SIZE     nn_var4_size
#define VAR4_OFF      MES_NAME_SIZE              // 0x0080
#define SV16_PTR_OFF  (VAR4_OFF + VAR4_SIZE)     // 0x1080
#define VAR16_OFF     (SV16_PTR_OFF + 4)         // 0x1084
#define SYSVAR16_OFF  (VAR16_OFF + 26 * 2)       // 0x10b8
#define VAR32_OFF     (SYSVAR16_OFF + 26 * 2)    // 0x10ec
#define SYSVAR32_OFF  (VAR32_OFF + 26 * 4)       // 0x1154
#define HEAP_OFF      nn_heap_off
#define ARGS_OFF      nn_args_off

_Static_assert(NN_MEM16_SIZE <= MEMORY_MEM16_MAX_SIZE);

// source surface of the .ax draw entries (Nonomura 1, Kakyuusei 2008 8)
static unsigned nn_ax_surface = 1;

void nonomura_set_ax_surface(unsigned i)
{
	nn_ax_surface = i;
}

void nonomura_set_layout(unsigned var4_size, unsigned heap_off, unsigned args_off)
{
	nn_var4_size = var4_size;
	nn_heap_off = heap_off;
	nn_args_off = args_off;
}

#define SCREEN_W 640
#define SCREEN_H 480
#define BACK_SURFACE   10
#define PREV_SURFACE   11
#define FADE_SURFACE   12
#define TEXT_SURFACE   13 // scratch for drawing text (learns the alpha)
#define TITLE_SURFACE  14 // title menu buttons (region 7)
#define NR_SURFACES    15

static uint32_t param_or(struct param_list *params, unsigned i, uint32_t def)
{
	if (i >= params->nr_params || params->params[i].type != MES_PARAM_EXPRESSION)
		return def;
	return params->params[i].val;
}

static const char *str_param(struct param_list *params, unsigned i)
{
	if (i < params->nr_params && params->params[i].type == MES_PARAM_STRING)
		return params->params[i].str;
	return "";
}

// a name, or "" plus a memory address (names kept by the screen records)
static const char *name_param(struct param_list *params, unsigned i, unsigned ptr_i)
{
	const char *s = str_param(params, i);
	if (s[0] || ptr_i >= params->nr_params
			|| params->params[ptr_i].type != MES_PARAM_EXPRESSION)
		return s;
	uint32_t off = params->params[ptr_i].val;
	if (!off || off >= sizeof(struct memory) - 32)
		return s;
	return (const char*)memory_raw + off;
}

static void set_result(uint32_t v)
{
	mem_set_var32(18, v);
}

static void log_unimplemented(const char *what, unsigned no, struct param_list *params)
{
	static uint32_t seen[1024];
	static unsigned nr_seen = 0;
	unsigned first = (params->nr_params && params->params[0].type == MES_PARAM_EXPRESSION)
		? params->params[0].val : 0xffff;
	uint32_t key = (what[0] << 24) ^ (no << 12) ^ (first & 0xfff);
	for (unsigned i = 0; i < nr_seen; i++) {
		if (seen[i] == key)
			return;
	}
	if (nr_seen < 1024)
		seen[nr_seen++] = key;
	string s = string_new("");
	for (unsigned i = 0; i < params->nr_params; i++) {
		if (i)
			s = string_concat_cstring(s, ",");
		if (params->params[i].type == MES_PARAM_STRING)
			s = string_concat_fmt(s, "\"%s\"", params->params[i].str);
		else
			s = string_concat_fmt(s, "%u", params->params[i].val);
	}
	WARNING("nonomura: %s[%u](%s) not implemented", what, no, s);
	string_free(s);
}

static bool debug_on(const char *name)
{
	const char *v = getenv(name);
	return v && *v && *v != '0';
}

/*
 * Alpha planes. AI5WIN.exe keeps an 8-bit alpha value per pixel next to the
 * colors of each surface; [11] ops 8-13, Util 6 and 32-bit pictures use it,
 * and the overlay regions are blended with it.
 */
static uint8_t *alpha_plane[GFX_NR_SURFACES];

// surface size (surface 7 is bigger than the screen); alpha planes use it too
static int SW(unsigned i) { return gfx_get_surface(i)->w; }
static int SH(unsigned i) { return gfx_get_surface(i)->h; }

static uint8_t *alpha_get(unsigned i)
{
	if (i >= GFX_NR_SURFACES)
		return NULL;
	if (!alpha_plane[i]) {
		alpha_plane[i] = xmalloc(SW(i) * SH(i));
		memset(alpha_plane[i], 255, SW(i) * SH(i));
	}
	return alpha_plane[i];
}

static bool clip(unsigned i, int *x, int *y, int *w, int *h)
{
	if (*x < 0) { *w += *x; *x = 0; }
	if (*y < 0) { *h += *y; *y = 0; }
	if (*x + *w > SW(i)) *w = SW(i) - *x;
	if (*y + *h > SH(i)) *h = SH(i) - *y;
	return *w > 0 && *h > 0;
}

static void alpha_fill(int x, int y, int w, int h, unsigned i, uint8_t a)
{
	uint8_t *d = alpha_get(i);
	if (!d || !clip(i, &x, &y, &w, &h))
		return;
	for (int row = 0; row < h; row++)
		memset(d + (y + row) * SW(i) + x, a, w);
}

// copy alpha; with `masked`, only where the source color is not the mask color
static void alpha_copy(int sx, int sy, int w, int h, unsigned src, int dx, int dy,
		unsigned dst, bool masked)
{
	uint8_t *s = alpha_get(src), *d = alpha_get(dst);
	if (!s || !d || w <= 0 || h <= 0)
		return;
	SDL_Surface *ss = gfx_get_surface(src);
	uint32_t mask = mem_get_sysvar32(mes_sysvar32_mask_color);
	for (int row = 0; row < h; row++) {
		int ys = sy + row, yd = dy + row;
		if (ys < 0 || ys >= SH(src) || yd < 0 || yd >= SH(dst))
			continue;
		for (int col = 0; col < w; col++) {
			int xs = sx + col, xd = dx + col;
			if (xs < 0 || xs >= SW(src) || xd < 0 || xd >= SW(dst))
				continue;
			if (masked) {
				uint8_t *p = (uint8_t*)ss->pixels + ys * ss->pitch
					+ xs * ss->format->BytesPerPixel;
				uint32_t c = (p[2] << 16) | (p[1] << 8) | p[0];
				if (ss->format->BytesPerPixel >= 3 && ss->format->Rshift == 0)
					c = (p[0] << 16) | (p[1] << 8) | p[2];
				if (c == (mask & 0xffffff))
					continue;
			}
			d[yd * SW(dst) + xd] = s[ys * SW(src) + xs];
		}
	}
}

// load a CG; direct color pictures are copied (the asset cache keeps a shared one)
static struct cg *cg_copy_direct(const char *name)
{
	struct cg *shared = asset_cg_load(name);
	if (!shared || shared->palette)
		return shared;
	struct cg *cg = cg_alloc_direct(shared->metrics.w, shared->metrics.h);
	cg->metrics = shared->metrics;
	memcpy(cg->pixels, shared->pixels, shared->metrics.w * shared->metrics.h * 4);
	cg_free(shared);
	return cg;
}

/*
 * Overlay regions (System.function[21], AI5WIN.exe 0x421e20 / 0x42c230).
 * While a region is visible, every screen update blends its drawer over the
 * screen (surface 0 itself is not changed). The drawer of the regions made by
 * the scripts is 0x415e50, by id:
 *   0 message window (0x415ac0): frame = surface 7 at (x, y-376), text =
 *     surface 6 at (x, y-288), i.e. the band at 88. While var4[4001] == 1
 *     (LIBLARY sub 25, "redraw the window") the text band 0 is first copied
 *     to band 88 (colors and alpha).
 *   1 highlighted line in the window (0x415d70): surface 7 at (x, y-376),
 *     surface 6 at (x, y).
 *   2 choice list (0x415c90): surface 3 at (x, y), only inside
 *     x 84..556, y centered for sysvar16[21] entries of 40 lines.
 * We draw them into overlay 0.
 */
#define NR_REGIONS 8
static struct {
	bool used, visible;
	int x1, y1, x2, y2;
} regions[NR_REGIONS];
static bool regions_dirty = false;

// blend a rectangle of surface `src` (with its alpha) over the overlay
static void overlay_blend(SDL_Surface *ov, unsigned src, int sx, int sy, int w, int h,
		int dx, int dy)
{
	// clip to both
	if (sx < 0) { w += sx; dx -= sx; sx = 0; }
	if (sy < 0) { h += sy; dy -= sy; sy = 0; }
	if (dx < 0) { w += dx; sx -= dx; dx = 0; }
	if (dy < 0) { h += dy; sy -= dy; dy = 0; }
	if (sx + w > SW(src)) w = SW(src) - sx;
	if (sy + h > SH(src)) h = SH(src) - sy;
	if (dx + w > ov->w) w = ov->w - dx;
	if (dy + h > ov->h) h = ov->h - dy;
	if (w <= 0 || h <= 0)
		return;
	SDL_Surface *s = gfx_get_surface(src);
	uint8_t *a = alpha_get(src);
	SDL_LockSurface(s);
	SDL_LockSurface(ov);
	for (int row = 0; row < h; row++) {
		const uint8_t *ap = a + (sy + row) * SW(src) + sx;
		uint8_t *sp = (uint8_t*)s->pixels + (sy + row) * s->pitch;
		uint32_t *dp = (uint32_t*)((uint8_t*)ov->pixels + (dy + row) * ov->pitch) + dx;
		for (int col = 0; col < w; col++) {
			unsigned sa = ap[col];
			if (!sa)
				continue;
			uint8_t r, g, b;
			uint32_t px = 0;
			memcpy(&px, sp + (sx + col) * s->format->BytesPerPixel,
					s->format->BytesPerPixel);
			SDL_GetRGB(px, s->format, &r, &g, &b);
			uint8_t dr, dg, db, da;
			SDL_GetRGBA(dp[col], ov->format, &dr, &dg, &db, &da);
			// "over": out = src*sa + dst*(1-sa)
			unsigned oa = sa + da * (255 - sa) / 255;
			if (!oa) {
				dp[col] = SDL_MapRGBA(ov->format, 0, 0, 0, 0);
				continue;
			}
			unsigned dw = da * (255 - sa) / 255;
			r = (r * sa + dr * dw) / oa;
			g = (g * sa + dg * dw) / oa;
			b = (b * sa + db * dw) / oa;
			dp[col] = SDL_MapRGBA(ov->format, r, g, b, oa);
		}
	}
	SDL_UnlockSurface(ov);
	SDL_UnlockSurface(s);
}

// for the games built on this file: the alpha plane of a surface (width = surface width)
uint8_t *nonomura_alpha_plane(unsigned i)
{
	return alpha_get(i);
}

// for the games built on this file: clear a rectangle of a surface's alpha
void nonomura_alpha_clear(unsigned i, int x, int y, int w, int h)
{
	alpha_fill(x, y, w, h, i, 0);
	gfx_dirty(i, x, y, w, h);
}

// for the games built on this file: blend a surface (with its alpha) over an overlay
void nonomura_overlay_blend(SDL_Surface *ov, unsigned src, int sx, int sy, int w, int h,
		int dx, int dy)
{
	overlay_blend(ov, src, sx, sy, w, h, dx, dy);
}

static bool rect_and(int ax1, int ay1, int ax2, int ay2, int *x1, int *y1, int *x2, int *y2)
{
	*x1 = max(*x1, ax1);
	*y1 = max(*y1, ay1);
	*x2 = min(*x2, ax2);
	*y2 = min(*y2, ay2);
	return *x1 < *x2 && *y1 < *y2;
}

static void region_draw(SDL_Surface *ov, unsigned id)
{
	int x1 = regions[id].x1, y1 = regions[id].y1, x2 = regions[id].x2, y2 = regions[id].y2;
	switch (id) {
	case 0:
		if (!rect_and(0, 376, 640, 464, &x1, &y1, &x2, &y2))
			return;
		overlay_blend(ov, 7, x1, y1 - 376, x2 - x1, y2 - y1, x1, y1);
		overlay_blend(ov, 6, x1, y1 - 288, x2 - x1, y2 - y1, x1, y1);
		break;
	case 1:
		if (!rect_and(0, 376, 640, 464, &x1, &y1, &x2, &y2))
			return;
		overlay_blend(ov, 7, x1, y1 - 376, x2 - x1, y2 - y1, x1, y1);
		overlay_blend(ov, 6, x1, y1, x2 - x1, y2 - y1, x1, y1);
		break;
	case 2: {
		int n = mem_get_sysvar16(mes_sysvar16_nr_menu_entries);
		int top = (480 - n * 40) / 2;
		if (!rect_and(84, top, 556, top + n * 40, &x1, &y1, &x2, &y2))
			return;
		overlay_blend(ov, 3, x1, y1, x2 - x1, y2 - y1, x1, y1);
		break;
	}
	case 7: // title menu (Util 10)
		overlay_blend(ov, TITLE_SURFACE, x1, y1, x2 - x1, y2 - y1, x1, y1);
		break;
	default:
		break;
	}
}

/*
 * Message window frame in surface 7 rows 0..87 (AI5WIN.exe 0x4175e0 /
 * 0x4176b0): mwaku.gcc, with its pure red pixels replaced by AI5WIN.INI
 * [Msg] Red/Green/Blue at alpha [Msg] Alpha.
 */
static bool frame_ready = false;

static int ini_int(const char *section, const char *key, int def)
{
	const char *v = config_ini_get(section, key);
	return v ? atoi(v) : def;
}

static void msgwin_frame_init(void)
{
	frame_ready = true;
	struct cg *cg = cg_copy_direct("mwaku.gcc");
	if (!cg) {
		WARNING("nonomura: mwaku.gcc not found");
		return;
	}
	unsigned cr = ini_int("Msg", "Red", 0), cgr = ini_int("Msg", "Green", 0);
	unsigned cb = ini_int("Msg", "Blue", 0), ca = ini_int("Msg", "Alpha", 128);
	uint8_t *a = alpha_get(7);
	memset(a, 0, SW(7) * SH(7));
	if (!cg->palette) {
		uint8_t *p = cg->pixels;
		for (unsigned y = 0; y < cg->metrics.h; y++) {
			for (unsigned x = 0; x < cg->metrics.w; x++, p += 4) {
				int px = cg->metrics.x + x, py = cg->metrics.y + y;
				uint8_t al = cg->metrics.bpp == 32 ? p[3] : 255;
				if (p[0] == 255 && p[1] == 0 && p[2] == 0) {
					p[0] = cr; p[1] = cgr; p[2] = cb;
					al = ca;
				}
				p[3] = 255;
				if (px >= 0 && px < SW(7) && py >= 0 && py < SH(7))
					a[py * SW(7) + px] = al;
			}
		}
	}
	gfx_draw_cg(7, cg);
	cg_free(cg);
}

static void regions_compose(void)
{
	regions_dirty = false;
	if (!frame_ready)
		msgwin_frame_init();
	SDL_Surface *ov = gfx_get_overlay(0);
	SDL_CALL(SDL_FillRect, ov, NULL, SDL_MapRGBA(ov->format, 0, 0, 0, 0));
	if (debug_on("NN_DEBUG_ALPHA"))
		NOTICE("alpha s6(300,132)=%u s6(300,40)=%u s7(300,44)=%u", alpha_get(6)[132*640+300],
				alpha_get(6)[40*640+300], alpha_get(7)[44*640+300]);
	bool any = false;
	for (unsigned i = 0; i < NR_REGIONS; i++) {
		if (regions[i].used && regions[i].visible) {
			region_draw(ov, i);
			any = true;
		}
	}
	if (debug_on("NN_DEBUG_ALPHA")) {
		uint8_t r, g, b, a;
		SDL_GetRGBA(((uint32_t*)((uint8_t*)ov->pixels + 420 * ov->pitch))[300], ov->format,
				&r, &g, &b, &a);
		NOTICE("overlay(300,420) = %u,%u,%u,%u", r, g, b, a);
	}
	if (any)
		gfx_overlay_enable(0);
	else
		gfx_overlay_disable(0);
	gfx_screen_dirty();
}

// band 0 -> band 88 of the message window text (0x415ac0, var4[4001] == 1)
static void msgwin_copy_band(void)
{
	gfx_copy(0, 0, 640, 88, 6, 0, 88, 6);
	alpha_copy(0, 0, 640, 88, 6, 0, 88, 6, false);
	if (mem_get_var4(4006) == 1) {
		static bool warned = false;
		if (!warned)
			WARNING("nonomura: message window dimming (var4[4006]) not implemented");
		warned = true;
	}
}

static void nonomura_regions(struct param_list *params)
{
	unsigned op = param_or(params, 0, 0);
	unsigned id = param_or(params, 1, 0);
	if (id >= NR_REGIONS) {
		log_unimplemented("System.function", 21, params);
		return;
	}
	switch (op) {
	case 0: // (0, id, x1, y1, x2, y2): create (hidden)
		regions[id].used = true;
		regions[id].visible = false;
		regions[id].x1 = (int16_t)param_or(params, 2, 0);
		regions[id].y1 = (int16_t)param_or(params, 3, 0);
		regions[id].x2 = (int16_t)param_or(params, 4, 0);
		regions[id].y2 = (int16_t)param_or(params, 5, 0);
		break;
	case 1:
		regions[id].visible = true;
		break;
	case 2:
		regions[id].visible = false;
		break;
	case 3: // (3, id, x1, y1, x2, y2): redraw a rectangle of it
		if (id == 0 && mem_get_var4(4001) == 1)
			msgwin_copy_band();
		break;
	case 4: // (4, id, x, y, w, h): move/resize
	case 5:
		break;
	default:
		log_unimplemented("System.function", 21, params);
		return;
	}
	if (op == 4) {
		regions[id].x1 = (int16_t)param_or(params, 2, 0);
		regions[id].y1 = (int16_t)param_or(params, 3, 0);
		regions[id].x2 = (int16_t)param_or(params, 4, 0);
		regions[id].y2 = (int16_t)param_or(params, 5, 0);
	} else if (op == 5) {
		mem_set_var16(18, regions[id].used && regions[id].visible);
		return;
	}
	if (debug_on("NN_DEBUG_REGIONS"))
		NOTICE("region %u op %u: %s (%d,%d)-(%d,%d)", id, op,
				regions[id].visible ? "visible" : "hidden",
				regions[id].x1, regions[id].y1, regions[id].x2, regions[id].y2);
	regions_compose();
}

// redraw the overlay if a surface it shows was changed
static void surface_changed(unsigned i)
{
	if (i == 3 || i == 6 || i == 7)
		regions_dirty = true;
}

static void nonomura_update(void)
{
	if (regions_dirty)
		regions_compose();
}

/*
 * .ax animations (System.function[3]), same format as Hana to Hebi:
 *   u32 offsets[10*32] then draw entries {type, sx, sy, w, h, dx, dy} at 0x500.
 *   (0, g, s, off, _) load, (1, g, s) start (runs in the background),
 *   (4/5, g, s) run until done, (2/3) stop, (7/8) stop all, (9) -
 * Draw types: 0 copy from surface 7, 1 masked (0x00ff00) from surface 1,
 *   2 nothing, 3 copy from surface 1; onto surface 0.
 */
/*
 * Pictures taller or wider than the screen (oplan.gcc / opan.gcc are
 * 640x1840 strips for the .ax animations) are kept whole here, per surface.
 */
static SDL_Surface *big_pic[GFX_NR_SURFACES];

static void big_pic_set(unsigned dst, struct cg *cg)
{
	if (dst >= GFX_NR_SURFACES)
		return;
	if (big_pic[dst]) {
		SDL_FreeSurface(big_pic[dst]);
		big_pic[dst] = NULL;
	}
	if (!cg || cg->palette || (cg->metrics.w <= (unsigned)SW(dst) && cg->metrics.h <= (unsigned)SH(dst)))
		return;
	SDL_Surface *tmp = SDL_CreateRGBSurfaceWithFormatFrom(cg->pixels, cg->metrics.w,
			cg->metrics.h, 32, cg->metrics.w * 4, SDL_PIXELFORMAT_RGBA32);
	big_pic[dst] = SDL_ConvertSurface(tmp, gfx_get_surface(0)->format, 0);
	SDL_FreeSurface(tmp);
}

// copy from a surface, or from its whole picture if it has a big one
static void copy_from(unsigned src, int sx, int sy, int w, int h, int dx, int dy,
		bool masked, uint32_t mask)
{
	SDL_Surface *b = src < GFX_NR_SURFACES ? big_pic[src] : NULL;
	if (!b) {
		if (masked)
			gfx_copy_masked(sx, sy, w, h, src, dx, dy, 0, mask);
		else
			gfx_copy(sx, sy, w, h, src, dx, dy, 0);
		return;
	}
	SDL_Rect sr = { sx, sy, w, h }, dr = { dx, dy, w, h };
	if (masked) {
		SDL_SetColorKey(b, SDL_TRUE, SDL_MapRGB(b->format, (mask >> 16) & 0xff,
				(mask >> 8) & 0xff, mask & 0xff));
	}
	SDL_BlitSurface(b, &sr, gfx_get_surface(0), &dr);
	if (masked)
		SDL_SetColorKey(b, SDL_FALSE, 0);
	gfx_dirty(0, dx, dy, w, h);
}

#define AX_STREAMS (10 * 32)
static struct {
	uint32_t file, code;
	unsigned state, ip, wait, stall;
	unsigned loop_ip, loop_n, loop_n0, loop2_ip, loop2_n, loop2_n0;
	bool running;
} ax[AX_STREAMS];

static uint32_t ax_u32(uint32_t off)
{
	return off + 4 <= MEMORY_FILE_DATA_SIZE ? le_get32(memory.file_data, off) : 0xffffffff;
}

static void ax_draw(unsigned i, uint32_t idx)
{
	uint32_t e = ax[i].file + 0x500 + idx * 0x1c;
	if (e + 0x1c > MEMORY_FILE_DATA_SIZE)
		return;
	uint32_t type = ax_u32(e), sx = ax_u32(e + 4), sy = ax_u32(e + 8), w = ax_u32(e + 12),
		 h = ax_u32(e + 16), dx = ax_u32(e + 20), dy = ax_u32(e + 24);
	if (debug_on("NN_DEBUG_AX")) {
		static uint32_t last[AX_STREAMS];
		if (last[i] != idx + 1)
			NOTICE("ax %u draw %u: type %u (%u,%u %ux%u) -> (%u,%u)", i, idx, type, sx, sy, w, h, dx, dy);
		last[i] = idx + 1;
	}
	// Nonomura: the pictures come from surface 1 (seen: type 0 from a
	// 640x1840 strip, type 1 masked sprites, types 3/4 8x8 markers)
	// Kakyuusei (2008), AI5WIN.exe 0x411330: types 0 and 1 are both masked
	// copies from surface 8
	if (nn_ax_surface != 1) {
		if (type > 1)
			return;
		copy_from(nn_ax_surface, sx, sy, w, h, dx, dy, true, 0x00ff00);
		gfx_dirty(0, dx, dy, w, h);
		return;
	}
	switch (type) {
	case 0: copy_from(1, sx, sy, w, h, dx, dy, false, 0); break;
	case 1: copy_from(1, sx, sy, w, h, dx, dy, true, 0x00ff00); break;
	default: return;
	}
	gfx_dirty(0, dx, dy, w, h);
}

static void ax_step(unsigned i)
{
	if (ax[i].stall) {
		ax[i].stall--;
		return;
	}
	if (ax[i].wait) {
		if (ax[i].state == 1)
			ax[i].state = 0xff;
		else if (ax[i].state == 3)
			ax[i].state = 4;
		ax[i].wait--;
		return;
	}
	uint32_t at = ax[i].code + ax[i].ip;
	if (at >= MEMORY_FILE_DATA_SIZE) {
		ax[i].state = 0xff;
		return;
	}
	uint8_t op = memory.file_data[at];
	ax[i].ip++;
	switch (op) {
	case 0: break;
	case 1:
		if (ax[i].state == 1)
			ax[i].state = 0xff;
		else if (ax[i].state == 3)
			ax[i].state = 4;
		ax[i].wait = ax_u32(at + 1);
		ax[i].ip += 4;
		break;
	case 2: ax[i].stall = ax_u32(at + 1); ax[i].ip += 4; break;
	case 3: ax[i].ip = 0; break;
	case 4: case 0xff: ax[i].state = 0xff; break;
	case 5:
		ax[i].loop_n = ax[i].loop_n0 = ax_u32(at + 1);
		ax[i].ip += 4;
		ax[i].loop_ip = ax[i].ip;
		break;
	case 6:
		if (ax[i].loop_n0 == 0 || --ax[i].loop_n != 0)
			ax[i].ip = ax[i].loop_ip;
		break;
	case 7:
		ax[i].loop2_n = ax[i].loop2_n0 = ax_u32(at + 1);
		ax[i].ip += 4;
		ax[i].loop2_ip = ax[i].ip;
		break;
	case 8:
		if (ax[i].loop2_n0 == 0 || --ax[i].loop2_n != 0)
			ax[i].ip = ax[i].loop2_ip;
		break;
	default:
		ax[i].ip += 4;
		ax_draw(i, ax_u32(at + 1));
		break;
	}
}

static uint32_t ax_last_tick;

// background streams: one tick per 16ms
static void ax_update(void)
{
	uint32_t now = vm_get_ticks();
	unsigned n = (now - ax_last_tick) / 16;
	if (!n)
		return;
	ax_last_tick += n * 16;
	if (n > 8)
		n = 8;
	for (unsigned i = 0; i < AX_STREAMS; i++) {
		if (!ax[i].running)
			continue;
		for (unsigned k = 0; k < n && ax[i].state != 0xff && ax[i].state != 4; k++)
			ax_step(i);
		if (ax[i].state == 0xff || ax[i].state == 4)
			ax[i].running = false;
	}
}

static void ax_run_wait(unsigned i)
{
	ax[i].state = 0;
	ax[i].running = false;
	uint32_t last = vm_get_ticks();
	unsigned guard = 0;
	while (ax[i].state != 0xff && ax[i].state != 4 && guard++ < 100000) {
		bool fast = input_down(INPUT_CTRL);
		uint32_t now = vm_get_ticks();
		unsigned n = fast ? 1000 : (now - last) / 16;
		if (n) {
			last = now;
			while (n-- && ax[i].state != 0xff && ax[i].state != 4)
				ax_step(i);
		}
		vm_peek();
		vm_delay(4);
	}
	ax[i].state = 0xff;
}

// for the games built on this file: System.function[3](op, g, s, off) from C
bool nonomura_ax_op(unsigned op, unsigned g, unsigned s, uint32_t off)
{
	unsigned i = (g * 32 + s) % AX_STREAMS;
	if (debug_on("NN_DEBUG_CG"))
		NOTICE("ax op %u g=%u s=%u off=%x", op, g, s, (unsigned)off);
	switch (op) {
	case 0:
		memset(&ax[i], 0, sizeof(ax[i]));
		ax[i].file = off;
		ax[i].code = off + ax_u32(off + i * 4);
		ax[i].state = 0xff;
		break;
	case 1:
		if (ax[i].code) {
			ax[i].state = 0;
			ax[i].running = true;
			ax_last_tick = vm_get_ticks();
		}
		break;
	case 4: case 5:
		if (ax[i].code)
			ax_run_wait(i);
		break;
	case 2: case 3:
		ax[i].state = 0xff;
		ax[i].running = false;
		break;
	case 6: case 9: case 10:
		break;
	case 7: case 8:
		for (unsigned k = 0; k < AX_STREAMS; k++) {
			ax[k].state = 0xff;
			ax[k].running = false;
		}
		break;
	default:
		return false;
	}
	return true;
}

static void nonomura_ax(struct param_list *params)
{
	if (!nonomura_ax_op(vm_expr_param(params, 0), param_or(params, 1, 0),
				param_or(params, 2, 0), param_or(params, 3, 0)))
		log_unimplemented("System.function", 3, params);
}

/*
 * Pictures. System.function[9](name[, x, y]) loads into dst_surface;
 * [25] does the same but remembers the picture of each surface:
 *   (0, name) load unless that picture is already there (sysvar16[17-20]
 *   are filled either way), (1) forget, (2, name, x, y, w, h) remember only.
 */
#define NR_CACHE 12
static struct { char name[32]; int x, y, w, h; } pic_cache[NR_CACHE];

static void load_picture(const char *name, unsigned dst, bool pos, int x, int y)
{
	struct cg *cg = cg_copy_direct(name);
	// Kakyuusei (2008): 22 names of the scripts end in .gp8, the archive
	// has the same names as .mmo
	const char *dot = strrchr(name, '.');
	if (!cg && dot && !strcasecmp(dot, ".gp8") && dot - name < 28) {
		char alt[40];
		snprintf(alt, sizeof(alt), "%.*s.mmo", (int)(dot - name), name);
		cg = cg_copy_direct(alt);
	}
	if (!cg) {
		WARNING("Failed to load CG \"%s\"", name);
		return;
	}
	if (pos) {
		cg->metrics.x = x;
		cg->metrics.y = y;
	}
	if (cg->metrics.bpp == 32 && !cg->palette) {
		uint8_t *a = alpha_get(dst);
		uint8_t *p = cg->pixels;
		for (unsigned yy = 0; yy < cg->metrics.h; yy++) {
			for (unsigned xx = 0; xx < cg->metrics.w; xx++, p += 4) {
				int ax_ = cg->metrics.x + xx, ay = cg->metrics.y + yy;
				if (a && ax_ >= 0 && ax_ < SW(dst) && ay >= 0 && ay < SH(dst))
					a[ay * SW(dst) + ax_] = p[3];
				p[3] = 255;
			}
		}
	} else {
		alpha_fill(cg->metrics.x, cg->metrics.y, cg->metrics.w, cg->metrics.h, dst, 255);
	}
	if (cg->metrics.x + (int)cg->metrics.w > SW(dst) || cg->metrics.y + (int)cg->metrics.h > SH(dst))
		WARNING("nonomura: picture \"%s\" (%dx%d at %d,%d) does not fit surface %u (%dx%d)", name,
				cg->metrics.w, cg->metrics.h, cg->metrics.x, cg->metrics.y, dst, SW(dst), SH(dst));
	mem_set_sysvar16(mes_sysvar16_cg_x, cg->metrics.x);
	mem_set_sysvar16(mes_sysvar16_cg_y, cg->metrics.y);
	mem_set_sysvar16(mes_sysvar16_cg_w, cg->metrics.w);
	mem_set_sysvar16(mes_sysvar16_cg_h, cg->metrics.h);
	big_pic_set(dst, cg);
	gfx_draw_cg(dst, cg);
	cg_free(cg);
	surface_changed(dst);
	if (debug_on("NN_DEBUG_CG"))
		NOTICE("cg \"%s\" -> %u (%d,%d %dx%d)", name, dst, mem_get_sysvar16(mes_sysvar16_cg_x),
				mem_get_sysvar16(mes_sysvar16_cg_y), mem_get_sysvar16(mes_sysvar16_cg_w),
				mem_get_sysvar16(mes_sysvar16_cg_h));
}

static void nonomura_load_image(struct param_list *params)
{
	const char *name = name_param(params, 0, 3);
	unsigned dst = mem_get_sysvar16(mes_sysvar16_dst_surface);
	if (params->nr_params == 3)
		load_picture(name, dst, true, (int16_t)param_or(params, 1, 0),
				(int16_t)param_or(params, 2, 0));
	else
		load_picture(name, dst, false, 0, 0);
}

static void nonomura_pic_cache(struct param_list *params)
{
	unsigned dst = mem_get_sysvar16(mes_sysvar16_dst_surface);
	if (dst >= NR_CACHE) {
		log_unimplemented("System.function", 25, params);
		return;
	}
	switch (param_or(params, 0, 0)) {
	case 0: {
		const char *name = name_param(params, 1, 2);
		if (pic_cache[dst].name[0] && !strcasecmp(pic_cache[dst].name, name)) {
			mem_set_sysvar16(mes_sysvar16_cg_x, pic_cache[dst].x);
			mem_set_sysvar16(mes_sysvar16_cg_y, pic_cache[dst].y);
			mem_set_sysvar16(mes_sysvar16_cg_w, pic_cache[dst].w);
			mem_set_sysvar16(mes_sysvar16_cg_h, pic_cache[dst].h);
			break;
		}
		load_picture(name, dst, false, 0, 0);
		snprintf(pic_cache[dst].name, sizeof(pic_cache[dst].name), "%s", name);
		pic_cache[dst].x = mem_get_sysvar16(mes_sysvar16_cg_x);
		pic_cache[dst].y = mem_get_sysvar16(mes_sysvar16_cg_y);
		pic_cache[dst].w = mem_get_sysvar16(mes_sysvar16_cg_w);
		pic_cache[dst].h = mem_get_sysvar16(mes_sysvar16_cg_h);
		break;
	}
	case 1:
		pic_cache[dst].name[0] = '\0';
		break;
	case 2:
		snprintf(pic_cache[dst].name, sizeof(pic_cache[dst].name), "%s", str_param(params, 1));
		pic_cache[dst].x = (int16_t)param_or(params, 2, 0);
		pic_cache[dst].y = (int16_t)param_or(params, 3, 0);
		pic_cache[dst].w = (int16_t)param_or(params, 4, 0);
		pic_cache[dst].h = (int16_t)param_or(params, 5, 0);
		break;
	default:
		log_unimplemented("System.function", 25, params);
	}
}

/*
 * System.function[11]: graphics (AI5WIN.exe 0x420a70, ops 8-13 0x42b920)
 *   (op, sx, sy, sx2, sy2, src, dx, dy, dst, ...)
 *   0 copy, 1 masked copy, 2 fill dst_surface, 3/4/5 (unused), 6 blend,
 *   7 alpha blend src over dst, 8 copy with alpha, 9 masked with alpha,
 *   10 fill dst_surface with the fill color and alpha 0, 11 alpha only,
 *   12 masked alpha only, 13 alpha 0.
 */
static uint32_t fill_color = 0;
static unsigned text_color_cur = 0xffffff;

static void blend_alpha_over(int sx, int sy, int w, int h, unsigned src, int dx, int dy,
		unsigned dst)
{
	SDL_Surface *s = gfx_get_surface(src), *d = gfx_get_surface(dst);
	uint8_t *a = alpha_get(src);
	if (sx < 0) { w += sx; dx -= sx; sx = 0; }
	if (sy < 0) { h += sy; dy -= sy; sy = 0; }
	if (dx < 0) { w += dx; sx -= dx; dx = 0; }
	if (dy < 0) { h += dy; sy -= dy; dy = 0; }
	w = min(w, min(SW(src) - sx, SW(dst) - dx));
	h = min(h, min(SH(src) - sy, SH(dst) - dy));
	if (w <= 0 || h <= 0)
		return;
	unsigned bpp = s->format->BytesPerPixel;
	SDL_LockSurface(s);
	if (d != s)
		SDL_LockSurface(d);
	for (int row = 0; row < h; row++) {
		uint8_t *sp = (uint8_t*)s->pixels + (sy + row) * s->pitch + sx * bpp;
		uint8_t *dp = (uint8_t*)d->pixels + (dy + row) * d->pitch + dx * bpp;
		const uint8_t *ap = a + (sy + row) * SW(src) + sx;
		for (int col = 0; col < w; col++) {
			unsigned al = ap[col];
			for (unsigned k = 0; k < bpp && k < 3; k++)
				dp[col * bpp + k] = (sp[col * bpp + k] * al
						+ dp[col * bpp + k] * (255 - al)) / 255;
		}
	}
	if (d != s)
		SDL_UnlockSurface(d);
	SDL_UnlockSurface(s);
	gfx_dirty(dst, dx, dy, w, h);
}

static void nonomura_graphics(struct param_list *params)
{
	unsigned op = vm_expr_param(params, 0);
	int sx = (int16_t)param_or(params, 1, 0);
	int sy = (int16_t)param_or(params, 2, 0);
	int w = ((int16_t)param_or(params, 3, 0) - sx) + 1;
	int h = ((int16_t)param_or(params, 4, 0) - sy) + 1;
	unsigned src = param_or(params, 5, 0);
	int dx = (int16_t)param_or(params, 6, 0);
	int dy = (int16_t)param_or(params, 7, 0);
	unsigned dst = param_or(params, 8, 0);
	unsigned dsurf = mem_get_sysvar16(mes_sysvar16_dst_surface);
	uint32_t mask = mem_get_sysvar32(mes_sysvar32_mask_color);
	if (debug_on("NN_DEBUG_GFX"))
		NOTICE("[11] op %u (%d,%d %dx%d) s%u -> (%d,%d) s%u", op, sx, sy, w, h, src, dx, dy, dst);
	switch (op) {
	case 0:
		gfx_copy(sx, sy, w, h, src, dx, dy, dst);
		break;
	case 1:
		gfx_copy_masked(sx, sy, w, h, src, dx, dy, dst, mask);
		break;
	case 2:
		gfx_fill(sx, sy, w, h, dsurf, fill_color);
		dst = dsurf;
		break;
	case 6: { // (6, ax, ay, abr_x, abr_y, a, bx, by, b, out_x, out_y, _, alpha)
		int out_x = (int16_t)param_or(params, 9, 0);
		int out_y = (int16_t)param_or(params, 10, 0);
		unsigned alpha = param_or(params, 12, 255);
		gfx_copy(dx, dy, w, h, dst, out_x, out_y, 0);
		gfx_blend(sx, sy, w, h, src, out_x, out_y, 0, min(alpha, 255));
		dst = 0;
		break;
	}
	case 7:
		blend_alpha_over(sx, sy, w, h, src, dx, dy, dst);
		break;
	case 8:
		gfx_copy(sx, sy, w, h, src, dx, dy, dst);
		alpha_copy(sx, sy, w, h, src, dx, dy, dst, false);
		break;
	case 9:
		gfx_copy_masked(sx, sy, w, h, src, dx, dy, dst, mask);
		alpha_copy(sx, sy, w, h, src, dx, dy, dst, true);
		break;
	case 10:
		gfx_fill(sx, sy, w, h, dsurf, fill_color);
		alpha_fill(sx, sy, w, h, dsurf, 0);
		dst = dsurf;
		break;
	case 11:
		alpha_copy(sx, sy, w, h, src, dx, dy, dst, false);
		break;
	case 12:
		alpha_copy(sx, sy, w, h, src, dx, dy, dst, true);
		break;
	case 13:
		alpha_fill(sx, sy, w, h, dsurf, 0);
		dst = dsurf;
		break;
	default:
		log_unimplemented("System.function", 11, params);
		return;
	}
	surface_changed(dst);
}

// System.function[13](fill, text): colors
static void nonomura_set_colors(struct param_list *params)
{
	fill_color = param_or(params, 0, 0);
	text_color_cur = param_or(params, 1, 0);
	gfx_text_set_colors(fill_color, text_color_cur);
}

static void nonomura_set_font_size(struct param_list *params)
{
	gfx_text_set_size(mem_get_sysvar16(mes_sysvar16_font_height), 0);
}

/*
 * Text. Glyphs also set the alpha of their pixels (the window background is
 * transparent), so text is drawn on a scratch surface first.
 */
#define TEXT_KEY 0x010203

static void draw_text_alpha(const char *text)
{
	unsigned dst = mem_get_sysvar16(mes_sysvar16_dst_surface);
	if (dst == 0 || dst >= TEXT_SURFACE) {
		vm_draw_text(text, 1);
		surface_changed(dst);
		return;
	}
	int x0 = mem_get_sysvar16(mes_sysvar16_text_start_x);
	int x1 = mem_get_sysvar16(mes_sysvar16_text_end_x);
	int cy0 = mem_get_sysvar16(mes_sysvar16_text_cursor_y);
	int fh = mem_get_sysvar16(mes_sysvar16_font_height) + 4;
	// line wrapping can move the cursor down: cover the rest of the area
	int y1 = max(mem_get_sysvar16(mes_sysvar16_text_end_y) + fh, cy0 + fh);
	int rx = 0, ry = cy0, rw = SCREEN_W, rh = y1 - cy0;
	(void)x0; (void)x1;
	if (!clip(dst, &rx, &ry, &rw, &rh)) {
		vm_draw_text(text, 1);
		return;
	}
	gfx_copy(rx, ry, rw, rh, dst, rx, ry, TEXT_SURFACE);
	gfx_fill(rx, ry, rw, rh, TEXT_SURFACE, TEXT_KEY);
	mem_set_sysvar16(mes_sysvar16_dst_surface, TEXT_SURFACE);
	vm_draw_text(text, 1);
	mem_set_sysvar16(mes_sysvar16_dst_surface, dst);
	// copy the glyph pixels and make them opaque
	SDL_Surface *s = gfx_get_surface(TEXT_SURFACE), *d = gfx_get_surface(dst);
	uint8_t *a = alpha_get(dst);
	unsigned bpp0 = s->format->BytesPerPixel;
	// read the key and the background back in the surface's own byte order
	uint32_t key = 0, bg = 0;
	SDL_LockSurface(s);
	memcpy(&key, (uint8_t*)s->pixels + ry * s->pitch + rx * bpp0, bpp0);
	SDL_UnlockSurface(s);
	gfx_fill(0, 0, 1, 1, FADE_SURFACE, fill_color);
	SDL_Surface *fs = gfx_get_surface(FADE_SURFACE);
	SDL_LockSurface(fs);
	memcpy(&bg, fs->pixels, bpp0);
	SDL_UnlockSurface(fs);
	unsigned bpp = s->format->BytesPerPixel;
	SDL_LockSurface(s);
	SDL_LockSurface(d);
	for (int y = ry; y < ry + rh; y++) {
		uint8_t *sp = (uint8_t*)s->pixels + y * s->pitch;
		uint8_t *dp = (uint8_t*)d->pixels + y * d->pitch;
		for (int x = rx; x < rx + rw; x++) {
			uint32_t px = 0;
			memcpy(&px, sp + x * bpp, bpp);
			if ((px & 0xffffff) == (key & 0xffffff) || (px & 0xffffff) == (bg & 0xffffff))
				continue;
			memcpy(dp + x * bpp, sp + x * bpp, bpp);
			a[y * SW(dst) + x] = 255;
		}
	}
	SDL_UnlockSurface(d);
	SDL_UnlockSurface(s);
	gfx_dirty(dst, rx, ry, rw, rh);
	surface_changed(dst);
}

// for the games built on this file: draw text at the text cursor without
// adding it to the backlog (lists drawn by the EXE itself)
void nonomura_draw_text_plain(const char *text)
{
	draw_text_alpha(text);
}

static void bl_add_text(const char *text);
static void nonomura_draw_text(const char *text)
{
	bl_add_text(text);
	// test (NN_DEBUG_CHOICE=1): log the in-window choice list (LIBLARY sub 5
	// draws entry i at y = 8 + 18 i in its first band)
	if (vm.ip.code == memory_raw && debug_on("NN_DEBUG_CHOICE") &&
			mem_get_sysvar16(mes_sysvar16_text_cursor_x) == 16) {
		int cy = mem_get_sysvar16(mes_sysvar16_text_cursor_y);
		if (cy >= 8 && cy < 8 + 3 * 18 && (cy - 8) % 18 == 0) {
			string u = ai5_cstring_to_utf8(text, 0);
			NOTICE("CHOICE %d %s", (cy - 8) / 18, u);
			string_free(u);
		}
	}
	if (debug_on("NN_DEBUG_TEXT")) {
		string utf8 = ai5_cstring_to_utf8(text, 0);
		NOTICE("text dst=%u cur=%u,%u \"%s\"", mem_get_sysvar16(mes_sysvar16_dst_surface),
			mem_get_sysvar16(mes_sysvar16_text_cursor_x),
			mem_get_sysvar16(mes_sysvar16_text_cursor_y), utf8);
		string_free(utf8);
	}
	draw_text_alpha(text);
}

// System.function[1](n): print a number at the text cursor
static void nonomura_print_number(struct param_list *params)
{
	char buf[16];
	snprintf(buf, sizeof(buf), "%u", (unsigned)param_or(params, 0, 0));
	draw_text_alpha(buf);
}

/*
 * System.function[10](mode[, color, fill]): show the back buffer (10) on the
 * screen; the previous screen is kept in 11. Modes 0 and 1 copy it back into
 * the back buffer afterwards (same code as Hana to Hebi).
 */
// [10](1): AI5WIN.exe 0x4206d0 runs the fade with a fixed step of 16 (0x1e8)
static void crossfade_to(unsigned src)
{
	const unsigned step = 16;
	gfx_copy(0, 0, 640, 480, 0, 0, 0, FADE_SURFACE);
	vm_timer_t timer = vm_timer_create();
	for (unsigned a = step; a < 256; a += step) {
		if (input_down(INPUT_CTRL))
			break;
		gfx_copy(0, 0, 640, 480, FADE_SURFACE, 0, 0, 0);
		gfx_blend(0, 0, 640, 480, src, 0, 0, 0, a);
		vm_peek();
		vm_timer_tick(&timer, 16);
	}
	gfx_copy(0, 0, 640, 480, src, 0, 0, 0);
}

static void nonomura_present(struct param_list *params)
{
	unsigned mode = param_or(params, 0, 0);
	bool fill = param_or(params, 2, 0) || (mode == 0 && params->nr_params == 2);
	gfx_copy(0, 0, 640, 480, 0, 0, 0, PREV_SURFACE);
	if (fill)
		gfx_fill(0, 0, 640, 480, BACK_SURFACE, param_or(params, 1, 0));
	if (mode == 0)
		gfx_copy(0, 0, 640, 480, BACK_SURFACE, 0, 0, 0);
	else
		crossfade_to(BACK_SURFACE);
	if (mode <= 1)
		gfx_copy(0, 0, 640, 480, PREV_SURFACE, 0, 0, BACK_SURFACE);
}

static void nonomura_wait(struct param_list *params)
{
	if (params->nr_params == 0) {
		sys_wait(params);
		return;
	}
	vm_timer_t timer = vm_timer_create();
	vm_timer_t target = timer + vm_expr_param(params, 0);
	while (timer < target && !input_down(INPUT_CTRL)) {
		vm_peek();
		vm_timer_tick(&timer, min(target - timer, 8));
	}
}

static void load_library(const char *name)
{
	struct archive_data *file = asset_mes_load(name);
	if (!file)
		VM_ERROR("Failed to load library \"%s\"", name);
	uint32_t table_size = file->size >= 4 ? 4 + le_get32(file->data, 0) * 4 : 0;
	if (table_size > file->size)
		VM_ERROR("Invalid library \"%s\"", name);
	size_t code_size = file->size - table_size;
	uint8_t *code = xmalloc(code_size + 1); // never freed (subroutines)
	memcpy(code, file->data + table_size, code_size);
	code[code_size] = 0;
	archive_data_release(file);
	struct vm_pointer saved_ip = vm.ip;
	vm.ip.code = code;
	vm.ip.ptr = 0;
	game->vm.exec();
	vm.ip = saved_ip;
}

// System.function[8]: (0, name, off) load a file, (2/3, name) run a library
static void nonomura_load(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0:
	case 1:
		// (0, "", offset, 0, address): the name is at the address (after a load)
		if (debug_on("NN_DEBUG_CG"))
			NOTICE("data file \"%s\" -> %x", name_param(params, 1, 4), (unsigned)param_or(params, 2, 0));
		vm_load_data_file(name_param(params, 1, 4), param_or(params, 2, 0));
		break;
	case 2:
	case 3:
		load_library(vm_string_param(params, 1));
		break;
	default:
		log_unimplemented("System.function", 8, params);
	}
}

// System.function[2]: mouse cursor
static void nonomura_cursor(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0: cursor_show(); break;
	case 1: cursor_hide(); break;
	case 2: {
		unsigned x, y;
		cursor_get_pos(&x, &y);
		mem_set_sysvar16(mes_sysvar16_cursor_x, x);
		mem_set_sysvar16(mes_sysvar16_cursor_y, y);
		break;
	}
	case 3: cursor_set_pos(param_or(params, 1, 0), param_or(params, 2, 0)); break;
	case 5: {
		enum cursor_direction dir = cursor_get_direction();
		cursor_set_direction(CURSOR_DIR_NONE);
		mem_set_var16(18, dir == CURSOR_DIR_DOWN);
		mem_set_var16(25, dir == CURSOR_DIR_UP || dir == CURSOR_DIR_DOWN);
		break;
	}
	case 6:
		break;
	default:
		log_unimplemented("System.function", 2, params);
	}
}

static bool key_down(unsigned key)
{
	switch (key) {
	case 0:  return input_down(INPUT_ACTIVATE);
	case 1:  return input_down(INPUT_CANCEL);
	case 2:  return input_down(INPUT_UP);
	case 3:  return input_down(INPUT_DOWN);
	case 4:  return input_down(INPUT_LEFT);
	case 5:  return input_down(INPUT_RIGHT);
	case 6:  return input_down(INPUT_SHIFT);
	case 7:  return input_down(INPUT_CTRL);
	case 8:  return input_down(INPUT_SPACE);
	case 9:  return input_down(INPUT_BACKSPACE);
	case 10: return input_down(INPUT_PAGE_UP);
	case 11: return input_down(INPUT_PAGE_DOWN);
	}
	return false;
}

static void nonomura_check_input(struct param_list *params)
{
	handle_events();
	set_result(key_down(vm_expr_param(params, 0)) == !!param_or(params, 1, 1));
}

/*
 * Sound. AI5WIN.INI [Music]/[Effect]/[Voice] Volume is 0..255 in this game.
 * Voice (AI5WIN.exe 0x42bce0): ignored while System.flags & 0x100 is off.
 */
static char bgm_queued[STRING_PARAM_SIZE];
static char voice_queued[STRING_PARAM_SIZE];
static bool voice_pending = false;

static bool setting_enabled(const char *section, const char *key)
{
	const char *v = config_ini_get(section, key);
	return !v || atoi(v) != 0;
}

static void apply_volume(enum audio_channel ch, const char *section)
{
	const char *v = config_ini_get(section, "Volume");
	int n = v ? atoi(v) : nn_vol_max;
	if (n >= nn_vol_max)
		audio_set_volume(ch, AUDIO_VOLUME_MAX);
	else if (n <= 0)
		audio_set_volume(ch, AUDIO_VOLUME_MIN);
	else
		audio_set_volume(ch, (int)(2000.f * log10f((float)n / nn_vol_max)));
}

static void nonomura_bgm(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0:
		if (setting_enabled("Music", "IsMusic")) {
			// after a load the name is at the address in the 4th parameter
			audio_bgm_play(name_param(params, 1, 3), false);
			apply_volume(AUDIO_CH_BGM, "Music");
		}
		break;
	case 1:
		audio_stop(AUDIO_CH_BGM);
		break;
	case 2:
		audio_fade(AUDIO_CH_BGM, AUDIO_VOLUME_MIN, 1000, true, false);
		break;
	case 3:
		snprintf(bgm_queued, sizeof(bgm_queued), "%s", vm_string_param(params, 1));
		break;
	case 4:
		if (bgm_queued[0] && setting_enabled("Music", "IsMusic")) {
			audio_bgm_play(bgm_queued, false);
			apply_volume(AUDIO_CH_BGM, "Music");
		}
		break;
	case 5:
		// Kakyuusei (2008) music room: is the music still playing (var32[18])
		mem_set_var32(18, audio_is_playing(AUDIO_CH_BGM));
		break;
	default:
		log_unimplemented("System.function", 5, params);
	}
}

static unsigned se_channel(struct param_list *params, unsigned i)
{
	unsigned ch = param_or(params, i, 0);
	return audio_se_channel_valid(ch) ? ch : 0;
}

static void nonomura_se(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0:
		if (setting_enabled("Effect", "IsEffect") && *name_param(params, 1, 3)) {
			audio_se_play(name_param(params, 1, 3), se_channel(params, 2));
			apply_volume(AUDIO_CH_SE(se_channel(params, 2)), "Effect");
		}
		break;
	case 1:
		audio_se_stop(se_channel(params, 1));
		break;
	case 2:
		audio_se_fade(AUDIO_VOLUME_MIN, 1000, true, false, se_channel(params, 1));
		break;
	case 3:
		set_result(audio_is_playing(AUDIO_CH_SE(se_channel(params, 1))));
		break;
	default:
		log_unimplemented("System.function", 6, params);
	}
}

static unsigned voice_serial;
// for the games built on this file: how many voices were started so far
unsigned nonomura_voice_serial(void) { return voice_serial; }

static void voice_play(const char *name)
{
	if (setting_enabled("Voice", "IsVoice")) {
		voice_serial++;
		audio_voice_play(name, 0);
		apply_volume(AUDIO_CH_VOICE0, "Voice");
	}
}

/*
 * For the games built on this file whose messages start the queued voice
 * themselves (Kakyuusei 2008, AI5WIN.exe 0x434b66: System.function[7](3) when
 * the message wait begins): plays the voice queued by function[7](2) and tells
 * whether there was one.
 */
bool nonomura_voice_play_pending(void)
{
	if (!(mem_get_sysvar16(mes_sysvar16_flags) & 0x100) || !voice_pending)
		return false;
	audio_voice_stop(0);
	voice_play(voice_queued);
	voice_pending = false;
	return true;
}

static void nonomura_voice(struct param_list *params)
{
	if (debug_on("NN_DEBUG_VOICE"))
		NOTICE("voice mode %u '%s' flags %x", (unsigned)vm_expr_param(params, 0),
				params->nr_params > 1 && params->params[1].type == MES_PARAM_STRING ? params->params[1].str : "",
				mem_get_sysvar16(mes_sysvar16_flags));
	if (!(mem_get_sysvar16(mes_sysvar16_flags) & 0x100))
		return;
	switch (vm_expr_param(params, 0)) {
	case 0:
		voice_play(vm_string_param(params, 1));
		break;
	case 1:
		audio_voice_stop(0);
		voice_pending = false;
		break;
	case 2:
		snprintf(voice_queued, sizeof(voice_queued), "%s", vm_string_param(params, 1));
		voice_pending = true;
		break;
	case 3:
		if (voice_pending) {
			audio_voice_stop(0);
			voice_play(voice_queued);
		}
		voice_pending = false;
		break;
	case 4:
		set_result(audio_is_playing(AUDIO_CH_VOICE0));
		if (debug_on("NN_DEBUG_VOICE"))
			NOTICE("voice playing = %u", (unsigned)audio_is_playing(AUDIO_CH_VOICE0));
		break;
	case 5:
		set_result(voice_pending);
		break;
	default:
		log_unimplemented("System.function", 7, params);
	}
}

/*
 * Save files (AI5WIN.exe 0x41dc30 [4], 0x4211a0 [24], [26]), in SAVEDAT like
 * the original, or in the launcher's save folder (AI5_SAVE_DIR), where the
 * files of the original SAVEDAT are copied the first time (never written):
 *   FLAG%02u          memory 0..0x2000 (FLAG00: global variables + save list)
 *   SaveData%02u.dat  screen records at the last save point: u32 count +
 *                     30 records of 34 bytes (u16 id, name[20], u16 p[6])
 *   MesSkip.dat       "already read" bits, 2142 bytes
 * Save points: statement 0x17 n sets sysvar32[8] = n and takes a snapshot of
 * the screen records; a loaded game restarts its MES file, which (seeing
 * var4[4002] == 1, set while saving by LIBLARY sub 9) redraws the screen from
 * the records (sub 29) and jumps to the save point with statement 0x18.
 */
// 0x2000 (Nonomura); Kakyuusei (2008) writes 0x3000 (AI5WIN.exe 0x4432a0)
static unsigned nn_flag_size = 0;
#define FLAG_SIZE    (nn_flag_size ? nn_flag_size : VAR4_SIZE * 2)
void nonomura_set_flag_size(unsigned size)
{
	nn_flag_size = size;
}
#define VAR4_START   0x80
#define VAR4_BYTES   VAR4_SIZE
#define SAVE16_START (SYSVAR16_OFF + 200) // sysvar16[100] (0x1180)
#define SAVE8_START  HEAP_OFF             // heap (0x1310)
#define REC_BYTES    34
#define FILE_RECS    30
#define RECS_FILE    0x400
#define MESSKIP_SIZE 2142

// the game's own save folder (Kakyuusei 2008: ELFIMAGE/save)
static const char *nn_orig_save_dir = "SAVEDAT";

void nonomura_set_save_dir(const char *dir)
{
	nn_orig_save_dir = dir;
}

static const char *save_path(const char *fmt, unsigned no)
{
	static char dir[1024] = "";
	static char path[1100];
	char *orig_dir = path_get_icase(nn_orig_save_dir);
	if (!dir[0]) {
		if (savedata_dir()) {
			snprintf(dir, sizeof(dir), "%s", savedata_dir());
		} else {
			if (!orig_dir && mkdir_p(nn_orig_save_dir))
				WARNING("nonomura: cannot create %s", nn_orig_save_dir);
			snprintf(dir, sizeof(dir), "%s", orig_dir ? orig_dir : nn_orig_save_dir);
		}
	}
	char name[64];
	snprintf(name, sizeof(name), fmt, no);
	snprintf(path, sizeof(path), "%s/%s", dir, name);
	char *found = path_get_icase(path);
	if (found) {
		snprintf(path, sizeof(path), "%s", found);
		free(found);
	} else if (savedata_dir() && orig_dir) {
		// first use of the launcher folder: start from the original file
		char src[1100];
		snprintf(src, sizeof(src), "%s/%s", orig_dir, name);
		char *o = path_get_icase(src);
		if (o) {
			size_t size;
			uint8_t *data = file_read(o, &size);
			if (data) {
				FILE *f = file_open_utf8(path, "wb");
				if (f) {
					fwrite(data, size, 1, f);
					fclose(f);
				}
				free(data);
			}
			free(o);
		}
	}
	free(orig_dir);
	return path;
}

// read `size` bytes at `off` of a save file into buf + off (missing: zeros)
static void save_read(const char *path, uint8_t *buf, uint32_t off, size_t size)
{
	memset(buf + off, 0, size);
	FILE *f = file_open_utf8(path, "rb");
	if (!f)
		return;
	if (!fseek(f, off, SEEK_SET) && fread(buf + off, 1, size, f) != size)
		WARNING("nonomura: short save file %s", path);
	fclose(f);
}

// for the games built on this file: read a whole save file (missing: zeros)
void nonomura_read_save_file(const char *fmt, unsigned no, uint8_t *buf, size_t size)
{
	save_read(save_path(fmt, no), buf, 0, size);
}

// write buf[off..off+size] into a save file of `file_size` bytes
static bool save_write(const char *path, const uint8_t *buf, uint32_t off, size_t size,
		size_t file_size)
{
	uint8_t *all = xcalloc(1, file_size);
	FILE *f = file_open_utf8(path, "rb");
	if (f) {
		if (fread(all, 1, file_size, f)) {}
		fclose(f);
	}
	memcpy(all + off, buf + off, size);
	f = file_open_utf8(path, "wb");
	bool ok = f && fwrite(all, file_size, 1, f) == 1;
	if (f)
		fclose(f);
	free(all);
	if (!ok)
		WARNING("nonomura: cannot write %s", path);
	return ok;
}

/*
 * System.function[24]: screen records (for redrawing after a load).
 * 34 bytes each: u16 id, char name[20], u16 p[6]; sorted by id.
 */
#define REC_NAME 20
#define MAX_RECS 512
struct screen_record { uint16_t id; char name[REC_NAME + 1]; uint16_t p[6]; };
static struct screen_record recs[MAX_RECS], recs_snap[MAX_RECS];
static unsigned nr_recs = 0, nr_recs_snap = 0;

static void recs_snapshot(void)
{
	memcpy(recs_snap, recs, nr_recs * sizeof(recs[0]));
	nr_recs_snap = nr_recs;
}

static void recs_add(struct screen_record *r)
{
	if (nr_recs >= MAX_RECS) {
		WARNING("nonomura: too many screen records");
		return;
	}
	unsigned i = nr_recs;
	while (i > 0 && recs[i-1].id > r->id) {
		recs[i] = recs[i-1];
		i--;
	}
	recs[i] = *r;
	nr_recs++;
}

static void recs_remove_id(uint16_t id)
{
	unsigned j = 0;
	for (unsigned i = 0; i < nr_recs; i++) {
		if (recs[i].id != id)
			recs[j++] = recs[i];
	}
	nr_recs = j;
}

static void nonomura_screen_records(struct param_list *params)
{
	switch (param_or(params, 0, 0)) {
	case 0: nr_recs = 0; break;
	case 1: recs_remove_id(param_or(params, 1, 0)); break;
	case 4: {
		struct screen_record r = { .id = param_or(params, 1, 0) };
		snprintf(r.name, sizeof(r.name), "%s", str_param(params, 2));
		for (unsigned k = 0; k < 6; k++)
			r.p[k] = param_or(params, 3 + k, 0);
		recs_add(&r);
		break;
	}
	case 5: {
		unsigned i = param_or(params, 1, 0);
		mem_set_var16(18, i < nr_recs ? recs[i].id : 0xffff);
		break;
	}
	case 6: {
		unsigned i = param_or(params, 1, 0);
		uint32_t dst = param_or(params, 3, 0);
		if (i < nr_recs && dst < sizeof(struct memory) - 32) {
			memset(memory_raw + dst, 0, 32);
			memcpy(memory_raw + dst, recs[i].name, REC_NAME);
		}
		break;
	}
	case 7: {
		unsigned i = param_or(params, 1, 0), k = param_or(params, 2, 0);
		if (i < nr_recs && k < 6)
			mem_set_var16(18, recs[i].p[k]);
		break;
	}
	case 2: { // read the records of a save file
		uint8_t buf[RECS_FILE];
		save_read(save_path("SaveData%02u.dat", param_or(params, 1, 0)), buf, 0, RECS_FILE);
		nr_recs = 0;
		unsigned n = min(le_get32(buf, 0), (uint32_t)FILE_RECS);
		for (unsigned i = 0; i < n; i++) {
			const uint8_t *p = buf + 4 + i * REC_BYTES;
			struct screen_record r = { .id = le_get16(p, 0) };
			memcpy(r.name, p + 2, REC_NAME);
			for (unsigned k = 0; k < 6; k++)
				r.p[k] = le_get16(p, 2 + REC_NAME + k * 2);
			recs[nr_recs++] = r;
		}
		break;
	}
	case 3: { // write the snapshot of the last save point
		uint8_t buf[RECS_FILE] = {0};
		unsigned n = min(nr_recs_snap, (unsigned)FILE_RECS);
		if (nr_recs_snap > FILE_RECS)
			WARNING("nonomura: %u screen records, saving %u", nr_recs_snap, n);
		le_put32(buf, 0, n);
		for (unsigned i = 0; i < n; i++) {
			uint8_t *p = buf + 4 + i * REC_BYTES;
			le_put16(p, 0, recs_snap[i].id);
			memcpy(p + 2, recs_snap[i].name, REC_NAME);
			for (unsigned k = 0; k < 6; k++)
				le_put16(p, 2 + REC_NAME + k * 2, recs_snap[i].p[k]);
		}
		save_write(save_path("SaveData%02u.dat", param_or(params, 1, 0)), buf, 0,
				RECS_FILE, RECS_FILE);
		break;
	}
	default:
		log_unimplemented("System.function", 24, params);
	}
}

/*
 * System.function[14](addr): run the menu entry at addr (draws its text);
 * [20](addr): var32[18] = length of its text; [16](i): menu number.
 */
static void nonomura_draw_string(struct param_list *params)
{
	uint32_t addr = param_or(params, 0, 0);
	if (addr >= sizeof(struct memory))
		return;
	struct vm_pointer saved_ip = vm.ip;
	vm.ip.code = memory_raw;
	vm.ip.ptr = addr;
	game->vm.exec();
	vm.ip = saved_ip;
}

static void nonomura_strlen(struct param_list *params)
{
	uint32_t addr = param_or(params, 0, 0);
	if (addr + 1 >= sizeof(struct memory)) {
		set_result(0);
		return;
	}
	char *str = mem_get_cstring(addr + 1);
	set_result(str ? strlen(str) : 0);
}

static void nonomura_menu_get_no(struct param_list *params)
{
	menu_get_no(param_or(params, 0, 0));
}

static void nonomura_get_time(struct param_list *params)
{
	set_result(vm_get_ticks());
}

// System.function[17](addr): date and time as 7 u16 (year, month, weekday, day, h, m, s)
static void nonomura_get_date(struct param_list *params)
{
	uint32_t addr = param_or(params, 0, 0);
	if (addr + 12 > sizeof(struct memory))
		return;
	time_t t = time(NULL);
	struct tm *tm = localtime(&t);
	// year, month, day, hour, minute, second (the original save list has
	// no day of the week; 6 words, then the memo at +12)
	uint16_t v[6] = { tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday,
		tm->tm_hour, tm->tm_min, tm->tm_sec };
	for (unsigned i = 0; i < 6; i++)
		le_put16(memory_raw, addr + i * 2, v[i]);
}

// System.function[27]: AI5WIN.INI (0, section, key[, default]) -> var16[18]; (1, s, k, v)
static void nonomura_settings(struct param_list *params)
{
	const char *section = vm_string_param(params, 1);
	const char *key = vm_string_param(params, 2);
	if (vm_expr_param(params, 0) == 0) {
		const char *v = config_ini_get(section, key);
		if (debug_on("NN_DEBUG_CONFIG"))
			NOTICE("ini get %s.%s = %s", section, key, v ? v : "(null)");
		mem_set_var16(18, v ? atoi(v) : param_or(params, 3, 0));
	} else {
		char buf[16];
		snprintf(buf, sizeof(buf), "%u", (unsigned)param_or(params, 3, 0));
		config_ini_set(section, key, buf);
	}
}

// not done yet (N3): save data, backlog, read marks, IME
static void nonomura_mem_restore(void);
static unsigned proc_sp;

static void load_game(unsigned no)
{
	if (debug_on("NN_DEBUG_CG"))
		NOTICE("LOAD GAME %u", no);
	save_read(save_path("FLAG%02u", no), memory_raw, 0, FLAG_SIZE);
	game->mem_restore();
	mem_set_sysvar16(mes_sysvar16_flags, mem_get_sysvar16(mes_sysvar16_flags) | 0x8);
	proc_sp = 0;
	vm_load_mes(mem_mes_name());
	vm_flag_on(FLAG_RETURN);
}

// test: NN_DEBUG_SET="2050-2060:1,2020:1" sets var4 values (after loading the common variables)
static void debug_set_var4(void)
{
	const char *e = getenv("NN_DEBUG_SET");
	while (e && *e) {
		unsigned a = strtoul(e, (char**)&e, 10), b = a, v = 0;
		if (*e == '-')
			b = strtoul(e + 1, (char**)&e, 10);
		if (*e == ':')
			v = strtoul(e + 1, (char**)&e, 10);
		for (unsigned i = a; i <= b && i < VAR4_BYTES; i++)
			memory_raw[VAR4_START + i] = v;
		while (*e && *e != ',')
			e++;
		if (*e == ',')
			e++;
	}
}

// AI5_OPEN_ALL=1 (launcher setting): every gallery entry is open: BGM 2000-2019,
// endings 2020-2049, scenes 2050-2059, CG 3000-3119 (not written to the file)
static bool open_all(void);
static bool in_gallery_flags(unsigned i)
{
	return (i >= 2000 && i < 2060) || (i >= 3000 && i < 3120);
}

static void open_all_var4(void)
{
	if (!open_all())
		return;
	for (unsigned i = 0; i < VAR4_BYTES; i++) {
		if (in_gallery_flags(i))
			memory_raw[VAR4_START + i] = 1;
	}
}

static void nonomura_savedata(struct param_list *params)
{
	unsigned op = param_or(params, 0, 0), no = param_or(params, 1, 0);
	unsigned start = param_or(params, 2, 0), count = param_or(params, 3, 0);
	const char *path = save_path("FLAG%02u", no);
	switch (op) {
	case 0:
		load_game(no);
		break;
	case 1:
		if (!save_write(path, memory_raw, 0, FLAG_SIZE, FLAG_SIZE))
			SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING, "저장 실패",
				"저장 폴더에 쓸 수 없습니다.\n"
				"저장소 권한(모든 파일 접근)을 확인하세요.", NULL);
		break;
	case 2:
		save_read(path, memory_raw, VAR4_START, VAR4_BYTES);
		open_all_var4();
		debug_set_var4();
		break;
	case 3: { // merge: the file keeps the larger of each var4 byte
		uint8_t *buf = xcalloc(1, FLAG_SIZE);
		save_read(path, buf, 0, FLAG_SIZE);
		for (unsigned i = 0; i < VAR4_BYTES; i++) {
			if (open_all() && in_gallery_flags(i))
				continue; // opened by the launcher setting: keep what the file has
			buf[VAR4_START + i] = max(buf[VAR4_START + i], memory_raw[VAR4_START + i]);
		}
		save_write(path, buf, VAR4_START, VAR4_BYTES, FLAG_SIZE);
		free(buf);
		break;
	}
	case 5: case 6: case 7: case 8: {
		uint32_t base = op <= 6 ? SAVE16_START : SAVE8_START;
		uint32_t size = op <= 6 ? 2 : 1;
		uint32_t off = base + start * size, len = count * size;
		if (off + len > FLAG_SIZE) {
			WARNING("nonomura: invalid save range %u+%u", start, count);
			break;
		}
		if (op & 1) {
			uint8_t *buf = xcalloc(1, FLAG_SIZE);
			save_read(path, buf, off, len);
			memcpy(memory_raw + off, buf + off, len);
			free(buf);
		} else {
			save_write(path, memory_raw, off, len, FLAG_SIZE);
		}
		break;
	}
	case 9: { // the name of the running MES file
		uint8_t name[0x80] = {0};
		snprintf((char*)name, sizeof(name), "%s", mem_mes_name());
		save_write(path, name, 0, sizeof(name), FLAG_SIZE);
		break;
	}
	default:
		log_unimplemented("System.function", 4, params);
	}
}

/*
 * [19] backlog (AI5WIN.exe 0x41ea50 / 0x41eaf0): 0 clear, 2 end the entry,
 * 3 -> var32[18] = count, 4 n -> var32[18] = address of entry n (the auto
 * mode asks for its length with [20]). The original starts an entry with
 * the first text drawn while System.flags & 0x10 is set and closes it with
 * (2); entries are 1 + the Shift-JIS text + NUL. 6 is a no-op in the
 * original (its viewer is a native window); we show our own, below.
 */
#define BL_ENTRIES MEMORY_BACKLOG_NR_ENTRIES
#define BL_SIZE MEMORY_BACKLOG_DATA_SIZE
static unsigned bl_count = 0, bl_len = 0;
static bool bl_open = false;

static uint8_t *bl_entry(unsigned i)
{
	return memory.backlog + i * BL_SIZE;
}

static bool bl_memory_names;
void nonomura_backlog_memory_names(bool on) { bl_memory_names = on; }

static void bl_add_text(const char *text)
{
	// text run from memory (menu entries, the backlog itself) is not logged
	// (Kakyuusei 2008 prints the speaker name from a string held in memory
	// in the middle of a message: log it while an entry is open.)
	if (!(mem_get_sysvar16(mes_sysvar16_flags) & 0x10) ||
			(vm.ip.code == memory_raw && !(bl_memory_names && bl_open)))
		return;
	if (!bl_open) {
		if (bl_count == BL_ENTRIES) {
			memmove(bl_entry(0), bl_entry(1), (BL_ENTRIES - 1) * BL_SIZE);
			bl_count--;
		}
		memset(bl_entry(bl_count), 0, BL_SIZE);
		bl_entry(bl_count)[0] = 0x01;
		bl_len = 0;
		bl_open = true;
	}
	size_t n = strlen(text);
	if (1 + bl_len + n + 1 > BL_SIZE)
		n = BL_SIZE - 2 - bl_len;
	memcpy(bl_entry(bl_count) + 1 + bl_len, text, n);
	bl_len += n;
}

unsigned nonomura_backlog_count(void) { return bl_count; }
// entry i (0 = oldest) as UTF-8, caller frees
char *nonomura_backlog_entry_utf8(unsigned i)
{
	if (i >= bl_count)
		return strdup("");
	string u = ai5_cstring_to_utf8_mixed((const char*)bl_entry(i) + 1);
	char *r = strdup(u);
	string_free(u);
	return r;
}

unsigned nonomura_backlog_last_chars(void)
{
	unsigned e = bl_open ? bl_count : bl_count ? bl_count - 1 : 0;
	const uint8_t *p = bl_entry(e) + 1;
	unsigned n = 0;
	while (*p && p < bl_entry(e) + BL_SIZE) {
		p += (*p >= 0x81) ? 2 : 1;
		n++;
	}
	return n;
}

/*
 * Our own modal screens (backlog, settings): drawn into overlay 2 over the
 * game screen. Text is drawn on a scratch surface and keyed onto it.
 */
static unsigned utf8_next(const char **p);
static unsigned ms_width(const char *utf8)
{
	unsigned w = 0;
	while (*utf8)
		w += gfx_text_size_char(utf8_next(&utf8));
	return w;
}

static void ms_begin(void)
{
	SDL_Surface *ov = gfx_get_overlay(2);
	SDL_CALL(SDL_FillRect, ov, NULL, SDL_MapRGBA(ov->format, 0, 0, 0, 215));
	gfx_fill(0, 0, 640, 480, FADE_SURFACE, 0);
	gfx_text_set_colors(0, 0xffffff);
	gfx_text_set_size(20, 0);
}

static void ms_rect(int x, int y, int w, int h, int r, int g, int b)
{
	SDL_Surface *ov = gfx_get_overlay(2);
	SDL_Rect rc = { x, y, w, h };
	SDL_CALL(SDL_FillRect, ov, &rc, SDL_MapRGBA(ov->format, r, g, b, 235));
}

static void ms_text(int x, int y, const char *utf8)
{
	while (*utf8)
		x += gfx_text_draw_glyph(x, y, FADE_SURFACE, utf8_next(&utf8));
}

static void ms_flush(void)
{
	SDL_Surface *ts = gfx_get_surface(FADE_SURFACE), *ov = gfx_get_overlay(2);
	SDL_CALL(SDL_SetColorKey, ts, SDL_TRUE, SDL_MapRGB(ts->format, 0, 0, 0));
	SDL_CALL(SDL_BlitSurface, ts, NULL, ov, NULL);
	SDL_CALL(SDL_SetColorKey, ts, SDL_FALSE, 0);
	gfx_overlay_enable(2);
	gfx_screen_dirty();
}

static void ms_end(void)
{
	gfx_overlay_disable(2);
	gfx_screen_dirty();
	gfx_text_set_size(mem_get_sysvar16(mes_sysvar16_font_height), 0);
	gfx_text_set_colors(fill_color, text_color_cur);
}

static bool ms_click_in(unsigned cx, unsigned cy, int x, int y, int w, int h)
{
	return (int)cx >= x && (int)cx < x + w && (int)cy >= y && (int)cy < y + h;
}

// for the games built on this file: the backlog viewer and the settings screen
void nonomura_settings_screen(void);

// for the games built on this file: the modal screen helpers (dim = darken the game)
void nonomura_ms_begin(bool dim)
{
	ms_begin();
	if (!dim) {
		SDL_Surface *ov = gfx_get_overlay(2);
		SDL_CALL(SDL_FillRect, ov, NULL, SDL_MapRGBA(ov->format, 0, 0, 0, 0));
	}
}
void nonomura_ms_rect(int x, int y, int w, int h, int r, int g, int b) { ms_rect(x, y, w, h, r, g, b); }
void nonomura_ms_text(int x, int y, const char *utf8) { ms_text(x, y, utf8); }
unsigned nonomura_ms_width(const char *utf8) { return ms_width(utf8); }
void nonomura_ms_flush(void) { ms_flush(); }
void nonomura_ms_end(void) { ms_end(); }

// number of characters of the newest backlog entry (the auto advance delay)
unsigned nonomura_backlog_last_chars(void);

// backlog viewer ([19](6))
struct bl_line { const char *start; unsigned len; int entry; };
#define BL_ROWS 15
#define BL_LINE_H 26
#define BL_TOP 44

static unsigned bl_wrap(struct bl_line *lines, unsigned max_lines, char (*texts)[BL_SIZE * 3])
{
	unsigned nr = 0;
	for (unsigned e = 0; e < bl_count && nr + 2 < max_lines; e++) {
		string utf8 = ai5_cstring_to_utf8_mixed((const char*)bl_entry(e) + 1);
		snprintf(texts[e], BL_SIZE * 3, "%s", utf8);
		string_free(utf8);
		const char *p = texts[e];
		while (*p && nr + 2 < max_lines) {
			const char *start = p;
			unsigned w = 0;
			while (*p) {
				const char *q = p;
				unsigned cw = gfx_text_size_char(utf8_next(&q));
				if (w + cw > 580)
					break;
				w += cw;
				p = q;
			}
			if (p == start)
				utf8_next(&p);
			lines[nr++] = (struct bl_line) { start, p - start, e };
		}
		lines[nr++] = (struct bl_line) { NULL, 0, -1 }; // blank line between entries
	}
	return nr;
}

static void bl_draw(struct bl_line *lines, unsigned nr, int top)
{
	ms_begin();
	ms_rect(0, 0, 640, 36, 40, 40, 70);
	ms_rect(0, 444, 640, 36, 40, 40, 70);
	for (int r = 0; r < BL_ROWS; r++) {
		int i = top + r;
		if (i < 0 || i >= (int)nr || !lines[i].start)
			continue;
		char buf[BL_SIZE * 3];
		memcpy(buf, lines[i].start, lines[i].len);
		buf[lines[i].len] = '\0';
		ms_text(30, BL_TOP + r * BL_LINE_H, buf);
	}
	gfx_text_set_size(18, 0);
	ms_text(250, 8, "▲ 위로");
	ms_text(70, 454, "▼ 아래로");
	ms_text(470, 454, "닫기 (오른쪽 클릭)");
	ms_flush();
}

static void backlog_view(void)
{
	if (!bl_count)
		return;
	static struct bl_line lines[BL_ENTRIES * 16];
	static char texts[BL_ENTRIES][BL_SIZE * 3];
	gfx_text_set_size(20, 0);
	unsigned nr = bl_wrap(lines, ARRAY_SIZE(lines), texts);
	int top = max(0, (int)nr - BL_ROWS), last_top = -1;
	input_wait_until_up(INPUT_CANCEL);
	input_wait_until_up(INPUT_ACTIVATE);
	while (true) {
		if (top != last_top) {
			bl_draw(lines, nr, top);
			last_top = top;
		}
		if (input_down(INPUT_CANCEL))
			break;
		enum cursor_direction dir = cursor_get_direction();
		cursor_set_direction(CURSOR_DIR_NONE);
		int step = 0;
		if (dir == CURSOR_DIR_UP) step = -3;
		else if (dir == CURSOR_DIR_DOWN) step = 3;
		else if (input_down(INPUT_UP)) { step = -1; input_wait_until_up(INPUT_UP); }
		else if (input_down(INPUT_DOWN)) { step = 1; input_wait_until_up(INPUT_DOWN); }
		else if (input_down(INPUT_PAGE_UP)) { step = -BL_ROWS; input_wait_until_up(INPUT_PAGE_UP); }
		else if (input_down(INPUT_PAGE_DOWN)) { step = BL_ROWS; input_wait_until_up(INPUT_PAGE_DOWN); }
		else if (input_down(INPUT_ACTIVATE)) {
			unsigned cx, cy;
			cursor_get_pos(&cx, &cy);
			input_wait_until_up(INPUT_ACTIVATE);
			if (cy < 40) step = -BL_ROWS;
			else if (cy >= 444 && cx < 320) step = BL_ROWS;
			else if (cy >= 444) break;
		}
		if (step > 0 && top >= (int)nr - BL_ROWS && dir == CURSOR_DIR_DOWN)
			break; // wheel past the end closes it
		top = max(0, min(max(0, (int)nr - BL_ROWS), top + step));
		vm_peek();
		vm_delay(16);
	}
	input_wait_until_up(INPUT_CANCEL);
	ms_end();
}

void nonomura_backlog_view(void) { backlog_view(); }

static void nonomura_backlog(struct param_list *params)
{
	switch (param_or(params, 0, 0)) {
	case 0:
		bl_count = 0;
		bl_len = 0;
		bl_open = false;
		break;
	case 1: break;
	case 2:
		if (bl_open) {
			bl_open = false;
			if (bl_count < BL_ENTRIES)
				bl_count++;
		}
		break;
	case 3: set_result(bl_count); break;
	case 4: {
		unsigned n = param_or(params, 1, 0);
		set_result(n < bl_count ? (uint32_t)(bl_entry(n) - memory_raw) : 0);
		break;
	}
	case 6: backlog_view(); break;
	default: log_unimplemented("System.function", 19, params);
	}
}

/*
 * Settings ([28](2); the original opens a native window with setting.gcc).
 * Values are the INI settings in memory; changes are also written to
 * CONFIG.TXT ("Section.Key=value") next to the save files and read at start.
 */
enum { OPT_STEP, OPT_BOOL };
struct nn_opt { const char *label, *section, *key; int kind, def; };
static const struct nn_opt nn_opts_nonomura[] = {
	{ "음악 크기",            "Music",      "Volume",     OPT_STEP, 255 },
	{ "효과음 크기",          "Effect",     "Volume",     OPT_STEP, 255 },
	{ "음성 크기",            "Voice",      "Volume",     OPT_STEP, 255 },
	{ "음성",                 "Voice",      "IsVoice",    OPT_BOOL, 1 },
	{ "자동 진행",            "MsgMode",    "AutoMes",    OPT_BOOL, 0 },
	{ "자동 진행 빠르기",     "MsgMode",    "Speed",      OPT_STEP, 128 },
	{ "읽은 대사 건너뛰기",   "MsgMode",    "OneMes",     OPT_BOOL, 0 },
	{ "클릭하면 자동 진행 멈춤", "MsgMode", "AutoCancel", OPT_BOOL, 0 },
	{ "화면 전환 효과",       "DispEffect", "Play",       OPT_BOOL, 1 },
};
// Kakyuusei (2008): volumes are 0..10 in AI5WIN.INI, the message settings are in [Msg]
static const struct nn_opt nn_opts_k2008[] = {
	{ "음악 크기",            "Music",      "Volume",       OPT_STEP, 10 },
	{ "효과음 크기",          "Effect",     "Volume",       OPT_STEP, 10 },
	{ "음성 크기",            "Voice",      "Volume",       OPT_STEP, 10 },
	{ "음성",                 "Voice",      "IsVoice",      OPT_BOOL, 1 },
	{ "자동 진행",            "Msg",        "IsAutoMes",    OPT_BOOL, 0 },
	{ "자동 진행 빠르기",     "Msg",        "AutoMesSpeed", OPT_STEP, 5 },
	{ "읽은 대사 건너뛰기",   "Msg",        "IsOneMes",     OPT_BOOL, 0 },
	// only used by the original looking settings screen (kakyuusei2008_config.c)
	{ "음악",                 "Music",      "IsMusic",      OPT_BOOL, 1 },
	{ "효과음",               "Effect",     "IsEffect",     OPT_BOOL, 1 },
	{ "티나 음성",            "Voice",      "TINA",         OPT_BOOL, 1 },
	{ "화면 효과 속도",       "DispEffect", "IsPlay",       OPT_STEP, 0 },
};
static const struct nn_opt *nn_opts = nn_opts_nonomura;
static unsigned nn_nr_opts = ARRAY_SIZE(nn_opts_nonomura);
#define NR_OPTS nn_nr_opts

void nonomura_use_kakyuusei2008_options(void)
{
	nn_opts = nn_opts_k2008;
	nn_nr_opts = ARRAY_SIZE(nn_opts_k2008);
	nn_vol_max = 10;
}

static int opt_get(unsigned i)
{
	const char *v = config_ini_get(nn_opts[i].section, nn_opts[i].key);
	return v ? atoi(v) : nn_opts[i].def;
}

static void opt_set(unsigned i, int v)
{
	char buf[16];
	snprintf(buf, sizeof(buf), "%d", v);
	config_ini_set(nn_opts[i].section, nn_opts[i].key, buf);
}

static void config_save(void)
{
	FILE *f = file_open_utf8(save_path("CONFIG.TXT", 0), "wb");
	if (!f)
		return;
	for (unsigned i = 0; i < NR_OPTS; i++)
		fprintf(f, "%s.%s=%d\n", nn_opts[i].section, nn_opts[i].key, opt_get(i));
	fclose(f);
}

static void config_load(void)
{
	static bool done = false;
	if (done)
		return;
	done = true;
	FILE *f = file_open_utf8(save_path("CONFIG.TXT", 0), "rb");
	if (!f)
		return;
	char line[128];
	while (fgets(line, sizeof(line), f)) {
		char *dot = strchr(line, '.'), *eq = strchr(line, '=');
		if (!dot || !eq || eq < dot)
			continue;
		*dot = '\0';
		*eq = '\0';
		eq[1 + strcspn(eq + 1, "\r\n")] = '\0';
		config_ini_set(line, dot + 1, eq + 1);
		if (debug_on("NN_DEBUG_CONFIG"))
			NOTICE("config %s.%s=%s", line, dot + 1, eq + 1);
	}
	fclose(f);
}

static void opts_apply(void)
{
	apply_volume(AUDIO_CH_BGM, "Music");
	apply_volume(AUDIO_CH_VOICE0, "Voice");
	for (unsigned k = 0; k < 3; k++)
		apply_volume(AUDIO_CH_SE(k), "Effect");
	uint16_t flags = mem_get_sysvar16(mes_sysvar16_flags);
	if (nn_vol_max == 255) {
		const char *play = config_ini_get("DispEffect", "Play");
		flags = (play && atoi(play) == 1) ? (flags | 0x2000) : (flags & ~0x2000);
	}
	mem_set_sysvar16(mes_sysvar16_flags, flags);
}

// 0..255 volumes and the speed are shown as 0..10
static int opt_step(int v) { return (v * 10 + nn_vol_max / 2) / nn_vol_max; }

#define OPT_ROW_H 38
#define OPT_TOP 46
static void opt_adjust(unsigned i, int dir)
{
	int v = opt_get(i);
	if (nn_opts[i].kind == OPT_BOOL)
		v = !v;
	else
		v = max(0, min(10, opt_step(v) + dir)) * nn_vol_max / 10;
	opt_set(i, v);
	opts_apply();
	config_save();
}

static void opts_draw(unsigned sel)
{
	ms_begin();
	ms_text(30, 10, "환경 설정");
	for (unsigned i = 0; i < NR_OPTS; i++) {
		int y = OPT_TOP + i * OPT_ROW_H;
		if (i == sel)
			ms_rect(16, y - 4, 608, OPT_ROW_H - 2, 70, 40, 40);
		ms_text(30, y, nn_opts[i].label);
		char buf[16];
		if (nn_opts[i].kind == OPT_BOOL)
			snprintf(buf, sizeof(buf), "%s", opt_get(i) ? "켜기" : "끄기");
		else
			snprintf(buf, sizeof(buf), "%d", opt_step(opt_get(i)));
		ms_text(420, y, "◀");
		ms_text(480 - (int)ms_width(buf) / 2, y, buf);
		ms_text(560, y, "▶");
	}
	ms_rect(480, 436, 140, 36, 40, 40, 70);
	ms_text(520, 442, "닫기");
	ms_flush();
}

static void settings_screen(void)
{
	unsigned sel = 0;
	bool redraw = true;
	input_wait_until_up(INPUT_CANCEL);
	input_wait_until_up(INPUT_ACTIVATE);
	while (true) {
		if (redraw)
			opts_draw(sel);
		redraw = false;
		if (input_down(INPUT_CANCEL))
			break;
		if (input_down(INPUT_UP)) {
			sel = (sel + NR_OPTS - 1) % NR_OPTS;
			input_wait_until_up(INPUT_UP);
			redraw = true;
		} else if (input_down(INPUT_DOWN)) {
			sel = (sel + 1) % NR_OPTS;
			input_wait_until_up(INPUT_DOWN);
			redraw = true;
		} else if (input_down(INPUT_LEFT)) {
			opt_adjust(sel, -1);
			input_wait_until_up(INPUT_LEFT);
			redraw = true;
		} else if (input_down(INPUT_RIGHT)) {
			opt_adjust(sel, 1);
			input_wait_until_up(INPUT_RIGHT);
			redraw = true;
		} else if (input_down(INPUT_ACTIVATE)) {
			unsigned cx, cy;
			cursor_get_pos(&cx, &cy);
			input_wait_until_up(INPUT_ACTIVATE);
			if (ms_click_in(cx, cy, 480, 436, 140, 36))
				break;
			for (unsigned i = 0; i < NR_OPTS; i++) {
				int y = OPT_TOP + i * OPT_ROW_H - 4;
				if (!ms_click_in(cx, cy, 16, y, 608, OPT_ROW_H - 2))
					continue;
				sel = i;
				if (nn_opts[i].kind == OPT_BOOL || ms_click_in(cx, cy, 400, y, 100, OPT_ROW_H))
					opt_adjust(i, -1);
				else if (ms_click_in(cx, cy, 520, y, 100, OPT_ROW_H))
					opt_adjust(i, 1);
				redraw = true;
			}
		}
		vm_peek();
		vm_delay(16);
	}
	input_wait_until_up(INPUT_CANCEL);
	ms_end();
}

void nonomura_settings_screen(void) { settings_screen(); }

// for the games built on this file: apply the volumes and write CONFIG.TXT
void nonomura_options_commit(void)
{
	opts_apply();
	config_save();
}

static uint8_t mes_skip[MESSKIP_SIZE];

static void nonomura_read_flags(struct param_list *params)
{
	unsigned n = param_or(params, 1, 0);
	switch (param_or(params, 0, 0)) {
	case 0: save_read(save_path("MesSkip.dat", 0), mes_skip, 0, MESSKIP_SIZE); break;
	case 1: save_write(save_path("MesSkip.dat", 0), mes_skip, 0, MESSKIP_SIZE, MESSKIP_SIZE); break;
	case 2: memset(mes_skip, 0, MESSKIP_SIZE); break;
	case 3:
		if (n / 8 < MESSKIP_SIZE)
			mes_skip[n / 8] |= 0x80 >> (n % 8);
		break;
	case 4:
		mem_set_var16(18, debug_on("NN_DEBUG_READALL") ||
				(n / 8 < MESSKIP_SIZE && (mes_skip[n / 8] & (0x80 >> (n % 8)))));
		break;
	default: log_unimplemented("System.function", 26, params);
	}
}

/*
 * [15] (x, y, offset): hit test against an area table in file data
 * (AI5WIN.exe 0x40f9d0): records of u16 {id, x1, y1, x2, y2}, inclusive,
 * ending with id 0xffff -> var16[18] = id of the first hit, or 0xffff.
 */
static void nonomura_sys15(struct param_list *params)
{
	unsigned x = param_or(params, 0, 0);
	unsigned y = param_or(params, 1, 0);
	uint32_t off = param_or(params, 2, 0);
	uint16_t result = 0xffff;
	for (; off + 10 <= MEMORY_FILE_DATA_SIZE; off += 10) {
		const uint8_t *r = memory.file_data + off;
		uint16_t id = le_get16(r, 0);
		if (id == 0xffff)
			break;
		if (x >= le_get16(r, 2) && x <= le_get16(r, 6)
				&& y >= le_get16(r, 4) && y <= le_get16(r, 8)) {
			result = id;
			break;
		}
	}
	if (debug_on("NN_DEBUG_HIT"))
		NOTICE("hit (%u,%u) -> %x", x, y, result);
	mem_set_var16(18, result);
}

/*
 * [28] (AI5WIN.exe 0x41f1f0): sets the application's request (+0x98) that
 * the main loop handles: 0 -> 0x40 back to the title, 1 -> 0x10 quit,
 * 2 -> 0x20 the settings dialog (also the window menu bar commands,
 * 0x40b3f0). Used by the system menu (LIBLARY sub 6).
 */
// back to the title (System[28](0)); also for the system menu of Kakyuusei (2008)
void nonomura_goto_title(char *mes)
{
	for (unsigned i = 0; i < NR_REGIONS; i++)
		regions[i].visible = false;
	for (unsigned k = 0; k < AX_STREAMS; k++) {
		ax[k].state = 0xff;
		ax[k].running = false;
	}
	proc_sp = 0;
	audio_stop(AUDIO_CH_BGM);
	audio_se_stop(0);
	audio_voice_stop(0);
	regions_compose();
	vm_load_mes(mes);
	vm_flag_on(FLAG_RETURN);
}

static void nonomura_sys28(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0:
		nonomura_goto_title((char*)"main.mes");
		break;
	case 1:
		if (gfx_confirm_quit())
			sys_exit(0);
		break;
	case 2:
		settings_screen();
		break;
	default:
		log_unimplemented("System.function", 28, params);
	}
}

/*
 * [22] memo input (AI5WIN.exe 0x41ede0, the save memo, LIBLARY sub 33):
 *   (0, max) start, (1) stop, (2) -> var16[18] = 1 if text was entered,
 *   (3) -> var16[18] (composition state, 0 here), (4, addr, max) copy the
 *   entered text to addr -> var16[18] = bytes, (5, x, y, w, h, addr) where
 *   the input is. We take SDL text input; Hangul becomes the Shift-JIS code
 *   the Korean patch draws it for, other characters their full-width form.
 */
static bool ime_on = false;
static char ime_text[256];
// LIBLARY sub 33 stops and restarts the input after every character it takes:
// text typed in between is kept
#define IME_RESTART_MS 300
static uint32_t ime_stop_time = 0;

static bool ime_capturing(void)
{
	return ime_on || SDL_GetTicks() - ime_stop_time < IME_RESTART_MS;
}

static bool nonomura_handle_event(SDL_Event *e)
{
	if (!ime_capturing() || e->type != SDL_TEXTINPUT)
		return false;
	size_t len = strlen(ime_text);
	snprintf(ime_text + len, sizeof(ime_text) - len, "%s", e->text.text);
	return true;
}

static unsigned utf8_next(const char **p)
{
	const uint8_t *s = (const uint8_t*)*p;
	unsigned u, n;
	if (s[0] < 0x80) { u = s[0]; n = 1; }
	else if ((s[0] & 0xe0) == 0xc0 && s[1]) { u = ((s[0] & 0x1f) << 6) | (s[1] & 0x3f); n = 2; }
	else if ((s[0] & 0xf0) == 0xe0 && s[1] && s[2]) {
		u = ((s[0] & 0x0f) << 12) | ((s[1] & 0x3f) << 6) | (s[2] & 0x3f); n = 3;
	} else if ((s[0] & 0xf8) == 0xf0 && s[1] && s[2] && s[3]) {
		u = ((s[0] & 0x07) << 18) | ((s[1] & 0x3f) << 12) | ((s[2] & 0x3f) << 6) | (s[3] & 0x3f);
		n = 4;
	} else { u = 0xfffd; n = 1; }
	*p += n;
	return u;
}

// one character in the game's 2-byte encoding, 0 if it has none
static unsigned ime_char_code(unsigned u)
{
	if (u == ' ')
		u = 0x3000;
	else if (u > ' ' && u < 0x7f)
		u += 0xfee0; // full width
	unsigned c = sjis_remap_from_unicode(u);
	if (!c && !(u >= 0xac00 && u <= 0xd7a3))
		c = unicode_to_sjis(u);
	return c >= 0x8140 ? c : 0;
}

static void nonomura_ime(struct param_list *params)
{
	if (debug_on("NN_DEBUG_IMELOG") && param_or(params, 0, 0) != 2)
		NOTICE("[22](%u) text \"%s\"", (unsigned)param_or(params, 0, 0), ime_text);
	switch (param_or(params, 0, 0)) {
	case 0:
		if (!ime_capturing()) {
			ime_text[0] = 0;
			// testing: NN_DEBUG_IME="text" is typed when the input starts
			const char *t = getenv("NN_DEBUG_IME");
			if (t)
				snprintf(ime_text, sizeof(ime_text), "%s", t);
		}
		ime_on = true;
		SDL_StartTextInput();
		break;
	case 1:
		// (the text input itself stays on until it is really over)
		ime_on = false;
		ime_stop_time = SDL_GetTicks();
		break;
	case 2:
		handle_events();
		mem_set_var16(18, ime_text[0] != 0);
		break;
	case 3:
		mem_set_var16(18, 0);
		break;
	case 4: {
		uint32_t addr = param_or(params, 1, 0);
		unsigned max = param_or(params, 2, 0), n = 0;
		const char *p = ime_text;
		while (*p && n + 2 <= max && addr + n + 2 <= sizeof(struct memory)) {
			unsigned c = ime_char_code(utf8_next(&p));
			if (!c)
				continue;
			memory_raw[addr + n] = c >> 8;
			memory_raw[addr + n + 1] = c & 0xff;
			n += 2;
		}
		ime_text[0] = 0;
		mem_set_var16(18, n);
		break;
	}
	case 5: {
		SDL_Rect r = { param_or(params, 1, 0), param_or(params, 2, 0),
			param_or(params, 3, 0), param_or(params, 4, 0) };
		SDL_SetTextInputRect(&r);
		break;
	}
	default:
		log_unimplemented("System.function", 22, params);
	}
}

#define SYS_LOG(n) static void nonomura_sys##n(struct param_list *params) \
	{ log_unimplemented("System.function", n, params); }
SYS_LOG(23)

/*
 * Util (AI5WIN.exe 0x411330), (n, ...):
 *   0 (x, y)              display offset (screen shake)
 *   1 (src, x, y, w, h)   fade the rectangle from surface src onto the screen
 *   3/4 (x, y, w, h, dir, mask) mask wipes from the back buffer with NN.bin
 *   5 (0)                 show the message window as a menu: hide 0 if
 *                         visible, show 1; (5, 1) hide 1
 *   6 (x, y, w, h, surf)  alpha 0x80 on surface rows (the code overruns the
 *                         rectangle: everything from row y+h-1 up to row 0)
 *   9 (0/1)               window menu bar items (ignored)
 *   10 (0) region 7 for a dialog, (1) var16[18] = its result (ignored)
 */
static void util_fade_rect(struct param_list *params)
{
	unsigned src = param_or(params, 1, 0);
	int x = (int16_t)param_or(params, 2, 0), y = (int16_t)param_or(params, 3, 0);
	int w = (int16_t)param_or(params, 4, 0), h = (int16_t)param_or(params, 5, 0);
	gfx_copy(x, y, w, h, 0, x, y, FADE_SURFACE);
	vm_timer_t timer = vm_timer_create();
	for (unsigned a = 0; a < 256; a += 16) {
		if (input_down(INPUT_SHIFT) || input_down(INPUT_CTRL))
			break;
		gfx_copy(x, y, w, h, FADE_SURFACE, x, y, 0);
		gfx_blend(x, y, w, h, src, x, y, 0, a);
		vm_peek();
		vm_timer_tick(&timer, 15);
	}
	gfx_copy(x, y, w, h, src, x, y, 0);
}

static void util_mask_wipe(struct param_list *params)
{
	int x = (int16_t)param_or(params, 1, 0), y = (int16_t)param_or(params, 2, 0);
	int w = (int16_t)param_or(params, 3, 0), h = (int16_t)param_or(params, 4, 0);
	unsigned mask_no = param_or(params, 6, 0);
	char name[16];
	snprintf(name, sizeof(name), "%02u.bin", mask_no);
	struct archive_data *msk = asset_data_load(name);
	if (!msk || msk->size < 640 * 480 || !clip(0, &x, &y, &w, &h)) {
		if (msk)
			archive_data_release(msk);
		gfx_copy(0, 0, 640, 480, BACK_SURFACE, 0, 0, 0);
		return;
	}
	bool reverse = param_or(params, 5, 0) == 1;
	SDL_Surface *dst = gfx_get_surface(0), *src = gfx_get_surface(BACK_SURFACE);
	unsigned bpp = dst->format->BytesPerPixel;
	vm_timer_t timer = vm_timer_create();
	const unsigned step = 16;
	for (unsigned t = step; t < 256 + step && !input_down(INPUT_CTRL); t += step) {
		unsigned lo = t - step, hi = min(t, 256u);
		SDL_LockSurface(dst);
		SDL_LockSurface(src);
		for (int yy = y; yy < y + h; yy++) {
			const uint8_t *m = msk->data + yy * 640;
			uint8_t *d = (uint8_t*)dst->pixels + yy * dst->pitch;
			const uint8_t *sp = (const uint8_t*)src->pixels + yy * src->pitch;
			for (int xx = x; xx < x + w; xx++) {
				unsigned v = reverse ? 255 - m[xx] : m[xx];
				if (v >= lo && v < hi)
					memcpy(d + xx * bpp, sp + xx * bpp, bpp);
			}
		}
		SDL_UnlockSurface(src);
		SDL_UnlockSurface(dst);
		gfx_dirty(0, x, y, w, h);
		vm_peek();
		vm_timer_tick(&timer, 16);
	}
	archive_data_release(msk);
	gfx_copy(x, y, w, h, BACK_SURFACE, x, y, 0);
}

/*
 * Title menu (Util 10; AI5WIN.exe class with vtable 0x45190c: init 0x42d100,
 * update 0x42d440, activate 0x42d500, up/down 0x42cd90/0x42ce00).
 * Items: 0 start, then 1 load (var4[4008]), 2 CG (4013), 3 scenes (4014),
 * 4 music (4015), 5 ending (4011) when their flag is 1. Buttons are 408x36
 * at x 116, centered for 6; images in surface 4 (titile_pt.gcc) at
 * (0, (item * 3 + state) * 36), state 0 normal, 1 highlighted, 2 pressed.
 * Result: var16[18] = item + 1.
 */
#define TM_X 116
#define TM_W 408
#define TM_H 36

static bool open_all(void)
{
	const char *v = getenv("AI5_OPEN_ALL");
	return v && *v == '1';
}

static void title_button(unsigned i, unsigned item, int y0, unsigned state)
{
	int y = y0 + i * TM_H;
	int sy = (item * 3 + state) * TM_H;
	gfx_copy(0, sy, TM_W, TM_H, 4, TM_X, y, TITLE_SURFACE);
	alpha_copy(0, sy, TM_W, TM_H, 4, TM_X, y, TITLE_SURFACE, false);
}

static void util_title_menu(void)
{
	static const unsigned flags[] = { 0, 4008, 4013, 4014, 4015, 4011 };
	unsigned items[6], n = 0;
	for (unsigned i = 0; i < 6; i++) {
		if (!flags[i] || mem_get_var4(flags[i]) == 1 || open_all())
			items[n++] = i;
	}
	int y0 = ((6 - n) * TM_H) / 2 + 244;
	gfx_fill(0, 0, SCREEN_W, SCREEN_H, TITLE_SURFACE, 0);
	alpha_fill(0, 0, SCREEN_W, SCREEN_H, TITLE_SURFACE, 0);
	for (unsigned i = 0; i < n; i++)
		title_button(i, items[i], y0, 0);
	if (getenv("NN_DEBUG_DUMP4"))
		SDL_SaveBMP(gfx_get_surface(4), getenv("NN_DEBUG_DUMP4"));
	regions[7].used = regions[7].visible = true;
	regions[7].x1 = TM_X;
	regions[7].y1 = y0;
	regions[7].x2 = TM_X + TM_W;
	regions[7].y2 = y0 + n * TM_H;
	regions_compose();

	int sel = -1;
	unsigned prev_x = ~0u, prev_y = ~0u;
	int result = -1;
	while (result < 0) {
		unsigned mx, my;
		cursor_get_pos(&mx, &my);
		int hover = sel;
		if (mx != prev_x || my != prev_y) {
			prev_x = mx;
			prev_y = my;
			hover = -1;
			if ((int)mx >= TM_X && (int)mx < TM_X + TM_W && (int)my >= y0
					&& (int)my < y0 + (int)n * TM_H)
				hover = (my - y0) / TM_H;
		}
		if (input_down(INPUT_UP)) {
			hover = sel <= 0 ? 0 : sel - 1;
			input_wait_until_up(INPUT_UP);
		} else if (input_down(INPUT_DOWN)) {
			hover = sel < 0 ? 0 : min(sel + 1, (int)n - 1);
			input_wait_until_up(INPUT_DOWN);
		}
		if (hover != sel) {
			if (sel >= 0)
				title_button(sel, items[sel], y0, 0);
			sel = hover;
			if (sel >= 0)
				title_button(sel, items[sel], y0, 1);
			regions_compose();
		}
		if (input_down(INPUT_ACTIVATE) && sel >= 0) {
			title_button(sel, items[sel], y0, 2);
			regions_compose();
			input_wait_until_up(INPUT_ACTIVATE);
			result = items[sel] + 1;
			break;
		}
		vm_peek();
		vm_delay(16);
	}
	regions[7].visible = false;
	regions_compose();
	mem_set_var16(18, result);
}

static void nonomura_util(struct param_list *params)
{
	switch (param_or(params, 0, 0)) {
	case 0: // screen shake: where the screen is shown
		gfx_display_offset_x = (int32_t)param_or(params, 1, 0);
		gfx_display_offset_y = (int32_t)param_or(params, 2, 0);
		gfx_screen_dirty();
		gfx_update();
		break;
	case 1:
		util_fade_rect(params);
		break;
	case 3:
	case 4:
		util_mask_wipe(params);
		break;
	case 5:
		if (param_or(params, 1, 0) == 0) {
			if (regions[0].visible)
				regions[0].visible = false;
			regions[1].visible = true;
		} else {
			regions[1].visible = false;
		}
		regions_compose();
		break;
	case 6: {
		int y = (int16_t)param_or(params, 2, 0), h = (int16_t)param_or(params, 4, 0);
		unsigned s = param_or(params, 5, 0);
		alpha_fill(0, 0, SCREEN_W, y + h, s, 0x80);
		surface_changed(s);
		break;
	}
	case 9:
		break;
	case 10:
		if (param_or(params, 1, 0) == 1)
			util_title_menu();
		break;
	default:
		log_unimplemented("Util", param_or(params, 0, 0), params);
	}
}

static void nonomura_stmt_util(void)
{
	struct param_list params = {0};
	game->vm.read_params(&params);
	if (unlikely(params.nr_params < 1))
		VM_ERROR("Util without parameters");
	// through the game table: Kakyuusei (2008) replaces it
	game->util[0](&params);
}

static void nonomura_defmenu(void)
{
	vm_stmt_defmenu();
	mem_set_sysvar16(mes_sysvar16_nr_menu_entries, menu_count_entries());
}

/*
 * menuexec(n): procedures 0-9 of the current subroutine are the menu
 *   8 = init, 9 = update, 2 = activate, 3 = cancel, 4-7 = up/down/left/right.
 * The menu ends when System.flags & 0x4 is set.
 */
static unsigned menu_depth = 0;
static void menu_proc(unsigned n)
{
	if (n != 9 && debug_on("NN_DEBUG_MENU"))
		NOTICE("menu[%u] proc %u (var16[9]=%x var16[13]=%u)", menu_depth, n,
				mem_get_var16(9), mem_get_var16(13));
	vm_call_procedure(n);
}

static void nonomura_menuexec(void)
{
	struct param_list params = {0};
	game->vm.read_params(&params);
	menu_reset();
	menu_depth++;
	unsigned act_seen = input_press_count(INPUT_ACTIVATE);
	unsigned cancel_seen = input_press_count(INPUT_CANCEL);
	menu_proc(8);
	while (!vm_flag_is_on(FLAG_MENU_RETURN) && !vm_flag_is_on(FLAG_RETURN)) {
		menu_proc(9);
		if (vm_flag_is_on(FLAG_MENU_RETURN))
			break;
		// count presses too: a quick click can come and go while a
		// nested menu (e.g. the save dialog) is busy drawing
		unsigned act = input_press_count(INPUT_ACTIVATE);
		unsigned cancel = input_press_count(INPUT_CANCEL);
		if (debug_on("NN_DEBUG_MENU") && (act != act_seen || cancel != cancel_seen))
			NOTICE("menu[%u] presses %u/%u seen %u/%u", menu_depth, act, cancel, act_seen, cancel_seen);
		if (input_down(INPUT_ACTIVATE) || act != act_seen) {
			act_seen = act;
			// a tap moves the cursor and clicks at once: update the
			// item under the cursor first (procedure 9 hit-tests)
			menu_proc(9);
			if (vm_flag_is_on(FLAG_MENU_RETURN))
				break;
			menu_proc(2);
			input_wait_until_up(INPUT_ACTIVATE);
			act_seen = input_press_count(INPUT_ACTIVATE);
		} else if (input_down(INPUT_CANCEL) || cancel != cancel_seen) {
			cancel_seen = cancel;
			menu_proc(3);
			input_wait_until_up(INPUT_CANCEL);
			cancel_seen = input_press_count(INPUT_CANCEL);
		} else if (input_down(INPUT_UP)) {
			menu_proc(4);
			input_wait_until_up(INPUT_UP);
		} else if (input_down(INPUT_DOWN)) {
			menu_proc(5);
			input_wait_until_up(INPUT_DOWN);
		} else if (input_down(INPUT_LEFT)) {
			menu_proc(6);
			input_wait_until_up(INPUT_LEFT);
		} else if (input_down(INPUT_RIGHT)) {
			menu_proc(7);
			input_wait_until_up(INPUT_RIGHT);
		} else {
			vm_peek();
			vm_delay(16);
		}
	}
	menu_depth--;
}

// statement 0x17 n: save point (sysvar32[8] = n); 0x18 expr: jump to save point
static void nonomura_stmt_save_point(void)
{
	uint32_t n = le_get32(vm.ip.code, vm.ip.ptr);
	vm.ip.ptr += 4;
	mem_set_sysvar32(8, n);
	recs_snapshot();
	if (getenv("AI5_LOG_MES"))
		NOTICE("save point %u", n);
}

static void nonomura_stmt_jump_save_point(void)
{
	uint32_t n = vm_eval();
	if (n >= vm_mes_table_size) {
		WARNING("nonomura: invalid save point %u", n);
		return;
	}
	vm.ip.ptr = vm_mes_table[n];
}

static void nonomura_mem_restore(void)
{
	mem_set_sysvar16_ptr(SYSVAR16_OFF);
	mem_set_sysvar32(mes_sysvar32_memory, offsetof(struct memory, mem16));
	mem_set_sysvar32(mes_sysvar32_menu_entry_addresses,
		offsetof(struct memory, menu_entry_addresses));
	mem_set_sysvar32(mes_sysvar32_menu_entry_numbers,
		offsetof(struct memory, menu_entry_numbers));
	// work areas of the original engine (files are loaded at file_data + 0)
	mem_set_sysvar32(mes_sysvar32_data_offset, 0x300000);
	mem_set_sysvar32(mes_sysvar32_mpx_offset, 0x380000);
	mem_set_sysvar32(mes_sysvar32_cg_offset, offsetof(struct memory, file_data) + 0x400000);
	mem_set_sysvar16(0, HEAP_OFF);
}

static void nonomura_mem_init(void)
{
	memory_ptr.mes_name = memory_raw;
	memory_ptr.var4 = memory_raw + VAR4_OFF;
	memory_ptr.system_var16_ptr = memory_raw + SV16_PTR_OFF;
	memory_ptr.var16 = memory_raw + VAR16_OFF;
	memory_ptr.system_var16 = memory_raw + SYSVAR16_OFF;
	memory_ptr.var32 = memory_raw + VAR32_OFF;
	memory_ptr.system_var32 = memory_raw + SYSVAR32_OFF;
	vm_args = (uint32_t*)(memory_raw + ARGS_OFF);

	mem_set_sysvar16(mes_sysvar16_text_start_x, 0);
	mem_set_sysvar16(mes_sysvar16_text_start_y, 0);
	mem_set_sysvar16(mes_sysvar16_text_end_x, 640);
	mem_set_sysvar16(mes_sysvar16_text_end_y, 480);
	game->mem_restore();

	// debugging: NN_DEBUG_SET="4016:1,4008:1" sets var4 values at start
	const char *set = getenv("NN_DEBUG_SET");
	while (set && *set) {
		unsigned i, v;
		if (sscanf(set, "%u:%u", &i, &v) == 2 && i < VAR4_SIZE)
			memory_raw[VAR4_OFF + i] = v;
		set = strchr(set, ',');
		if (set)
			set++;
	}

	config_load();
	// AI5WIN.exe 0x405770
	mem_set_sysvar16(23, BACK_SURFACE);
	uint16_t flags = mem_get_sysvar16(mes_sysvar16_flags) | 0x402 | 0x8000;
	const char *play = config_ini_get("DispEffect", "Play");
	if (play && atoi(play) == 1)
		flags |= 0x2000;
	mem_set_sysvar16(mes_sysvar16_flags, flags);
}

static void nonomura_init(void)
{
	// test: start a scene directly (AI5_REDIRECT_MES): MAIN.MES would load the library
	if (getenv("NN_TEST_LIB"))
		load_library("liblary.lib");
	for (unsigned i = 0; i < NR_SURFACES; i++)
		alpha_get(i);
	// the window background is transparent until text is drawn
	memset(alpha_get(6), 0, SW(6) * SH(6));
	memset(alpha_get(3), 0, SW(3) * SH(3));
	memset(alpha_get(7), 0, SW(7) * SH(7));
}

static void nonomura_game_update(void)
{
	ax_update();
	nonomura_update();
	// memo input over: hide the on-screen keyboard (Android)
	if (!ime_capturing() && SDL_IsTextInputActive())
		SDL_StopTextInput();
}

/*
 * 0x19 / 0x1a: LIBLARY wraps every call of a sub that defines its own
 * procedures and runs menuexec (subs 6, 32, 34) with these, so the caller's
 * menu keeps working afterwards: save / restore the procedure table.
 * (Inferred from the scripts; the original handlers are methods +0x58/+0x5c
 * of the interpreter object, not identified.)
 */
#define NR_PROC_STACK 8
static struct vm_pointer proc_stack[NR_PROC_STACK][VM_MAX_PROCEDURES];

static void stmt_push_procedures(void)
{
	if (proc_sp >= NR_PROC_STACK) {
		WARNING("nonomura: procedure stack overflow");
		return;
	}
	memcpy(proc_stack[proc_sp++], vm.procedures, sizeof(vm.procedures));
}

static void stmt_pop_procedures(void)
{
	if (!proc_sp) {
		WARNING("nonomura: procedure stack underflow");
		return;
	}
	memcpy(vm.procedures, proc_stack[--proc_sp], sizeof(vm.procedures));
}

struct game game_nonomura = {
	.id = GAME_NONOMURA,
	.surface_sizes = {
		[0 ... NR_SURFACES - 1] = { 640, 480 },
		[7] = { 840, 581 }, // mwaku.gcc: window frame, choice lines, menu buttons
		[1] = { 656, 2048 }, // animation sheets (opan.gcc 640x1840, g80an.gcc 592x1984, ...)
		[4] = { 640, 648 },  // titile_pt.gcc 408x646: six title buttons x three states
		[9] = { 656, 480 },  // sl_pt.gcc 656x464: save screen parts
		[NR_SURFACES ... 19] = { 0, 0 },
	},
	.bpp = 24,
	.var4_size = NN_VAR4_SIZE,
	.mem16_size = NN_MEM16_SIZE,
	.mem_init = nonomura_mem_init,
	.mem_restore = nonomura_mem_restore,
	.init = nonomura_init,
	.update = nonomura_game_update,
	.handle_event = nonomura_handle_event,
	.draw_text_zen = nonomura_draw_text,
	.draw_text_han = nonomura_draw_text,
	.vm = VM_AI5,
	.expr_op = {
		DEFAULT_EXPR_OP,
		[0xf3] = vm_expr_cflag,
		[0xf5] = vm_expr_eflag,
		[0xf6] = vm_expr_arg_const,
		[0xf7] = vm_expr_arg_expr,
		[0xf8] = vm_expr_var32,
		[0xf9] = vm_expr_ptr32_get32,
	},
	.stmt_op = {
		[0x01] = vm_stmt_txt_no_log,
		[0x02] = vm_stmt_str_no_log,
		[0x03] = vm_stmt_set_flag_const16,
		[0x04] = vm_stmt_set_var16_const8,
		[0x05] = vm_stmt_set_flag_expr,
		[0x06] = vm_stmt_ptr16_set8,
		[0x07] = vm_stmt_ptr16_set16,
		[0x08] = vm_stmt_ptr32_set32,
		[0x09] = vm_stmt_set_arg_const,
		[0x0a] = vm_stmt_set_arg_expr,
		[0x0b] = vm_stmt_jz,
		[0x0c] = vm_stmt_jmp,
		[0x0d] = vm_stmt_sys,
		[0x0e] = vm_stmt_mesjmp,
		[0x0f] = vm_stmt_mescall,
		[0x10] = nonomura_defmenu,
		[0x11] = vm_stmt_call,
		[0x12] = nonomura_stmt_util,
		[0x13] = vm_stmt_line,
		[0x14] = vm_stmt_defproc,
		[0x15] = nonomura_menuexec,
		[0x16] = vm_stmt_set_var32_const8,
		[0x17] = nonomura_stmt_save_point,
		[0x18] = nonomura_stmt_jump_save_point,
		[0x19] = stmt_push_procedures,
		[0x1a] = stmt_pop_procedures,
		[0x1b] = vm_stmt_skip_params,
		[0x1c] = vm_stmt_defsub,
		[0x1d] = vm_stmt_callsub,
		[0x1f] = vm_stmt_skip_dword,
	},
	.sys = {
		[0]  = nonomura_set_font_size,
		[1]  = nonomura_print_number,
		[2]  = nonomura_cursor,
		[3]  = nonomura_ax,
		[4]  = nonomura_savedata,
		[5]  = nonomura_bgm,
		[6]  = nonomura_se,
		[7]  = nonomura_voice,
		[8]  = nonomura_load,
		[9]  = nonomura_load_image,
		[10] = nonomura_present,
		[11] = nonomura_graphics,
		[12] = nonomura_wait,
		[13] = nonomura_set_colors,
		[14] = nonomura_draw_string,
		[15] = nonomura_sys15,
		[16] = nonomura_menu_get_no,
		[17] = nonomura_get_date,
		[18] = nonomura_check_input,
		[19] = nonomura_backlog,
		[20] = nonomura_strlen,
		[21] = nonomura_regions,
		[22] = nonomura_ime,
		[23] = nonomura_sys23,
		[24] = nonomura_screen_records,
		[25] = nonomura_pic_cache,
		[26] = nonomura_read_flags,
		[27] = nonomura_settings,
		[28] = nonomura_sys28,
		[29] = nonomura_get_time,
	},
	.util = {
		[0 ... GAME_MAX_UTIL-1] = nonomura_util,
	},
	.flags = {
		// engine-only: 0x8000 is not "return" in AI5WIN.exe (set at start,
		// cleared while a menu bar dialog is open) and the scripts set it right
		// before jump(); 0x0800 is not used by any script
		[FLAG_RETURN] = 0x0800,
		[FLAG_MENU_RETURN] = 0x0004,
		[FLAG_WAIT_KEYUP] = FLAG_ALWAYS_ON,
	},
};
