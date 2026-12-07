/* Copyright (C) 2026 ai5-sdl2 Korean port contributors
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
 * 河原崎家の一族 (Kawarazaki-ke no Ichizoku, elf 2003, AI.exe).
 *
 * "AIWIN" script format (same family as Shuusaku): AIW statements with the
 * differences found in AI.exe (docs/handoff-kawarazaki-ko.md):
 *   - scripts start with an address table (u32 count + count * u32)
 *   - parameter / expression lists end with 0xfe or 0xff
 *   - text is NUL terminated, system variables are 32-bit
 *   - 24-bit graphics (gcc.ARC), 13 surfaces larger than the 640x480 screen
 *
 * Step 5 of the port plan: boot, run the scripts, title screen. Everything
 * is written so that the later steps (message window, selection, sound,
 * save/load, extras) can be added without changing the memory layout.
 */

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <string.h>
#include <strings.h>

#include "nulib.h"
#include "nulib/little_endian.h"
#include "nulib/file.h"
#include "ai5/arc.h"
#include "ai5/cg.h"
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
#include "savedata.h"
#include "sys.h"
#include "texthook.h"
#include "vm.h"
#include "vm_private.h"

/*
 * Memory layout. The first VAR32+VAR16+VAR4 part is exactly what the original
 * writes to FLAG%04u (0x10f0 = 4336 bytes), so original saves can be read.
 */
#define MES_NAME_SIZE 32
#define NR_VAR32      26
#define NR_VAR16      600
#define VAR4_SIZE     3000   // two 4-bit flags per byte
#define VAR32_OFF     MES_NAME_SIZE
#define VAR16_OFF     (VAR32_OFF + NR_VAR32 * 4)
#define VAR4_OFF      (VAR16_OFF + NR_VAR16 * 2)
#define SAVE_SIZE     (VAR4_OFF + VAR4_SIZE)
#define NR_SYSVAR     300
#define SYSVAR_OFF    SAVE_SIZE   // 32-bit system variables, not saved
#define MEM16_SIZE    (SYSVAR_OFF + NR_SYSVAR * 4)
_Static_assert(SAVE_SIZE == 0x10f0);
_Static_assert(MEM16_SIZE <= MEMORY_MEM16_MAX_SIZE);

// system variables (indices used by the scripts)
enum {
	SV_TEXT_X = 0,      // text cursor (x, y)
	SV_TEXT_Y = 1,
	SV_AREA_X1 = 2,     // text area (x1, y1, x2, y2)
	SV_AREA_Y1 = 3,
	SV_AREA_X2 = 4,
	SV_AREA_Y2 = 5,
	SV_CG_X = 8,        // last loaded picture (x, y, w, h)
	SV_CG_Y = 9,
	SV_CG_W = 10,
	SV_CG_H = 11,
	SV_DST_SURFACE = 12,
	SV_BGM_NO = 56,
};

// surfaces: 0..12 follow AI.exe, 13.. are ours
#define NR_SURFACES 13
#define SURF_SCREEN 0
#define SURF_MSGWIN 6
#define SURF_TITLE  7
#define SURF_BACKUP 13   // what is under the message window
#define SURF_WORK   14
#define SURF_SELPARTS 15 // selparts.gcc (choice frame), loaded at start
#define SURF_FRONT  16   // what the player currently sees
#define SURF_NEW    17   // transition target
#define SURF_SAVE   18   // surface 0 while a transition draws into it
#define SURF_ALT_PT 19   // cg_pt.gcc: Korean buttons for the scene gallery
// surfaces the original STARTUP.MES loads once: 9 sl_pt.gcc (save/load screen
// parts), 10 setting.gcc, 11 menu.gcc (system menu buttons + logo)
#define SURF_SLPT   9
#define SURF_SETTING 10
#define SURF_MENU   11
#define SURF_BKLOG  12   // backlog.gcc: scroll bar column, speaker icon, thumb
#define NR_ALL_SURFACES 20

#define SCREEN_W 640
#define SCREEN_H 480

// message window (Util 1/2)
#define MSGWIN_Y 376
#define MSGWIN_H 104

#define FONT_SIZE  16
#define LINE_SPACE 20
// the script gives the bottom of the first line; glyphs are drawn from the top
#define TEXT_TOP_OFFSET 18

static inline uint32_t sv(unsigned i)
{
	return le_get32(memory_raw + SYSVAR_OFF, i * 4);
}

static inline void sv_set(unsigned i, uint32_t v)
{
	le_put32(memory_raw + SYSVAR_OFF, i * 4, v);
}

static uint32_t sv_clamp_index(unsigned i)
{
	if (unlikely(i >= NR_SYSVAR))
		VM_ERROR("Invalid system variable index: %u", i);
	return i;
}

static void kz_mem_init(void)
{
	memory_ptr.mes_name = memory_raw;
	memory_ptr.var32 = memory_raw + VAR32_OFF;
	memory_ptr.var16 = memory_raw + VAR16_OFF;
	memory_ptr.var4 = memory_raw + VAR4_OFF;
	// we do not use the shared 16-bit system variable accessors
	memory_ptr.system_var16 = memory_raw + SYSVAR_OFF;
	memory_ptr.system_var16_ptr = memory_raw + SYSVAR_OFF;
	memory_ptr.system_var32 = memory_raw + SYSVAR_OFF;
}

/*
 * Alpha planes. AI.exe's surfaces carry the mask of the GCC pictures; ours are
 * RGB24, so the mask is kept next to each surface.
 */
static uint8_t *alpha_plane[NR_ALL_SURFACES];

static SDL_Surface *surf(unsigned i)
{
	return gfx_get_surface(i);
}

static void alpha_init(void)
{
	for (unsigned i = 0; i < NR_ALL_SURFACES; i++) {
		SDL_Surface *s = surf(i);
		if (!s)
			continue;
		alpha_plane[i] = xmalloc(s->w * s->h);
		memset(alpha_plane[i], 255, s->w * s->h);
	}
}

static inline uint8_t *px(SDL_Surface *s, int x, int y)
{
	return (uint8_t*)s->pixels + y * s->pitch + x * 3;
}

static bool clip_rect(SDL_Surface *src, int *sx, int *sy, int *w, int *h,
		SDL_Surface *dst, int *dx, int *dy)
{
	if (*sx < 0) { *w += *sx; *dx -= *sx; *sx = 0; }
	if (*sy < 0) { *h += *sy; *dy -= *sy; *sy = 0; }
	if (*dx < 0) { *w += *dx; *sx -= *dx; *dx = 0; }
	if (*dy < 0) { *h += *dy; *sy -= *dy; *dy = 0; }
	if (*sx + *w > src->w) *w = src->w - *sx;
	if (*sy + *h > src->h) *h = src->h - *sy;
	if (*dx + *w > dst->w) *w = dst->w - *dx;
	if (*dy + *h > dst->h) *h = dst->h - *dy;
	return *w > 0 && *h > 0;
}

/*
 * Copy a rectangle. With `masked`, the source mask is applied (soft alpha),
 * otherwise pixels and mask are copied as they are.
 */
static bool msgwin_visible = false;

static void kz_copy_ex(int sx, int sy, int w, int h, unsigned si, int dx, int dy,
		unsigned di, bool masked, unsigned gain)
{
	SDL_Surface *src = surf(si), *dst = surf(di);
	if (!src || !dst)
		VM_ERROR("Invalid surface: %u -> %u", si, di);
	static int log = -1;
	if (log < 0)
		log = getenv("KZ_LOG") != NULL;
	if (log)
		NOTICE("copy%s %u(%d,%d) %dx%d -> %u(%d,%d)", masked ? "_masked" : "", si, sx, sy, w, h, di, dx, dy);
	if (!clip_rect(src, &sx, &sy, &w, &h, dst, &dx, &dy))
		return;
	uint8_t *sa = alpha_plane[si], *da = alpha_plane[di];
	// overlapping copy inside one surface: go bottom up when needed
	bool rev = (si == di && dy > sy);
	for (int r = 0; r < h; r++) {
		int row = rev ? h - 1 - r : r;
		uint8_t *sp = px(src, sx, sy + row);
		uint8_t *dp = px(dst, dx, dy + row);
		uint8_t *sap = sa + (sy + row) * src->w + sx;
		uint8_t *dap = da + (dy + row) * dst->w + dx;
		if (!masked) {
			memmove(dp, sp, w * 3);
			memmove(dap, sap, w);
			continue;
		}
		for (int c = 0; c < w; c++, sp += 3, dp += 3) {
			unsigned a = sap[c];
			// AI.exe 0x41b160 also skips pure green
			if (sp[0] == 0 && sp[1] == 255 && sp[2] == 0)
				continue;
			if (gain != 255)
				a = a * gain / 255;
			if (a == 0)
				continue;
			if (a == 255) {
				dp[0] = sp[0]; dp[1] = sp[1]; dp[2] = sp[2];
				dap[c] = 255;
			} else {
				dp[0] += ((int)sp[0] - dp[0]) * (int)a / 255;
				dp[1] += ((int)sp[1] - dp[1]) * (int)a / 255;
				dp[2] += ((int)sp[2] - dp[2]) * (int)a / 255;
				unsigned na = dap[c] + (255 - dap[c]) * a / 255;
				dap[c] = na;
			}
		}
	}
	gfx_dirty(di, dx, dy, w, h);
}

static void kz_copy(int sx, int sy, int w, int h, unsigned si, int dx, int dy,
		unsigned di, bool masked)
{
	kz_copy_ex(sx, sy, w, h, si, dx, dy, di, masked, 255);
}

static void kz_fill(int x, int y, int w, int h, unsigned i, uint32_t color)
{
	SDL_Surface *s = surf(i);
	if (!s)
		VM_ERROR("Invalid surface: %u", i);
	int sx = x, sy = y, dx = x, dy = y;
	if (!clip_rect(s, &sx, &sy, &w, &h, s, &dx, &dy))
		return;
	x = dx; y = dy;
	uint8_t r = (color >> 16) & 0xff, g = (color >> 8) & 0xff, b = color & 0xff;
	for (int row = 0; row < h; row++) {
		uint8_t *p = px(s, x, y + row);
		for (int c = 0; c < w; c++, p += 3) {
			p[0] = r; p[1] = g; p[2] = b;
		}
		memset(alpha_plane[i] + (y + row) * s->w + x, 255, w);
	}
	gfx_dirty(i, x, y, w, h);
}

/*
 * Draw a decoded CG into a surface (pixels replaced, mask kept in the plane).
 */
static void kz_draw_cg(unsigned i, struct cg *cg)
{
	SDL_Surface *s = surf(i);
	if (!s)
		VM_ERROR("Invalid surface: %u", i);
	int cx = cg->metrics.x, cy = cg->metrics.y;
	int w = cg->metrics.w, h = cg->metrics.h;
	for (int row = 0; row < h; row++) {
		int y = cy + row;
		if (y < 0 || y >= (int)s->h)
			continue;
		const uint8_t *sp = cg->pixels + (size_t)row * w * 4;
		for (int c = 0; c < w; c++, sp += 4) {
			int x = cx + c;
			if (x < 0 || x >= (int)s->w)
				continue;
			uint8_t *dp = px(s, x, y);
			dp[0] = sp[0]; dp[1] = sp[1]; dp[2] = sp[2];
			alpha_plane[i][y * s->w + x] = sp[3];
		}
	}
	gfx_dirty(i, cx, cy, w, h);
}

// "name.bmp" in the scripts is "name.gcc" in gcc.ARC
static void load_cg_surface(const char *script_name, unsigned i)
{
	char name[64];
	snprintf(name, sizeof(name), "%s", script_name);
	char *dot = strrchr(name, '.');
	if (dot && !strcasecmp(dot, ".bmp"))
		strcpy(dot, ".gcc");
	struct cg *cg = asset_cg_load(name);
	if (!cg) {
		WARNING("Failed to load CG \"%s\"", name);
		return;
	}
	kz_draw_cg(i, cg);
	// the script copies the picture with these (x, y, w, h)
	sv_set(SV_CG_X, cg->metrics.x);
	sv_set(SV_CG_Y, cg->metrics.y);
	sv_set(SV_CG_W, cg->metrics.w);
	sv_set(SV_CG_H, cg->metrics.h);
	cg_free(cg);
}

/*
 * Script reading. vm.c keeps its readers private, so we read from vm.ip.
 */
static inline uint8_t rd8(void)
{
	return vm.ip.code[vm.ip.ptr++];
}

static inline uint8_t peek8(void)
{
	return vm.ip.code[vm.ip.ptr];
}

static inline uint16_t rd16(void)
{
	uint16_t v = le_get16(vm.ip.code, vm.ip.ptr);
	vm.ip.ptr += 2;
	return v;
}

static inline uint32_t rd32(void)
{
	uint32_t v = le_get32(vm.ip.code, vm.ip.ptr);
	vm.ip.ptr += 4;
	return v;
}

static inline void push(uint32_t v)
{
	vm.stack[vm.stack_ptr++] = v;
	if (unlikely(vm.stack_ptr >= VM_STACK_SIZE))
		VM_ERROR("Stack overflow");
}

static inline uint32_t pop(void)
{
	if (unlikely(!vm.stack_ptr))
		VM_ERROR("Tried to pop from empty stack");
	return vm.stack[--vm.stack_ptr];
}

// 0xfe and 0xff both end a list
static inline bool list_end(uint8_t b)
{
	return (b & 0xfe) == 0xfe;
}

static void kz_read_params(struct param_list *params)
{
	unsigned i = 0;
	while (!list_end(peek8())) {
		if (unlikely(i >= MAX_PARAMS))
			VM_ERROR("Too many parameters");
		if (peek8() == 0xf5) {
			rd8();
			params->params[i].type = MES_PARAM_STRING;
			unsigned n = 0;
			uint8_t c;
			while ((c = rd8()) != 0xff) {
				if (unlikely(n >= STRING_PARAM_SIZE - 1))
					VM_ERROR("String parameter overflowed buffer");
				params->params[i].str[n++] = c;
			}
			params->params[i].str[n] = '\0';
		} else {
			params->params[i].type = MES_PARAM_EXPRESSION;
			params->params[i].val = game->vm.eval();
		}
		i++;
	}
	rd8(); // terminator
	params->nr_params = i;
}

#define PARAMS(name) \
	struct param_list name = {0}; \
	game->vm.read_params(&name);

static uint32_t param(struct param_list *p, unsigned i, uint32_t def)
{
	if (i >= p->nr_params || p->params[i].type != MES_PARAM_EXPRESSION)
		return def;
	return p->params[i].val;
}

// ---- expressions ----

static void expr_sysvar_const(void)
{
	push(sv(sv_clamp_index(rd16())));
}

static void expr_sysvar_expr(void)
{
	push(sv(sv_clamp_index(pop())));
}

static void set_result(uint32_t v)
{
	mem_set_var32(18, v);
}

// ---- statements ----

static void stmt_set_flags_const(void)
{
	uint32_t i = rd16();
	do {
		if (unlikely(i >= VAR4_SIZE * 2))
			VM_ERROR("Invalid flag index: %u", i);
		mem_set_var4_packed(i++, min(game->vm.eval(), 0xf));
	} while (!list_end(peek8()));
	rd8();
}

static void stmt_set_flags_expr(void)
{
	uint32_t i = game->vm.eval();
	do {
		if (unlikely(i >= VAR4_SIZE * 2))
			VM_ERROR("Invalid flag index: %u", i);
		mem_set_var4_packed(i++, min(game->vm.eval(), 0xf));
	} while (!list_end(peek8()));
	rd8();
}

static void stmt_set_var32(void)
{
	uint8_t i = rd8();
	if (unlikely(i >= NR_VAR32))
		VM_ERROR("Invalid var32 index: %u", i);
	mem_set_var32(i, game->vm.eval());
}

static void stmt_set_var16_const(void)
{
	uint32_t i = rd16();
	do {
		if (unlikely(i >= NR_VAR16))
			VM_ERROR("Invalid var16 index: %u", i);
		mem_set_var16(i++, min(game->vm.eval(), 0xffff));
	} while (!list_end(peek8()));
	rd8();
}

static void stmt_set_var16_expr(void)
{
	uint32_t i = game->vm.eval();
	do {
		if (unlikely(i >= NR_VAR16))
			VM_ERROR("Invalid var16 index: %u", i);
		mem_set_var16(i++, min(game->vm.eval(), 0xffff));
	} while (!list_end(peek8()));
	rd8();
}

static void stmt_set_sysvar_const(void)
{
	uint32_t i = rd16();
	do {
		sv_set(sv_clamp_index(i++), game->vm.eval());
	} while (!list_end(peek8()));
	rd8();
}

static void stmt_set_sysvar_expr(void)
{
	uint32_t i = game->vm.eval();
	do {
		sv_set(sv_clamp_index(i++), game->vm.eval());
	} while (!list_end(peek8()));
	rd8();
}

static void stmt_jmp(void)
{
	vm.ip.ptr = rd32();
}

static void stmt_jz(void)
{
	uint32_t val = game->vm.eval();
	uint32_t ptr = rd32();
	if (val != 1)
		vm.ip.ptr = ptr;
}

static void stmt_defproc(void)
{
	uint32_t i = game->vm.eval();
	if (unlikely(i >= VM_MAX_PROCEDURES))
		VM_ERROR("Invalid procedure number: %u", i);
	vm.procedures[i] = vm.ip;
	vm.procedures[i].ptr += 4;
	vm.ip.ptr = rd32();
}

static bool kz_unwinding;
static const uint8_t end_code[8] = { 0xff };

static void stmt_call(void)
{
	PARAMS(params);
	vm_call_procedure(param(&params, 0, 0));
	// a load / return to the title inside the procedure: do not go on here
	if (kz_unwinding) {
		vm.ip.code = (uint8_t*)end_code;
		vm.ip.ptr = 0;
	}
}

static void stmt_util(void)
{
	PARAMS(params);
	if (unlikely(params.nr_params < 1))
		VM_ERROR("Util without parameters");
	uint32_t no = vm_expr_param(&params, 0);
	if (unlikely(no >= GAME_MAX_UTIL))
		VM_ERROR("Invalid Util number: %u", no);
	if (unlikely(!game->util[no])) {
		// log each missing number once and carry on (steps 6-9 fill them in)
		static bool warned[GAME_MAX_UTIL];
		if (!warned[no]) {
			warned[no] = true;
			WARNING("Util.function[%u] not implemented", no);
		}
		return;
	}
	game->util[no](&params);
}

static void stmt_mesjmp(void)
{
	PARAMS(params);
	// test switch KZ_DBG_SET32="i:v,...": var32 values at the first script jump
	static bool dbg_set_done;
	const char *e = getenv("KZ_DBG_SET32");
	if (e && !dbg_set_done) {
		dbg_set_done = true;
		for (const char *p = e; p && *p; p = strchr(p, ',') ? strchr(p, ',') + 1 : NULL) {
			unsigned i, v;
			if (sscanf(p, "%u:%u", &i, &v) == 2 && i < NR_VAR32)
				mem_set_var32(i, v);
		}
	}
	if (getenv("KZ_DBG_PICK"))
		NOTICE("KZJUMP %s v113=%u", vm_string_param(&params, 0), mem_get_var4_packed(113));
	vm_mesjmp_aiw(vm_string_param(&params, 0));
}

/*
 * call("name.mes"[, address]): without an address the caller is reloaded
 * afterwards; with one (DEFINE.MES at 0x30000) the file is loaded into memory
 * at that address and stays there, so the procedures it defines keep working.
 * Jump targets are relative to the start of the file, so the code pointer of
 * such a file points at its load address.
 */
static int kz_return_depth = -1; // replay exit: unwind to this call frame only

static void load_mes_at(const char *name, uint32_t addr)
{
	struct archive_data *file = asset_mes_load(name);
	if (!file)
		VM_ERROR("Failed to load MES file \"%s\"", name);
	uint32_t table = file->size >= 4 ? 4 + le_get32(file->data, 0) * 4 : 0;
	if (table > file->size || addr + file->size - table > MEMORY_FILE_DATA_SIZE)
		VM_ERROR("Invalid MES file \"%s\"", name);
	memcpy(memory.file_data + addr, file->data + table, file->size - table);
	archive_data_release(file);
}

static void stmt_mescall(void)
{
	PARAMS(params);
	char name[STRING_PARAM_SIZE];
	snprintf(name, sizeof(name), "%s", vm_string_param(&params, 0));

	if (params.nr_params > 1) {
		struct vm_pointer saved = vm.ip;
		uint32_t addr = param(&params, 1, 0);
		load_mes_at(name, addr);
		vm.ip.code = memory.file_data + addr;
		vm.ip.ptr = 0;
		game->vm.exec();
		if (kz_unwinding)
			return;
		vm.ip = saved;
		return;
	}

	struct vm_mes_call *frame = &vm.mes_call_stack[vm.mes_call_stack_ptr++];
	frame->ip = vm.ip;
	memcpy(frame->mes_name, mem_mes_name(), 31);
	frame->mes_name[31] = '\0';

	vm.ip.ptr = 0;
	vm.ip.code = memory.file_data;
	vm_load_mes(name);
	game->vm.exec();

	if (kz_unwinding && kz_return_depth == vm.mes_call_stack_ptr - 1) {
		// leaving a replayed scene: back in the caller (SCENE.MES)
		kz_unwinding = false;
		kz_return_depth = -1;
	}
	if (kz_unwinding) {
		// a load abandons the whole call chain
		vm.mes_call_stack_ptr--;
		return;
	}
	frame = &vm.mes_call_stack[--vm.mes_call_stack_ptr];
	vm.ip.code = frame->ip.code;
	vm.ip.ptr = frame->ip.ptr;
	vm_load_mes(frame->mes_name);
	frame->ip.ptr = 0;
	frame->ip.code = NULL;
	frame->mes_name[0] = '\0';
}

static void compose_to(unsigned dst);

// ---- showing the screen ----
/*
 * Surface 0 holds the scene only. What the player sees is SURF_FRONT, built by
 * compose_to(): the scene, the message window and the text (kept as a list of
 * glyphs). The script draws freely into surface 0; the picture is shown when
 * the script waits (click, delay, menu) and by the transition Utils.
 */
static void present(void)
{
	compose_to(SURF_FRONT);
}

#define freeze() ((void)0)

// result = old * (255 - a) / 255 + new * a / 255, written to the displayed surface
static void kz_mix(int x, int y, int w, int h, unsigned a)
{
	SDL_Surface *f = surf(SURF_SAVE), *n = surf(SURF_NEW), *d = surf(SURF_FRONT);
	for (int r = 0; r < h; r++) {
		uint8_t *fp = px(f, x, y + r), *np = px(n, x, y + r), *dp = px(d, x, y + r);
		for (int c = 0; c < w * 3; c++)
			dp[c] = (fp[c] * (255 - a) + np[c] * a) / 255;
	}
	gfx_dirty(SURF_FRONT, x, y, w, h);
}

/*
 * Cross-fade the displayed picture to either the scene as it is now (colour < 0,
 * with window and text) or a solid colour, in `ms` milliseconds (Shift/Ctrl skip).
 */
static void transition(int x, int y, int w, int h, int colour, unsigned ms)
{
	if (x < 0) { w += x; x = 0; }
	if (y < 0) { h += y; y = 0; }
	if (x + w > SCREEN_W) w = SCREEN_W - x;
	if (y + h > SCREEN_H) h = SCREEN_H - y;
	if (w <= 0 || h <= 0)
		return;
	kz_copy(0, 0, SCREEN_W, SCREEN_H, SURF_FRONT, 0, 0, SURF_SAVE, false);
	if (colour < 0)
		compose_to(SURF_NEW);
	else
		kz_fill(0, 0, SCREEN_W, SCREEN_H, SURF_NEW, colour);
	unsigned steps = ms / 16;
	vm_timer_t timer = vm_timer_create();
	for (unsigned i = 1; i <= steps && !input_down(INPUT_CTRL) && !input_down(INPUT_SHIFT); i++) {
		kz_mix(x, y, w, h, i * 255 / steps);
		vm_peek();
		vm_timer_tick(&timer, 16);
	}
	kz_mix(x, y, w, h, 255);
	vm_peek();
	// outside the rectangle the new picture appears at once
	kz_copy(0, 0, SCREEN_W, SCREEN_H, SURF_NEW, 0, 0, SURF_FRONT, false);
}

// ---- .ax animations (statement 0x2e) ----
/*
 * AI.exe 0x410570 (statement), animation object vtable 0x493358 (0x409510 load,
 * 0x409900 step, 0x409da0 draw), ticked by a 20 ms timer (0x4096b0).
 *   .ax file (sequence.ARC, up to 0x5a00 bytes): u32 offset[10][32] of the
 *     stream bytecode, draw table at 0x500 {u32 type, sx, sy, w, h, dx, dy}.
 *   bytecode: 0 nop, 1 n wait n ticks, 2 n stall n ticks, 3 restart, 4/0xff end,
 *     5 n .. 6 loop (n = 0: forever), 7 n .. 8 second loop, else u32 draw index.
 *   draw (types 0..2; 3 does nothing): copy the sheet in surface 8 into
 *     surface 1 with its mask (green 0x00ff00 also transparent), then that
 *     rectangle surface 1 -> surface 0.
 *   state: 0 running, 1 stop at the next wait, 3/4 used by waits, 0xff stopped.
 *   statement: ("x.ax", 0) load (all 320 streams reset), (1, g, s) start,
 *     (2, g, s) stop at next wait, (3, g, s) start and wait until it ends,
 *     (4, g, g) stop, (7) all running -> stop at next wait, (10)/(11) stop all.
 *   26 is not handled by the original either.
 * The original keeps animating behind the text; we tick while the game waits
 * (clicks, delays, choices) so the script never sees a half drawn scene.
 */
#define AX_STREAMS (10 * 32)
#define AX_MAX_SIZE 0x5a00
#define AX_TICK_MS 20
#define SURF_AX_SHEET 8
static uint8_t ax_file[AX_MAX_SIZE];
static bool ax_loaded;
static struct {
	uint32_t code;   // offset of the bytecode in ax_file
	unsigned state, ip, wait, stall;
	unsigned loop_ip, loop_n, loop_n0, loop2_ip, loop2_n, loop2_n0;
} ax[AX_STREAMS];
static uint32_t ax_last_tick;
static unsigned nr_glyphs; // text glyphs (defined below)
static bool ax_drawn;
static int ax_dirty[4]; // x0, y0, x1, y1

static struct archive *seq_arc;

static uint32_t ax_u32(uint32_t off)
{
	return off + 4 <= AX_MAX_SIZE ? le_get32(ax_file, off) : 0xffffffff;
}

static bool ax_load(const char *name)
{
	for (unsigned i = 0; i < AX_STREAMS; i++)
		ax[i].state = 0xff;
	ax_loaded = false;
	if (!seq_arc) {
		char *path = path_get_icase("sequence.ARC");
		if (path) {
			seq_arc = archive_open(path, ARCHIVE_RAW);
			free(path);
		}
	}
	struct archive_data *d = seq_arc ? archive_get(seq_arc, name) : NULL;
	if (!d) {
		WARNING("animation not found: %s", name);
		return false;
	}
	memset(ax_file, 0xff, sizeof(ax_file));
	memcpy(ax_file, d->data, min(d->size, (uint32_t)AX_MAX_SIZE));
	archive_data_release(d);
	for (unsigned i = 0; i < AX_STREAMS; i++) {
		memset(&ax[i], 0, sizeof(ax[i]));
		ax[i].code = ax_u32(i * 4);
		ax[i].state = 0xff;
	}
	ax_loaded = true;
	return true;
}

static void ax_draw(uint32_t idx)
{
	uint32_t e = 0x500 + idx * 0x1c;
	if (e + 0x1c > AX_MAX_SIZE)
		return;
	uint32_t type = ax_u32(e);
	int sx = ax_u32(e + 4), sy = ax_u32(e + 8), w = ax_u32(e + 12), h = ax_u32(e + 16);
	int dx = ax_u32(e + 20), dy = ax_u32(e + 24);
	if (type > 2 || w <= 0 || h <= 0)
		return;
	kz_copy(sx, sy, w, h, SURF_AX_SHEET, dx, dy, 1, true);
	kz_copy(dx, dy, w, h, 1, dx, dy, SURF_SCREEN, false);
	if (!ax_drawn) {
		ax_dirty[0] = dx; ax_dirty[1] = dy; ax_dirty[2] = dx + w; ax_dirty[3] = dy + h;
	} else {
		ax_dirty[0] = min(ax_dirty[0], dx);
		ax_dirty[1] = min(ax_dirty[1], dy);
		ax_dirty[2] = max(ax_dirty[2], dx + w);
		ax_dirty[3] = max(ax_dirty[3], dy + h);
	}
	ax_drawn = true;
}

// one tick of a stream (AI.exe 0x409900)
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
	if (at >= AX_MAX_SIZE) {
		ax[i].state = 0xff;
		return;
	}
	uint8_t op = ax_file[at];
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
		ax_draw(ax_u32(at + 1));
		break;
	}
}

static bool ax_any_running(void)
{
	if (!ax_loaded)
		return false;
	for (unsigned i = 0; i < AX_STREAMS; i++) {
		if (ax[i].state != 0xff && ax[i].state != 4)
			return true;
	}
	return false;
}

/*
 * Run the ticks due since the last call and show what changed. Called from the
 * waiting loops; `fast` runs a batch of ticks at once (Ctrl).
 */
static void ax_update(bool fast)
{
	uint32_t now = vm_get_ticks();
	if (!ax_any_running()) {
		ax_last_tick = now;
		return;
	}
	unsigned n = fast ? 50 : (now - ax_last_tick) / AX_TICK_MS;
	if (!n)
		return;
	// the original catches up at most 100 ms
	if (n > 5 && !fast)
		n = 5;
	ax_last_tick = now;
	ax_drawn = false;
	while (n--) {
		for (unsigned i = 0; i < AX_STREAMS; i++) {
			if (ax[i].state != 0xff && ax[i].state != 4)
				ax_step(i);
		}
	}
	if (!ax_drawn)
		return;
	int x0 = max(ax_dirty[0], 0), y0 = max(ax_dirty[1], 0);
	int x1 = min(ax_dirty[2], SCREEN_W), y1 = min(ax_dirty[3], SCREEN_H);
	if (x1 <= x0 || y1 <= y0)
		return;
	if (y1 <= MSGWIN_Y || (!msgwin_visible && nr_glyphs == 0))
		kz_copy(x0, y0, x1 - x0, y1 - y0, SURF_SCREEN, x0, y0, SURF_FRONT, false);
	else
		present();
}

/*
 * Util 34, 1 / 0: wave (AI.exe 0x43e590, frame 0x437270 every 80 ms). Rows
 * 0..478 of surface 1 are copied to surface 0 shifted by cos_table[k] / 6
 * pixels (cos_table[i] = (int)(cos(i * 0.0261799) * 100), so up to 16):
 * right shifts wrap around, left shifts read past x 640, where the script puts
 * a copy of the picture's left part. k runs on from frame to frame (0..479),
 * so the wave moves up a row each frame. 34, 0 only stops the timer.
 */
static bool wave_on;
static int wave_tab[481];
static unsigned wave_idx;
static uint32_t wave_last;

static void wave_start(void)
{
	for (int i = 0; i <= 480; i++)
		wave_tab[i] = (int)(cos(0.026179938333333333 * i) * 100.0);
	wave_idx = 0;
	wave_on = true;
	wave_last = vm_get_ticks();
}

static void wave_frame(void)
{
	SDL_Surface *src = surf(1), *dst = surf(SURF_SCREEN);
	for (int row = 0; row < SCREEN_H - 1; row++) {
		if (wave_idx > 479)
			wave_idx = 0;
		int d = wave_tab[wave_idx++] / 6;
		uint8_t *sp = px(src, 0, row), *dp = px(dst, 0, row);
		if (d < 0) {
			memcpy(dp, sp - d * 3, SCREEN_W * 3);
		} else {
			memcpy(dp + d * 3, sp, (SCREEN_W - d) * 3);
			memcpy(dp, sp + (SCREEN_W - d) * 3, d * 3);
		}
	}
	gfx_dirty(SURF_SCREEN, 0, 0, SCREEN_W, SCREEN_H);
}

static void wave_update(void)
{
	if (!wave_on)
		return;
	uint32_t now = vm_get_ticks();
	if (now - wave_last < 80)
		return;
	wave_last = now;
	wave_frame();
	present();
}

static void util_wave(struct param_list *params)
{
	switch (param(params, 1, 0)) {
	case 1: wave_start(); break;
	case 0xff: break;
	default: wave_on = false; break;
	}
}

// vm_peek() for the waiting loops: also keeps the animations going
static void kz_peek(void)
{
	ax_update(false);
	wave_update();
	vm_peek();
}

static void ax_start(unsigned g, unsigned s, unsigned state)
{
	unsigned i = g * 32 + s;
	if (i >= AX_STREAMS || !ax_loaded)
		return;
	if (!ax_any_running())
		ax_last_tick = vm_get_ticks();
	ax[i].state = state;
}

static void stmt_anim(void)
{
	PARAMS(params);
	if (params.nr_params > 0 && params.params[0].type == MES_PARAM_STRING) {
		ax_load(params.params[0].str);
		return;
	}
	unsigned op = param(&params, 0, 0) & 0xff;
	unsigned g = param(&params, 1, 0) & 0xffff, s = param(&params, 2, 0) & 0xffff;
	unsigned i = g * 32 + s;
	switch (op) {
	case 1:
		ax_start(g, s, 0);
		break;
	case 2:
		if (i < AX_STREAMS)
			ax[i].state = 1;
		break;
	case 3: {
		// start and wait until it ends (AI.exe 0x409c60)
		if (i >= AX_STREAMS || !ax_loaded)
			break;
		present();
		ax_start(g, s, 0);
		unsigned guard = 0;
		while (ax[i].state != 0xff && guard++ < 100000) {
			ax_update(input_down(INPUT_CTRL));
			vm_peek();
			vm_delay(4);
		}
		ax[i].state = 0xff;
		break;
	}
	case 4:
		// the original passes g twice
		if (g * 33 < AX_STREAMS)
			ax[g * 33].state = 0xff;
		break;
	case 7:
		for (unsigned k = 0; k < AX_STREAMS; k++) {
			if (ax[k].state != 0xff)
				ax[k].state = 1;
		}
		break;
	case 10: case 11:
		for (unsigned k = 0; k < AX_STREAMS; k++)
			ax[k].state = 0xff;
		break;
	default:
		break;
	}
}

// ---- text and message window ----

static int ini_int(const char *sec, const char *key, int def)
{
	const char *v = config_ini_get(sec, key);
	return v ? atoi(v) : def;
}

/*
 * The window picture marks its body with pure red; the original fills it with
 * the INI colour ([MESSAGE] BGRED/GREEN/BLUE) mixed into the background by
 * [MESSAGE] MIXED (share of the background, of 255). The frame itself is drawn with its mask.
 */
static void msgwin_draw_frame(unsigned dst_i)
{
	int mixed = ini_int("MESSAGE", "MIXED", 64);
	int col[3] = { ini_int("MESSAGE", "BGRED", 64), ini_int("MESSAGE", "BGGREEN", 64),
		ini_int("MESSAGE", "BGBLUE", 64) };
	SDL_Surface *src = surf(SURF_MSGWIN), *dst = surf(dst_i);
	for (int y = 0; y < MSGWIN_H; y++) {
		uint8_t *sp = px(src, 0, y), *dp = px(dst, 0, MSGWIN_Y + y);
		uint8_t *sa = alpha_plane[SURF_MSGWIN] + y * src->w;
		for (int x = 0; x < SCREEN_W; x++, sp += 3, dp += 3) {
			unsigned a = sa[x];
			if (!a)
				continue;
			if (sp[0] == 255 && sp[1] == 0 && sp[2] == 0) {
				for (int c = 0; c < 3; c++)
					dp[c] += (col[c] - dp[c]) * (255 - mixed) / 255;
			} else {
				for (int c = 0; c < 3; c++)
					dp[c] += ((int)sp[c] - dp[c]) * (int)a / 255;
			}
		}
	}
	gfx_dirty(dst_i, 0, MSGWIN_Y, SCREEN_W, MSGWIN_H);
}

static void msgwin_reset_cursor(void)
{
	sv_set(SV_TEXT_X, sv(SV_AREA_X1));
	sv_set(SV_TEXT_Y, sv(SV_AREA_Y1));
}

static void msgwin_show(void)
{
	msgwin_visible = true;
	msgwin_reset_cursor();
}

static void msgwin_hide(void)
{
	msgwin_visible = false;
}

static uint32_t text_fg = 0xffffff, text_bg = 0;

struct glyph { int16_t x, y; uint32_t ch, fg, bg; };
#define MAX_GLYPHS 2048
static struct glyph glyphs[MAX_GLYPHS];
static unsigned nr_glyphs;

// the text of the message being shown, and the last ones (backlog)
static char cur_text[512]; // UTF-8
#define BACKLOG_MAX 100
static char backlog[BACKLOG_MAX][512];
static char backlog_voice[BACKLOG_MAX][24]; // voice file of the entry ("" = none)
static char cur_voice[24];                  // voice played for the message on screen
static unsigned backlog_count;

// wipe the text (the window stays)
static void msgwin_clear_text(void)
{
	nr_glyphs = 0;
	msgwin_reset_cursor();
}

static void append_utf8(char *buf, size_t size, unsigned ch)
{
	size_t n = strlen(buf);
	if (n + 4 >= size)
		return;
	if (ch < 0x80) {
		buf[n++] = ch;
	} else if (ch < 0x800) {
		buf[n++] = 0xc0 | (ch >> 6);
		buf[n++] = 0x80 | (ch & 0x3f);
	} else {
		buf[n++] = 0xe0 | (ch >> 12);
		buf[n++] = 0x80 | ((ch >> 6) & 0x3f);
		buf[n++] = 0x80 | (ch & 0x3f);
	}
	buf[n] = 0;
}

// the scene + message window + text, into surface `dst`
static void compose_to(unsigned dst)
{
	kz_copy(0, 0, SCREEN_W, SCREEN_H, SURF_SCREEN, 0, 0, dst, false);
	if (msgwin_visible)
		msgwin_draw_frame(dst);
	gfx_text_set_size(FONT_SIZE, 2);
	for (unsigned i = 0; i < nr_glyphs; i++) {
		gfx_text_set_colors(glyphs[i].bg, glyphs[i].fg);
		gfx_text_draw_glyph(glyphs[i].x, glyphs[i].y - TEXT_TOP_OFFSET, dst, glyphs[i].ch);
	}
}

// while choices are collected, text goes here instead of the screen
static char *capture_buf = NULL;
static size_t capture_len = 0;

static void draw_text(const char *_text)
{
	if (capture_buf) {
		size_t n = strlen(_text);
		if (capture_len + n < 255) {
			memcpy(capture_buf + capture_len, _text, n + 1);
			capture_len += n;
		}
		return;
	}
	texthook_push(_text);

	const uint8_t *text = (const uint8_t*)_text;

	bool sjis = ai5_text_looks_sjis((const char*)text);
	if (sjis) {
		const char *ko = ai5_text_translate_sjis((const char*)text);
		if (ko) {
			text = (const uint8_t*)ko;
			sjis = false;
		}
	}

	int x1 = sv(SV_AREA_X1), x2 = sv(SV_AREA_X2);
	int x = sv(SV_TEXT_X), y = sv(SV_TEXT_Y);
	while (*text) {
		int ch;
		bool zen = ai5_char_is_2byte_enc(*text, sjis);
		text = (const uint8_t*)ai5_char_to_unicode_enc((const char*)text, &ch, sjis);
		int w = zen ? FONT_SIZE : FONT_SIZE / 2;
		if (x + w > x2) {
			x = x1;
			y += LINE_SPACE;
		}
		if (nr_glyphs < MAX_GLYPHS)
			glyphs[nr_glyphs++] = (struct glyph) { x, y, ch, text_fg, text_bg };
		append_utf8(cur_text, sizeof(cur_text), ch);
		x += w;
	}
	sv_set(SV_TEXT_X, x);
	sv_set(SV_TEXT_Y, y);
}

// NUL terminated text at the current position
static void read_and_draw_text(void)
{
	char str[VM_TXT_BUF_SIZE];
	unsigned n = 0;
	uint8_t c;
	while ((c = rd8()) != 0) {
		if (unlikely(n >= sizeof(str) - 1))
			VM_ERROR("Text too long");
		str[n++] = c;
	}
	str[n] = '\0';
	draw_text(str);
}

static void stmt_txt(void)
{
	read_and_draw_text();
}

// text without the 0x00 prefix: the first byte is part of the text
static void unprefixed_text(void)
{
	uint8_t op = peek8();
	if (op < 0x40)
		VM_ERROR("Statement 0x%02x not implemented (at %08x)", op, vm.ip.ptr);
	read_and_draw_text();
}

static void stmt_set_text_color(void)
{
	PARAMS(params);
	text_fg = param(&params, 0, 0xffffff);
	text_bg = param(&params, 1, 0);
}

static void backlog_add(void);

static void stmt_text_clear(void)
{
	PARAMS(params);
	backlog_add();
	msgwin_clear_text();
}

static void dbg_sl_wait(void);

static void system_menu(void);

static bool dbg_fast; // KZ_DBG_GOTO
static bool fade_mode;
static bool wave_on;

/*
 * A right click while a scene (var4[160]) or an ending (var4[161]) is replayed
 * from the galleries ends it (AI.exe 0x43f170): window hidden, screen faded
 * to black, then back to SCENE.MES after its call / to ENDING.MES.
 */
static bool replay_exit(void)
{
	bool scene = mem_get_var4_packed(160) == 1, ending = mem_get_var4_packed(161) == 1;
	if (!scene && !ending)
		return false;
	int depth = -1;
	if (scene) {
		for (int i = vm.mes_call_stack_ptr - 1; i >= 0; i--) {
			if (!strcasecmp(vm.mes_call_stack[i].mes_name, "SCENE.MES")) {
				depth = i;
				break;
			}
		}
		if (depth < 0)
			return false;
	}
	msgwin_hide();
	msgwin_clear_text();
	wave_on = false;
	for (unsigned k = 0; k < AX_STREAMS; k++)
		ax[k].state = 0xff;
	audio_voice_stop(0);
	transition(0, 0, SCREEN_W, SCREEN_H, 0x000000, 500);
	fade_mode = false; // (the original clears it here)
	for (unsigned i = 0; i < 3; i++)
		kz_fill(0, 0, SCREEN_W, SCREEN_H, i, 0);
	if (scene) {
		kz_return_depth = depth;
	} else {
		struct vm_resume_frame frame = { .ip = 0 };
		snprintf(frame.mes_name, sizeof(frame.mes_name), "%s", "ENDING.MES");
		vm_call_stack_set_resume(&frame, 1);
	}
	kz_unwinding = true;
	vm.ip.code = (uint8_t*)end_code;
	vm.ip.ptr = 0;
	return true;
}

static void wait_click(void)
{
	dbg_sl_wait();
	if (dbg_fast)
		return;
	present();
	while (true) {
		if (input_down(INPUT_CANCEL)) {
			input_wait_until_up(INPUT_CANCEL);
			if (replay_exit())
				return;
			system_menu();
			if (kz_unwinding)
				return;
			present();
			continue;
		}
		if (input_down(INPUT_CTRL)) {
			kz_peek();
			vm_delay(config.msg_skip_delay);
			break;
		}
		if (input_down(INPUT_ACTIVATE)) {
			input_wait_until_up(INPUT_ACTIVATE);
			break;
		}
		kz_peek();
		vm_delay(16);
	}
	freeze();
}

// commit_message(n): the text is complete, wait for a click and clear it
static void backlog_add(void)
{
	if (!cur_text[0])
		return;
	if (backlog_count == BACKLOG_MAX) {
		memmove(backlog[0], backlog[1], sizeof(backlog[0]) * (BACKLOG_MAX - 1));
		memmove(backlog_voice[0], backlog_voice[1], sizeof(backlog_voice[0]) * (BACKLOG_MAX - 1));
		backlog_count--;
	}
	memcpy(backlog_voice[backlog_count], cur_voice, sizeof(cur_voice));
	cur_voice[0] = 0;
	memcpy(backlog[backlog_count++], cur_text, sizeof(cur_text));
	cur_text[0] = 0;
}

static void stmt_commit_message(void)
{
	PARAMS(params);
	texthook_commit();
	wait_click();
	backlog_add();
	audio_voice_stop(0);
	msgwin_clear_text();
}

static void stmt_wait(void)
{
	PARAMS(params);
	if (params.nr_params == 0) {
		wait_click();
		return;
	}
	present();
	vm_timer_t timer = vm_timer_create();
	vm_timer_t target = timer + param(&params, 0, 0) * 20;
	while (timer < target && !input_down(INPUT_CTRL)) {
		kz_peek();
		vm_timer_tick(&timer, min(target - timer, 16));
	}
}

// ---- graphics statements (coordinates are pixels, ends are inclusive) ----

static void stmt_load_image(void)
{
	PARAMS(params);
	load_cg_surface(vm_string_param(&params, 0), sv(SV_DST_SURFACE));
}

static void stmt_surface_copy(void)
{
	PARAMS(params);
	int sx = param(&params, 0, 0), sy = param(&params, 1, 0);
	int w = (int)param(&params, 2, 0) - sx + 1, h = (int)param(&params, 3, 0) - sy + 1;
	kz_copy(sx, sy, w, h, param(&params, 4, 0), param(&params, 5, 0), param(&params, 6, 0),
			param(&params, 7, 0), false);
}

static void stmt_surface_copy_masked(void)
{
	PARAMS(params);
	int sx = param(&params, 0, 0), sy = param(&params, 1, 0);
	int w = (int)param(&params, 2, 0) - sx + 1, h = (int)param(&params, 3, 0) - sy + 1;
	kz_copy(sx, sy, w, h, param(&params, 4, 0), param(&params, 5, 0), param(&params, 6, 0),
			param(&params, 7, 0), true);
}

static void stmt_surface_fill(void)
{
	PARAMS(params);
	int x = param(&params, 0, 0), y = param(&params, 1, 0);
	int w = (int)param(&params, 2, 0) - x + 1, h = (int)param(&params, 3, 0) - y + 1;
	kz_fill(x, y, w, h, sv(SV_DST_SURFACE), 0);
}

static void stmt_skip_dword(void)
{
	rd32();
}

static void stmt_nop(void)
{
}

// UI strings of ours are UTF-8, game text is in the script encoding
static bool label_utf8;

static int label_next(const uint8_t **t, bool sjis, bool *wide)
{
	int ch;
	if (label_utf8) {
		const uint8_t *p = *t;
		if (p[0] < 0x80) { ch = p[0]; *t += 1; }
		else if ((p[0] & 0xe0) == 0xc0) { ch = ((p[0] & 0x1f) << 6) | (p[1] & 0x3f); *t += 2; }
		else if ((p[0] & 0xf0) == 0xe0) { ch = ((p[0] & 0x0f) << 12) | ((p[1] & 0x3f) << 6) | (p[2] & 0x3f); *t += 3; }
		else { ch = '?'; *t += 1; }
		*wide = ch >= 0x1100;
		return ch;
	}
	*wide = ai5_char_is_2byte_enc(**t, sjis);
	*t = (const uint8_t*)ai5_char_to_unicode_enc((const char*)*t, &ch, sjis);
	return ch;
}

static int sel_text_width(const char *text)
{
	const uint8_t *t = (const uint8_t*)text;
	bool sjis = !label_utf8 && ai5_text_looks_sjis(text);
	int w = 0;
	while (*t) {
		bool wide;
		label_next(&t, sjis, &wide);
		w += wide ? FONT_SIZE : FONT_SIZE / 2;
	}
	return w;
}

/*
 * menuexec no, mode: choices. Each case body of defmenu draws the label of a
 * choice (it sets var32[16] and prints text); the selected number (1-based)
 * goes to var32[18]. Frame pieces are in selparts.gcc (10 tiles of 32x34:
 * purple = normal, brown = selected; the red middle is filled with the INI
 * [SELECT] colour C0..C4 mixed by MIXED). The original layout was not seen
 * on screen (Wine stuck before the first choice): buttons are centred and
 * stacked, which is an approximation.
 */
#define SEL_TILE_W 32
#define SEL_TILE_H 34
#define SEL_EDGE   8
#define SEL_MAX    16


#define SEL_ROWS       4
#define SEL_ROW_H      18
#define SEL_TOP        392
#define SEL_X0         32
#define SEL_COL_W      288
#define SEL_ONE_COL_W  584

// draw the choice lines inside the message window; row `sel` gets the bar
static void sel_draw_items(char labels[][256], unsigned n, const int *ix, const int *iy,
		int cw, int sel)
{
	kz_copy(0, MSGWIN_Y, SCREEN_W, MSGWIN_H, SURF_WORK, 0, MSGWIN_Y, SURF_FRONT, false);
	SDL_Surface *dst = surf(SURF_FRONT);
	gfx_text_set_colors(0, 0xffffff);
	gfx_text_set_size(FONT_SIZE, 2);
	for (unsigned i = 0; i < n; i++) {
		if ((int)i == sel) {
			for (int y = 0; y < SEL_ROW_H; y++) {
				uint8_t *dp = px(dst, ix[i], iy[i] + y);
				memset(dp, 200, cw * 3);
			}
		}
		const uint8_t *t = (const uint8_t*)labels[i];
		bool sjis = !label_utf8 && ai5_text_looks_sjis(labels[i]);
		int tx = ix[i];
		while (*t) {
			bool wide;
			int ch = label_next(&t, sjis, &wide);
			gfx_text_draw_glyph(tx, iy[i] + 1, SURF_FRONT, ch);
			tx += wide ? FONT_SIZE : FONT_SIZE / 2;
		}
	}
	gfx_dirty(SURF_FRONT, 0, MSGWIN_Y, SCREEN_W, MSGWIN_H);
}

static void stmt_menuexec(void)
{
	PARAMS(params);
	unsigned no = param(&params, 0, 0);
	if (no >= AIW_MAX_MENUS)
		VM_ERROR("Invalid menu index: %u", no);

	// collect the visible choices and their labels
	struct vm_pointer saved_ip = vm.ip;
	unsigned n = 0;
	char labels[SEL_MAX][256];
	unsigned numbers[SEL_MAX];
	for (unsigned i = 0; i < aiw_menu_nr_entries[no] && n < SEL_MAX; i++) {
		if (aiw_menu_entries[no][i].cond_addr) {
			vm.ip.ptr = aiw_menu_entries[no][i].cond_addr;
			if (!game->vm.eval())
				continue;
		}
		capture_buf = labels[n];
		capture_buf[0] = '\0';
		capture_len = 0;
		vm.ip.ptr = aiw_menu_entries[no][i].body_addr;
		game->vm.exec();
		capture_buf = NULL;
		numbers[n] = i + 1;
		n++;
	}
	vm.ip = saved_ip;
	if (!n)
		VM_ERROR("Menu %u has no choices", no);

	// test switch KZ_DBG_PICK="a,b,c": the k-th menu of the run takes entry
	// seq[k] (0-based, clamped; 0 after the list ends), no clicking needed
	static int dbg_pick_k;
	const char *pick = getenv("KZ_DBG_PICK");
	const char *ui_from = getenv("KZ_DBG_UI_FROM"); // from this menu on, show the real menu
	if (pick && !(ui_from && dbg_pick_k >= atoi(ui_from))) {
		int want = 0, idx = 0;
		const char *p = pick;
		while (p && *p && idx < dbg_pick_k) {
			p = strchr(p, ',');
			if (p)
				p++;
			idx++;
		}
		if (p && *p && idx == dbg_pick_k)
			want = atoi(p);
		if (want >= (int)n)
			want = n - 1;
		// the same menu again and again (a loop answered with the same entry):
		// rotate the entry so a run cannot get stuck
		static char last_labels[SEL_MAX * 8];
		static int rep;
		char cur[SEL_MAX * 8] = "";
		for (unsigned i = 0; i < n && strlen(cur) < sizeof(cur) - 10; i++)
			strncat(cur, labels[i], 7);
		rep = strcmp(cur, last_labels) ? 0 : rep + 1;
		snprintf(last_labels, sizeof(last_labels), "%s", cur);
		if (rep >= 2)
			want = (rep - 1) % n; // independent of the list: replays are exact
		NOTICE("KZSEL #%d menu %u n=%u pick=%d (%s)", dbg_pick_k, no, n, want, labels[want]);
		dbg_pick_k++;
		set_result(numbers[want]);
		return;
	}

	present();
	/*
	 * Original layout (seen in Wine): the choices are text lines inside the
	 * message window, 18 px apart, first bar row y=392, text from x=32. The
	 * chosen row gets a light grey (200,200,200) bar; with 4 rows or fewer
	 * the bar is the whole window width (x 32..615), with more the choices
	 * fill columns of 4 rows, 288 px wide each (checked with 5 choices; the
	 * width of the second column and more than 8 choices were not seen).
	 * Before a key is pressed nothing is chosen; Down picks the first row.
	 */
	kz_copy(0, 0, SCREEN_W, SCREEN_H, SURF_SCREEN, 0, 0, SURF_WORK, false);
	msgwin_draw_frame(SURF_WORK);
	kz_copy(0, 0, SCREEN_W, SCREEN_H, SURF_WORK, 0, 0, SURF_FRONT, false);
	unsigned cols = (n + SEL_ROWS - 1) / SEL_ROWS;
	int cw = cols <= 1 ? SEL_ONE_COL_W : (cols == 2 ? SEL_COL_W : SEL_ONE_COL_W / (int)cols);
	int ix[SEL_MAX], iy[SEL_MAX];
	for (unsigned i = 0; i < n; i++) {
		ix[i] = SEL_X0 + (cols <= 1 ? 0 : (int)(i / SEL_ROWS) * cw);
		iy[i] = SEL_TOP + (cols <= 1 ? (int)i : (int)(i % SEL_ROWS)) * SEL_ROW_H;
	}
	int sel = -1;
	sel_draw_items(labels, n, ix, iy, cw, sel);
	gfx_dirty(SURF_FRONT, 0, MSGWIN_Y, SCREEN_W, MSGWIN_H);

	unsigned result = 0;
	unsigned last_cx, last_cy;
	cursor_get_pos(&last_cx, &last_cy);
	while (!result) {
		vm_peek(); // drawn on the front surface: no animation here
		vm_delay(16);
		unsigned cx, cy;
		cursor_get_pos(&cx, &cy);
		int h = -1;
		if (cx != last_cx || cy != last_cy) { // the mouse moved: it picks the row
			for (unsigned i = 0; i < n; i++)
				if ((int)cx >= ix[i] && (int)cx < ix[i] + cw && (int)cy >= iy[i] &&
						(int)cy < iy[i] + SEL_ROW_H)
					h = i;
			last_cx = cx;
			last_cy = cy;
			if (h >= 0 && h != sel) {
				sel = h;
				sel_draw_items(labels, n, ix, iy, cw, sel);
			}
		}
		if (input_down(INPUT_DOWN)) {
			input_wait_until_up(INPUT_DOWN);
			sel = sel < 0 ? 0 : (sel + 1) % (int)n;
			sel_draw_items(labels, n, ix, iy, cw, sel);
		} else if (input_down(INPUT_UP)) {
			input_wait_until_up(INPUT_UP);
			sel = sel < 0 ? (int)n - 1 : (sel + (int)n - 1) % (int)n;
			sel_draw_items(labels, n, ix, iy, cw, sel);
		}
		if (sel >= 0 && input_down(INPUT_ACTIVATE)) {
			input_wait_until_up(INPUT_ACTIVATE);
			result = numbers[sel];
		}
	}
	kz_copy(0, 0, SCREEN_W, SCREEN_H, SURF_WORK, 0, 0, SURF_FRONT, false);
	set_result(result);
}

// ---- save / load ----
/*
 * Files (same names and layout as the original, in savedata/):
 *   FLAG%04u     4336 bytes: script name (32) + var32 x26 + var16 x600 + var4 (3000)
 *                FLAG0100 holds the flags shared by all games (endings, CG...)
 *   SaveData%04u u32 count + 30 records of 1038 bytes (u16 id, char name[1024],
 *                u16 value, 10 bytes): what is on the screen (see Util 24)
 *   KZSLOT.DAT   (ours) per slot: time + memo shown in the slot lists
 * Save point (0x35 a b): the script remembers its name and `a` (kept in
 * var16[400]); loading goes to the address table entry `a` of that script.
 */
#define NR_SLOTS      40
#define NR_RECORDS    30
#define RECORD_SIZE   1038
#define SAVEDATA_SIZE (4 + NR_RECORDS * RECORD_SIZE)
#define VAR16_SAVE_POINT 400
#define COMMON_SLOT   100

struct record {
	bool used;
	uint16_t id;
	char name[64];
	uint16_t val;
	uint8_t extra[10];
};
static struct record records[NR_RECORDS];

static char save_point_name[32];

static char *save_read_path(const char *name)
{
	char *p = savedata_path(name);
	if (p && access(p, R_OK) == 0)
		return p;
	free(p);
	// not in our save folder yet: the file shipped with the game (read only)
	return path_get_icase(name);
}

static bool save_read(const char *name, void *buf, size_t size)
{
	char *p = save_read_path(name);
	if (!p)
		return false;
	FILE *f = file_open_utf8(p, "rb");
	free(p);
	if (!f)
		return false;
	size_t n = fread(buf, 1, size, f);
	fclose(f);
	return n == size;
}

static bool save_write(const char *name, const void *buf, size_t size)
{
	char *p = savedata_path(name);
	char *dir = path_dirname(p);
	if (mkdir_p(dir) < 0)
		WARNING("mkdir %s: %s", dir, strerror(errno));
	FILE *f = file_open_utf8(p, "wb");
	free(p);
	if (!f) {
		WARNING("cannot write %s: %s", name, strerror(errno));
		return false;
	}
	bool ok = fwrite(buf, 1, size, f) == size;
	if (fclose(f))
		ok = false;
	return ok;
}

static const char *flag_name(unsigned n)
{
	static char buf[32];
	snprintf(buf, sizeof(buf), "savedata/FLAG%04u", n);
	return buf;
}

static const char *savedata_name(unsigned n)
{
	static char buf[32];
	snprintf(buf, sizeof(buf), "savedata/SaveData%04u", n);
	return buf;
}

static void flag_to_buffer(uint8_t *buf)
{
	memset(buf, 0, SAVE_SIZE);
	memcpy(buf + VAR32_OFF, memory_raw + VAR32_OFF, SAVE_SIZE - VAR32_OFF);
	strncpy((char*)buf, save_point_name[0] ? save_point_name : mem_mes_name(), 31);
}

static void write_records(unsigned n)
{
	uint8_t *buf = xcalloc(1, SAVEDATA_SIZE);
	unsigned count = 0;
	for (unsigned i = 0; i < NR_RECORDS; i++) {
		if (!records[i].used)
			continue;
		uint8_t *r = buf + 4 + count * RECORD_SIZE;
		le_put16(r, 0, records[i].id);
		strncpy((char*)r + 2, records[i].name, 63);
		le_put16(r, 2 + 1024, records[i].val);
		memcpy(r + 2 + 1024 + 2, records[i].extra, 10);
		count++;
	}
	le_put32(buf, 0, count);
	save_write(savedata_name(n), buf, SAVEDATA_SIZE);
	free(buf);
}

static void read_records(unsigned n)
{
	memset(records, 0, sizeof(records));
	uint8_t *buf = xcalloc(1, SAVEDATA_SIZE);
	if (save_read(savedata_name(n), buf, SAVEDATA_SIZE)) {
		unsigned count = min(le_get32(buf, 0), (uint32_t)NR_RECORDS);
		for (unsigned i = 0; i < count; i++) {
			uint8_t *r = buf + 4 + i * RECORD_SIZE;
			records[i].used = true;
			records[i].id = le_get16(r, 0);
			memcpy(records[i].name, r + 2, 63);
			records[i].val = le_get16(r, 2 + 1024);
			memcpy(records[i].extra, r + 2 + 1024 + 2, 10);
		}
	}
	free(buf);
}

// slot list data (ours): when and what
struct slot_info { uint32_t time; char memo[60]; };
static struct slot_info slots[NR_SLOTS + 1];
static bool slots_loaded;

static void slots_load(void)
{
	if (slots_loaded)
		return;
	slots_loaded = true;
	save_read("savedata/KZSLOT.DAT", slots, sizeof(slots));
}

static void slots_store(void)
{
	save_write("savedata/KZSLOT.DAT", slots, sizeof(slots));
}

// a slot counts when its file exists and names a script we have
static bool slot_used(unsigned n)
{
	uint8_t head[32];
	if (!save_read(flag_name(n), head, sizeof(head)) || !head[0])
		return false;
	head[31] = 0;
	struct archive_data *d = asset_mes_load((const char*)head);
	if (!d)
		return false;
	archive_data_release(d);
	return true;
}

static void open_all_restore(void);

// the memo typed in the save window (NULL = none)
static const char *save_memo;

static void save_slot(unsigned n)
{
	open_all_restore();
	uint8_t buf[SAVE_SIZE];
	flag_to_buffer(buf);
	save_write(flag_name(n), buf, SAVE_SIZE);
	write_records(n);
	slots_load();
	if (n >= 1 && n <= NR_SLOTS) {
		slots[n].time = (uint32_t)time(NULL);
		if (save_memo) // saved from the save window (not an internal save): remember it
			slots[0].time = n;
		memset(slots[n].memo, 0, sizeof(slots[n].memo));
		if (save_memo)
			snprintf(slots[n].memo, sizeof(slots[n].memo), "%s", save_memo);
		slots_store();
	}
}

static void flush_var4_to(unsigned n, bool merge)
{
	open_all_restore();
	uint8_t buf[SAVE_SIZE];
	if (!save_read(flag_name(n), buf, SAVE_SIZE))
		memset(buf, 0, SAVE_SIZE);
	uint8_t *var4 = buf + VAR4_OFF;
	for (unsigned i = 0; i < VAR4_SIZE; i++) {
		uint8_t m = mem_get_var4(i);
		if (!merge) {
			var4[i] = m;
			continue;
		}
		uint8_t hi = max(var4[i] & 0xf0, m & 0xf0), lo = max(var4[i] & 0x0f, m & 0x0f);
		var4[i] = hi | lo;
	}
	save_write(flag_name(n), buf, SAVE_SIZE);
}

static void dump_screen(const char *name)
{
	FILE *f = fopen(name, "wb");
	if (!f)
		return;
	fprintf(f, "P6 %d %d 255\n", SCREEN_W, SCREEN_H);
	SDL_Surface *s = surf(SURF_SCREEN);
	for (int y = 0; y < SCREEN_H; y++)
		fwrite(px(s, 0, y), 3, SCREEN_W, f);
	fclose(f);
}

static void dbg_sl_save_point(unsigned a);

static void stmt_save_point(void)
{
	uint16_t a = rd16();
	rd16();
	snprintf(save_point_name, sizeof(save_point_name), "%s", mem_mes_name());
	mem_set_var16(VAR16_SAVE_POINT, a);
	mem_set_var4_packed(4013, msgwin_visible ? 1 : 0);
	dbg_sl_save_point(a);
	// test switch KZ_DBG_GOTO=N: clicks go by themselves until save point N
	static int dbg_goto = -2;
	if (dbg_goto == -2) {
		const char *e = getenv("KZ_DBG_GOTO");
		dbg_goto = e ? atoi(e) : -1;
	}
	if (dbg_goto >= 0) {
		dbg_fast = a < dbg_goto;
		if (!dbg_fast)
			dbg_goto = -1;
	}
}

static void replay_records(void);

/*
 * Load slot n: state from FLAG, screen from SaveData, then continue the
 * saved script at its save point. Everything that is running is abandoned:
 * the current script chain is ended (kz_unwinding) and the top level resumes at
 * the saved script (vm_resume_pop).
 */
static bool load_slot(unsigned n)
{
	uint8_t buf[SAVE_SIZE];
	if (!slot_used(n) || !save_read(flag_name(n), buf, SAVE_SIZE))
		return false;
	// the common flags are not part of a slot: keep what was reached so far
	uint8_t common[VAR4_SIZE];
	memcpy(common, memory_ptr.var4, VAR4_SIZE);
	memcpy(memory_raw + VAR32_OFF, buf + VAR32_OFF, SAVE_SIZE - VAR32_OFF);
	(void)common;
	char name[32];
	memcpy(name, buf, 31);
	name[31] = 0;
	snprintf(save_point_name, sizeof(save_point_name), "%s", name);

	vm_load_mes(name);
	unsigned a = mem_get_var16(VAR16_SAVE_POINT);
	if (a >= vm_mes_table_size)
		VM_ERROR("Bad save point %u in %s", a, name);
	struct vm_resume_frame frame = { .ip = vm_mes_table[a] };
	snprintf(frame.mes_name, sizeof(frame.mes_name), "%s", name);

	read_records(n);
	msgwin_visible = mem_get_var4_packed(4013) == 1;
	nr_glyphs = 0;
	cur_text[0] = 0;
	replay_records();
	fade_mode = false;
	present();
	freeze();

	vm_call_stack_set_resume(&frame, 1);
	kz_unwinding = true;
	vm.mes_call_stack_ptr = vm.mes_call_stack_ptr; // unwound by stmt_mescall
	vm.ip.code = (uint8_t*)end_code;
	vm.ip.ptr = 0;
	return true;
}


/*
 * Test switch KZ_DBG_SL=N: at save point N save slot 1; at the next click wait
 * remember a hash of the screen; at save point N+6 load slot 1; at the next
 * click wait compare. Result in the log ("SLTEST ...").
 */
static int dbg_sl_phase;
static unsigned dbg_sl_hash1;

static unsigned screen_hash(void)
{
	SDL_Surface *s = surf(SURF_SCREEN);
	unsigned h = 2166136261u;
	for (int y = 0; y < SCREEN_H; y++) {
		const uint8_t *p = px(s, 0, y);
		for (int i = 0; i < SCREEN_W * 3; i++)
			h = (h ^ p[i]) * 16777619u;
	}
	return h;
}

/*
 * Test switch KZ_DBG_SLALL=K: every K-th save point save slot 1 and remember
 * the screen of the first click wait after it (A); three save points later
 * load slot 1 and compare the first click wait screen (B) with A. Differences
 * are logged ("SLALL ...") and both screens go to KZ_DBG_SLDIR (default
 * /tmp/kzt/sl) as PPM. Runs again and again (faces drawn from pieces).
 */
static int dbg_all_phase, dbg_all_since;
static unsigned dbg_all_count, dbg_all_point;
static char dbg_all_name[32];
static uint8_t *dbg_all_a;
static bool dbg_all_wave;

static void dbg_all_dump(const char *tag, const uint8_t *img)
{
	const char *d = getenv("KZ_DBG_SLDIR");
	char path[256];
	snprintf(path, sizeof(path), "%s/%s_%s_%u_%s.ppm", d ? d : "/tmp/kzt/sl", dbg_all_name,
			tag, dbg_all_point, "x");
	FILE *f = fopen(path, "wb");
	if (!f)
		return;
	fprintf(f, "P6 %d %d 255\n", SCREEN_W, SCREEN_H);
	fwrite(img, 3, SCREEN_W * SCREEN_H, f);
	fclose(f);
}

static void dbg_all_save_point(unsigned a, unsigned k)
{
	if (dbg_all_phase == 0) {
		if (++dbg_all_count % k)
			return;
		save_slot(1);
		snprintf(dbg_all_name, sizeof(dbg_all_name), "%s", mem_mes_name());
		dbg_all_point = a;
		dbg_all_phase = 1;
	} else if (dbg_all_phase == 2 && ++dbg_all_since >= 3) {
		dbg_all_phase = 3;
		load_slot(1);
	}
}

static void dbg_all_wait(void)
{
	if (dbg_all_phase != 1 && dbg_all_phase != 3)
		return;
	if (!dbg_all_a)
		dbg_all_a = malloc(SCREEN_W * SCREEN_H * 3);
	// let the animations draw their first frames (as the player would see
	// the screen a moment later), unless the waves make it pointless
	if (!wave_on) {
		uint32_t t0 = vm_get_ticks();
		while (vm_get_ticks() - t0 < 300) {
			kz_peek();
			SDL_Delay(5);
		}
	}
	compose_to(SURF_FRONT);
	SDL_Surface *s = surf(SURF_FRONT);
	if (dbg_all_phase == 1) {
		for (int y = 0; y < SCREEN_H; y++)
			memcpy(dbg_all_a + y * SCREEN_W * 3, px(s, 0, y), SCREEN_W * 3);
		dbg_all_wave = wave_on;
		dbg_all_phase = 2;
		dbg_all_since = 0;
		return;
	}
	if (dbg_all_wave || wave_on) {
		// the wave draws its first frame 80 ms later: not comparable
		NOTICE("SLALL %s point %u: skipped (wave)", dbg_all_name, dbg_all_point);
		dbg_all_phase = 0;
		return;
	}
	unsigned diff = 0, scene_diff = 0;
	int x0 = SCREEN_W, y0 = SCREEN_H, x1 = -1, y1 = -1;
	for (int y = 0; y < SCREEN_H; y++) {
		const uint8_t *p = px(s, 0, y), *q = dbg_all_a + y * SCREEN_W * 3;
		for (int x = 0; x < SCREEN_W; x++) {
			if (p[x*3] != q[x*3] || p[x*3+1] != q[x*3+1] || p[x*3+2] != q[x*3+2]) {
				diff++;
				if (y < 376)
					scene_diff++;
				if (x < x0) x0 = x;
				if (x > x1) x1 = x;
				if (y < y0) y0 = y;
				if (y > y1) y1 = y;
			}
		}
	}
	NOTICE("SLALL %s point %u: diff %.3f%% (%u px) scene(y<376) %u px bbox %d,%d-%d,%d", dbg_all_name,
			dbg_all_point, diff * 100.0 / (SCREEN_W * SCREEN_H), diff, scene_diff, x0, y0, x1, y1);
	if (scene_diff) {
		dbg_all_dump("A", dbg_all_a);
		uint8_t *b = malloc(SCREEN_W * SCREEN_H * 3);
		for (int y = 0; y < SCREEN_H; y++)
			memcpy(b + y * SCREEN_W * 3, px(s, 0, y), SCREEN_W * 3);
		dbg_all_dump("B", b);
		free(b);
	}
	dbg_all_phase = 0;
}

static void dbg_sl_save_point(unsigned a)
{
	const char *ea = getenv("KZ_DBG_SLALL");
	if (ea) {
		dbg_all_save_point(a, atoi(ea) > 0 ? atoi(ea) : 1);
		return;
	}
	const char *e = getenv("KZ_DBG_SL");
	if (!e)
		return;
	unsigned n = atoi(e);
	if (dbg_sl_phase == 0 && a == n) {
		save_slot(1);
		dbg_sl_phase = 1;
	} else if (dbg_sl_phase == 2 && a == n + 6) {
		NOTICE("SLTEST loading slot 1 at %u", a);
		dbg_sl_phase = 3;
		load_slot(1);
	}
}

static void dbg_sl_wait(void)
{
	if (getenv("KZ_DBG_SLALL")) {
		dbg_all_wait();
		return;
	}
	if (dbg_sl_phase == 1) {
		dbg_sl_hash1 = screen_hash();
		NOTICE("SLTEST hash before: %08x", dbg_sl_hash1);
		dump_screen("/tmp/kzt/sl_before.ppm");
		dbg_sl_phase = 2;
	} else if (dbg_sl_phase == 3) {
		unsigned h = screen_hash();
		NOTICE("SLTEST hash after load: %08x -> %s", h, h == dbg_sl_hash1 ? "SAME" : "DIFFERENT");
		dump_screen("/tmp/kzt/sl_after.ppm");
		dbg_sl_phase = 4;
	}
}

static bool oa_gallery;
static bool oa_applied;
static bool open_all(void);
static void open_all_apply(void);

static void stmt_load(void)
{
	PARAMS(params);
	unsigned kind = param(&params, 0, 0), n = param(&params, 1, 0);
	uint8_t buf[SAVE_SIZE];
	switch (kind) {
	case 0:
		if (!load_slot(n))
			WARNING("Load(0, %u): empty slot", n);
		break;
	case 1:
	case 2:
		if (save_read(flag_name(n), buf, SAVE_SIZE)) {
			memcpy(memory_ptr.var4, buf + VAR4_OFF, VAR4_SIZE);
			// the galleries' scripts reload the common flags first
			if (oa_gallery && open_all()) {
				oa_applied = false;
				open_all_apply();
			}
		}
		break;
	case 3:
		if (save_read(flag_name(n), buf, SAVE_SIZE))
			memcpy(memory_raw + VAR32_OFF, buf + VAR32_OFF, VAR4_OFF - VAR32_OFF);
		break;
	case 4:
		if (save_read(flag_name(n), buf, SAVE_SIZE)) {
			unsigned i = param(&params, 2, 0);
			if (i < NR_VAR16)
				mem_set_var16(i, le_get16(buf + VAR16_OFF, i * 2));
		}
		break;
	default:
		WARNING("Load.function[%u] not implemented", kind);
	}
}

static void stmt_save(void)
{
	PARAMS(params);
	unsigned kind = param(&params, 0, 0), n = param(&params, 1, 0);
	switch (kind) {
	case 0:
		save_slot(n);
		break;
	case 1:
	case 2:
		flush_var4_to(n, false);
		break;
	case 3:
		flush_var4_to(n, true);
		break;
	case 4: {
		uint8_t buf[SAVE_SIZE];
		unsigned i = param(&params, 2, 0);
		if (i < NR_VAR16 && save_read(flag_name(n), buf, SAVE_SIZE)) {
			le_put16(buf + VAR16_OFF, i * 2, mem_get_var16(i));
			save_write(flag_name(n), buf, SAVE_SIZE);
		}
		break;
	}
	default:
		WARNING("Save.function[%u] not implemented", kind);
	}
}

/*
 * Util 24: the list of what the screen shows, so a save can redraw it.
 * 0 clear, 1 id: remove, 4 id, name, value: add (same id replaces).
 * ids: 0..2 pictures (value 1: also the clean background), 8/9 animation
 * (.ax / sheet), 14 BGM (value = number), 15..17 effect channels 0..2,
 * 19, 10: other state.
 */
static void util_records(struct param_list *params)
{
	unsigned op = param(params, 1, 0), id = param(params, 2, 0);
	switch (op) {
	case 0:
		memset(records, 0, sizeof(records));
		break;
	case 1:
		for (unsigned i = 0; i < NR_RECORDS; i++) {
			if (records[i].used && records[i].id == id)
				records[i].used = false;
		}
		break;
	case 4: {
		struct record *r = NULL;
		for (unsigned i = 0; i < NR_RECORDS && !r; i++) {
			if (records[i].used && records[i].id == id)
				r = &records[i];
		}
		for (unsigned i = 0; i < NR_RECORDS && !r; i++) {
			if (!records[i].used)
				r = &records[i];
		}
		if (!r) {
			WARNING("record list full");
			break;
		}
		memset(r, 0, sizeof(*r));
		r->used = true;
		r->id = id;
		if (params->nr_params > 3 && params->params[3].type == MES_PARAM_STRING)
			snprintf(r->name, sizeof(r->name), "%s", params->params[3].str);
		r->val = param(params, 4, 0);
		break;
	}
	default:
		WARNING("Util 24,%u not implemented", op);
	}
}

static struct record *find_record(unsigned id)
{
	for (unsigned i = 0; i < NR_RECORDS; i++) {
		if (records[i].used && records[i].id == id)
			return &records[i];
	}
	return NULL;
}

static void play_bgm_named(const char *name);
static void play_se_named(unsigned ch, const char *name);

// redraw the screen and restart the sounds from the record list
static void replay_records(void)
{
	kz_fill(0, 0, SCREEN_W, SCREEN_H, 1, 0);
	kz_fill(0, 0, SCREEN_W, SCREEN_H, 2, 0);
	for (unsigned id = 0; id < 3; id++) {
		struct record *r = find_record(id);
		if (!r || !r->name[0])
			continue;
		load_cg_surface(r->name, 3);
		int x = sv(SV_CG_X), y = sv(SV_CG_Y), w = sv(SV_CG_W), h = sv(SV_CG_H);
		kz_copy(x, y, w, h, 3, x, y, 1, true);
		if (r->val == 1)
			kz_copy(x, y, w, h, 3, x, y, 2, true);
	}
	// animation: 9 = sheet into surface 8, 8 = .ax file, 10 = stream 0,val (AI.exe 0x43f510)
	for (unsigned k = 0; k < AX_STREAMS; k++)
		ax[k].state = 0xff;
	struct record *ar = find_record(9);
	if (ar && ar->name[0])
		load_cg_surface(ar->name, SURF_AX_SHEET);
	ar = find_record(8);
	bool ax_ok = ar && ar->name[0] && ax_load(ar->name);
	ar = find_record(10);
	if (ar && ax_ok)
		ax_start(0, ar->val, 0);
	kz_copy(0, 0, SCREEN_W, SCREEN_H, 1, 0, 0, SURF_SCREEN, false);
	// 19: wave over test@.gcc (AI.exe 0x43f510)
	wave_on = false;
	if (find_record(19)) {
		load_cg_surface("test@.gcc", 1);
		kz_copy(0, 0, 320, SCREEN_H, 1, 640, 0, 1, true);
		wave_start();
		wave_frame();
	}
	audio_stop(AUDIO_CH_BGM);
	for (int c = 0; c < 3; c++)
		audio_stop(AUDIO_CH_SE(c));
	struct record *r = find_record(14);
	if (r && r->name[0])
		play_bgm_named(r->name);
	for (int c = 0; c < 3; c++) {
		r = find_record(15 + c);
		if (r && r->name[0])
			play_se_named(c, r->name);
	}
}

// ---- save / load screens ----
/*
 * 40 slots, 10 per page. The panels are sl_save.gcc / sl_load.gcc (624x464 at
 * (8,8)); the ten black rows are at x 37..542, y 50 + 40 i (20 high), the page
 * tabs and the close button on the right. Rows show "No.NN date memo".
 */
#define PANEL_X 8
#define PANEL_Y 8
#define ROW_X   (PANEL_X + 37)
#define ROW_Y   (PANEL_Y + 50)
#define ROW_W   506
#define ROW_H   20
#define ROW_PITCH 40
#define TAB_X   (PANEL_X + 556)
#define TAB_W   44

static int draw_label(unsigned dst, int x, int y, const char *text, uint32_t fg)
{
	gfx_text_set_colors(0, fg);
	gfx_text_set_size(FONT_SIZE, 2);
	bool sjis = !label_utf8 && ai5_text_looks_sjis(text);
	const uint8_t *t = (const uint8_t*)text;
	int x0 = x;
	while (*t) {
		bool wide;
		int ch = label_next(&t, sjis, &wide);
		gfx_text_draw_glyph(x, y, dst, ch);
		x += wide ? FONT_SIZE : FONT_SIZE / 2;
	}
	return x - x0;
}

/*
 * Original look (measured in Wine): rows of sl_pt.gcc digit glyphs, the empty
 * row label from sl_pt.gcc, tab / close sprites with states (0 white, 1 cyan =
 * mouse over, 2 red = pressed, 3 grey = current page), and an underline under a
 * row: cyan while the mouse is over it, red under the slot saved last.
 *   row i (0..9): underline top y = 57 + 40 i, x = 52; text top y = 59 + 40 i
 *   tab p (0..3): (572, 56 + 72 p) sprite cell (4 p + state) of 26 x 58;
 *   close: (572, 352) cell (16 + state)
 */
#define SL_ROW_TOP   57
#define SL_ROW_X     52
#define SL_TAB_X     572
#define SL_TAB_W     26
#define SL_TAB_H     58
#define SL_GLYPH_Y   64
#define SL_GLYPH_H   16

static const int sl_tab_y[5] = { 56, 128, 200, 272, 352 };

// draw a glyph cell of the digit strip, return its advance
static int sl_glyph(int x, int y, int src_x, int w, int adv)
{
	kz_copy(src_x, SL_GLYPH_Y, w, SL_GLYPH_H, SURF_SLPT, x, y, SURF_FRONT, true);
	return adv;
}

static int sl_number(int x, int y, unsigned v, int digits)
{
	int x0 = x;
	for (int k = digits - 1; k >= 0; k--) {
		unsigned d = v;
		for (int j = 0; j < k; j++)
			d /= 10;
		d %= 10;
		x += sl_glyph(x, y, 40 + 12 * (int)d, 12, 12);
	}
	return x - x0;
}

static bool slot_when(unsigned n, struct tm *out)
{
	slots_load();
	time_t t = slots[n].time;
	if (!t) {
		char *p = save_read_path(flag_name(n));
		struct stat st;
		if (p && stat(p, &st) == 0)
			t = st.st_mtime;
		free(p);
	}
	struct tm *tm = localtime(&t);
	if (!tm)
		return false;
	*out = *tm;
	return true;
}

// the slot saved last (newest time), 0 if none
static unsigned slot_last_saved(void)
{
	slots_load();
	if (slots[0].time >= 1 && slots[0].time <= NR_SLOTS && slot_used(slots[0].time))
		return slots[0].time;
	unsigned best = 0;
	time_t best_t = 0;
	for (unsigned n = 1; n <= NR_SLOTS; n++) {
		if (!slot_used(n))
			continue;
		struct tm tm;
		if (!slot_when(n, &tm))
			continue;
		time_t t = mktime(&tm);
		if (t >= best_t) {
			best_t = t;
			best = n;
		}
	}
	return best;
}

static void slot_draw_row(unsigned n, unsigned row, int line)
{
	int top = SL_ROW_TOP + row * ROW_PITCH;
	int y = top + 2;
	if (!slot_used(n)) {
		kz_copy(176, SL_GLYPH_Y, 60, 18, SURF_SLPT, 272, top + 3, SURF_FRONT, true);
	} else {
		int x = SL_ROW_X;
		x += sl_glyph(x, y, 0, 16, 16);          // "No"
		x += sl_number(x, y, n, 2);
		x += sl_glyph(x, y, 17, 7, 12);          // "." and a space
		struct tm tm;
		if (slot_when(n, &tm)) {
			x += sl_number(x, y, tm.tm_year + 1900, 4);
			x += sl_glyph(x, y, 24, 8, 8);
			x += sl_number(x, y, tm.tm_mon + 1, 2);
			x += sl_glyph(x, y, 24, 8, 8);
			x += sl_number(x, y, tm.tm_mday, 2);
			x += 8;
			x += sl_number(x, y, tm.tm_hour, 2);
			x += sl_glyph(x, y, 33, 8, 8);
			x += sl_number(x, y, tm.tm_min, 2);
			x += sl_glyph(x, y, 33, 8, 8);
			x += sl_number(x, y, tm.tm_sec, 2);
		}
		slots_load();
		if (slots[n].memo[0]) { // a memo typed by the player
			label_utf8 = true;
			draw_label(SURF_FRONT, x + 14, top + 1, slots[n].memo, 0xffffff);
			label_utf8 = false;
		}
	}
	if (line) // 1 cyan (mouse over), 2 red (saved last)
		kz_copy(12, line == 1 ? 93 : 125, 492, 3, SURF_SLPT, SL_ROW_X, top, SURF_FRONT, true);
}

// tab state: 0 white, 1 cyan, 3 grey (current page); tab 4 = close
static void slot_draw_tab(int t, int state)
{
	int cell = t < 4 ? t * 4 + state : 16 + state;
	int h = t < 4 ? SL_TAB_H : 60;
	kz_copy(cell * 28, 0, SL_TAB_W, h, SURF_SLPT, SL_TAB_X, sl_tab_y[t], SURF_FRONT, true);
}

static void slot_draw(unsigned page, bool save_mode, int hover_row, int hover_tab)
{
	(void)save_mode;
	kz_copy(0, 0, SCREEN_W, SCREEN_H, SURF_WORK, 0, 0, SURF_FRONT, false);
	unsigned last = slot_last_saved();
	for (unsigned i = 0; i < 10; i++) {
		unsigned n = page * 10 + i + 1;
		int line = (int)i == hover_row ? 1 : (n == last ? 2 : 0);
		slot_draw_row(n, i, line);
	}
	for (int t = 0; t < 5; t++)
		slot_draw_tab(t, t == (int)page ? 3 : (t == hover_tab ? 1 : 0));
	gfx_dirty(SURF_FRONT, 0, 0, SCREEN_W, SCREEN_H);
}

/*
 * Confirm windows of sl_pt.gcc (centred): save "데이터를 저장하시겠습니까?" with
 * [메모 편집] [확인] [취소], the memo window with a text field, and load
 * "데이터를 불러오시겠습니까?" with [확인] [취소]. Button hit boxes are relative to
 * the window. Returns 1 = OK, 0 = cancel, 2 = edit memo.
 */
struct dlg_btn { int x, y, w, h; };
static int sl_dialog_text(int kind, const char *text); // text: replaces the baked-in question (load window)
static int sl_dialog(int kind) // 0 save, 1 memo, 2 load
{
	return sl_dialog_text(kind, NULL);
}

static int sl_dialog_text(int kind, const char *text)
{
	static const struct { int sx, sy, w, h; } img[3] = {
		{ 0, 152, 385, 104 }, { 0, 256, 385, 129 }, { 385, 156, 271, 94 } };
	static const struct dlg_btn btn[3][3] = {
		{ { 33, 54, 86, 22 }, { 149, 54, 86, 22 }, { 266, 54, 86, 22 } },    // memo, ok, cancel
		{ { 22, 90, 96, 24 }, { 148, 90, 90, 24 }, { 262, 90, 92, 24 } },    // clear, ok, cancel
		{ { 0, 0, 0, 0 }, { 32, 47, 86, 22 }, { 149, 47, 86, 22 } } };       // -, ok, cancel
	int w = img[kind].w, h = img[kind].h;
	int x0 = (SCREEN_W - w) / 2, y0 = (SCREEN_H - h) / 2;
	kz_copy(0, 0, SCREEN_W, SCREEN_H, SURF_FRONT, 0, 0, SURF_NEW, false);
	kz_copy(img[kind].sx, img[kind].sy, w, h, SURF_SLPT, x0, y0, SURF_FRONT, true);
	if (text) {
		// another question on the load window: black out the baked-in line, write ours
		kz_fill(x0 + 28, y0 + 18, 216, 30, SURF_FRONT, 0x000000);
		label_utf8 = true;
		int tw = sel_text_width(text);
		int tx = x0 + 136 - tw / 2, ty = y0 + 25;
		draw_label(SURF_FRONT, tx + 1, ty + 1, text, 0x000000);
		draw_label(SURF_FRONT, tx, ty, text, 0xffffff);
		label_utf8 = false;
	}
	gfx_dirty(SURF_FRONT, 0, 0, SCREEN_W, SCREEN_H);
	int result = -1;
	while (result < 0) {
		vm_peek();
		vm_delay(16);
		if (input_down(INPUT_CANCEL)) {
			input_wait_until_up(INPUT_CANCEL);
			result = 0;
		} else if (input_down(INPUT_ACTIVATE)) {
			unsigned cx, cy;
			cursor_get_pos(&cx, &cy);
			input_wait_until_up(INPUT_ACTIVATE);
			for (int b = 0; b < 3; b++) {
				if (!btn[kind][b].w)
					continue;
				if ((int)cx >= x0 + btn[kind][b].x && (int)cx < x0 + btn[kind][b].x + btn[kind][b].w
						&& (int)cy >= y0 + btn[kind][b].y
						&& (int)cy < y0 + btn[kind][b].y + btn[kind][b].h) {
					// save: 0 memo, 1 ok, 2 cancel; load: 1 ok, 2 cancel
					result = b == 1 ? 1 : (b == 2 ? 0 : 2);
					if (kind == 1 && b == 0)
						result = 3; // clear the memo
				}
			}
		}
	}
	kz_copy(0, 0, SCREEN_W, SCREEN_H, SURF_NEW, 0, 0, SURF_FRONT, false);
	gfx_dirty(SURF_FRONT, 0, 0, SCREEN_W, SCREEN_H);
	return result;
}

// memo typing (SDL text input, UTF-8)
static bool memo_typing;
static char memo_buf[60];

static bool kz_handle_event(SDL_Event *e)
{
	if (!memo_typing)
		return false;
	if (e->type == SDL_TEXTINPUT) {
		size_t len = strlen(memo_buf), add = strlen(e->text.text);
		if (len + add < sizeof(memo_buf))
			memcpy(memo_buf + len, e->text.text, add + 1);
		return true;
	}
	if (e->type == SDL_KEYDOWN && e->key.keysym.sym == SDLK_BACKSPACE) {
		size_t len = strlen(memo_buf);
		while (len > 0 && (memo_buf[len - 1] & 0xc0) == 0x80)
			len--;
		if (len > 0)
			memo_buf[len - 1] = 0;
		return true;
	}
	return false;
}

// returns false when cancelled
static bool memo_edit(void)
{
	kz_copy(0, 0, SCREEN_W, SCREEN_H, SURF_FRONT, 0, 0, SURF_NEW, false);
	int x0 = (SCREEN_W - 385) / 2, y0 = (SCREEN_H - 129) / 2;
	memo_typing = true;
	SDL_StartTextInput();
	bool redraw = true, done = false, ok = false;
	while (!done) {
		if (redraw) {
			kz_copy(0, 0, SCREEN_W, SCREEN_H, SURF_NEW, 0, 0, SURF_FRONT, false);
			kz_copy(0, 256, 385, 129, SURF_SLPT, x0, y0, SURF_FRONT, true);
			label_utf8 = true;
			draw_label(SURF_FRONT, x0 + 30, y0 + 52, memo_buf, 0xffffff);
			label_utf8 = false;
			gfx_dirty(SURF_FRONT, 0, 0, SCREEN_W, SCREEN_H);
			redraw = false;
		}
		static char shown[60];
		if (strcmp(shown, memo_buf)) {
			snprintf(shown, sizeof(shown), "%s", memo_buf);
			redraw = true;
		}
		vm_peek();
		vm_delay(16);
		if (input_down(INPUT_CANCEL)) {
			input_wait_until_up(INPUT_CANCEL);
			done = true;
		} else if (input_down(INPUT_ACTIVATE)) {
			unsigned cx, cy;
			cursor_get_pos(&cx, &cy);
			input_wait_until_up(INPUT_ACTIVATE);
			int lx = (int)cx - x0, ly = (int)cy - y0;
			if (ly >= 90 && ly < 114) {
				if (lx >= 22 && lx < 118) {
					memo_buf[0] = 0;
					redraw = true;
				} else if (lx >= 148 && lx < 238) {
					ok = true;
					done = true;
				} else if (lx >= 262 && lx < 354) {
					done = true;
				}
			}
		}
	}
	memo_typing = false;
	SDL_StopTextInput();
	kz_copy(0, 0, SCREEN_W, SCREEN_H, SURF_NEW, 0, 0, SURF_FRONT, false);
	gfx_dirty(SURF_FRONT, 0, 0, SCREEN_W, SCREEN_H);
	return ok;
}

static bool slot_confirm(const char *question)
{
	return sl_dialog_text(2, question) == 1;
}

// returns when the screen is closed or a slot was loaded
static void slot_screen(bool save_mode)
{
	present();
	kz_copy(0, 0, SCREEN_W, SCREEN_H, SURF_FRONT, 0, 0, SURF_SAVE, false); // what to return to
	// panel on a copy of the picture, kept in SURF_WORK
	kz_copy(0, 0, SCREEN_W, SCREEN_H, SURF_FRONT, 0, 0, SURF_NEW, false);
	{
		unsigned keep = sv(SV_DST_SURFACE);
		load_cg_surface(save_mode ? "sl_save.gcc" : "sl_load.gcc", SURF_WORK);
		sv_set(SV_DST_SURFACE, keep);
	}
	// SURF_WORK now has the panel at (8,8); put it over the picture
	kz_copy(0, 0, SCREEN_W, SCREEN_H, SURF_NEW, 0, 0, SURF_FRONT, false);
	// (the picture carries its own position (8,8))
	kz_copy(PANEL_X, PANEL_Y, 624, 464, SURF_WORK, PANEL_X, PANEL_Y, SURF_FRONT, true);
	kz_copy(0, 0, SCREEN_W, SCREEN_H, SURF_FRONT, 0, 0, SURF_WORK, false);

	unsigned page = 0;
	int shown_row = -2, shown_tab = -2;
	bool redraw = true;
	while (true) {
		unsigned cx, cy;
		cursor_get_pos(&cx, &cy);
		int hrow = -1, htab = -1;
		if ((int)cx >= 40 && (int)cx < 548) {
			int r = ((int)cy - SL_ROW_TOP + 8) / ROW_PITCH;
			if ((int)cy >= SL_ROW_TOP - 8 && r >= 0 && r <= 9)
				hrow = r;
		}
		for (int t = 0; t < 5; t++) {
			if ((int)cx >= SL_TAB_X && (int)cx < SL_TAB_X + SL_TAB_W && (int)cy >= sl_tab_y[t]
					&& (int)cy < sl_tab_y[t] + (t < 4 ? SL_TAB_H : 60))
				htab = t;
		}
		if (htab == (int)page)
			htab = -1;
		if (redraw || hrow != shown_row || htab != shown_tab) {
			slot_draw(page, save_mode, hrow, htab);
			shown_row = hrow;
			shown_tab = htab;
			redraw = false;
		}
		vm_peek();
		vm_delay(16);
		if (input_down(INPUT_CANCEL)) {
			input_wait_until_up(INPUT_CANCEL);
			break;
		}
		if (!input_down(INPUT_ACTIVATE))
			continue;
		input_wait_until_up(INPUT_ACTIVATE);
		cursor_get_pos(&cx, &cy);
		int hit = -1;
		for (int t = 0; t < 5; t++) {
			if ((int)cx >= SL_TAB_X && (int)cx < SL_TAB_X + SL_TAB_W && (int)cy >= sl_tab_y[t]
					&& (int)cy < sl_tab_y[t] + (t < 4 ? SL_TAB_H : 60))
				hit = t;
		}
		if (hit == 4)
			break;
		if (hit >= 0) {
			page = hit;
			redraw = true;
			continue;
		}
		if ((int)cx < 40 || (int)cx >= 548)
			continue;
		int row = ((int)cy - SL_ROW_TOP + 8) / ROW_PITCH;
		if (row < 0 || row > 9 || (int)cy < SL_ROW_TOP - 8)
			continue;
		unsigned n = page * 10 + row + 1;
		if (save_mode) {
			redraw = true;
			memo_buf[0] = 0;
			int r;
			while ((r = sl_dialog(0)) == 2) {
				if (memo_edit()) {
					// the memo typed in the window is kept for this save
				} else {
					memo_buf[0] = 0;
				}
			}
			if (r != 1)
				continue;
			save_memo = memo_buf;
			save_slot(n);
			save_memo = NULL;
		} else if (slot_used(n)) {
			if (sl_dialog(2) != 1) {
				redraw = true;
				continue;
			}
			load_slot(n);
			return;
		}
	}
	kz_copy(0, 0, SCREEN_W, SCREEN_H, SURF_SAVE, 0, 0, SURF_FRONT, false);
}

// Util 38: the load screen (title "continue")
static void util_load_screen(struct param_list *params)
{
	slot_screen(false);
}

// ---- system menu (right click / Esc while waiting) ----
static void wait_any_click(void)
{
	while (true) {
		vm_peek();
		vm_delay(16);
		if (input_down(INPUT_ACTIVATE)) {
			input_wait_until_up(INPUT_ACTIVATE);
			return;
		}
		if (input_down(INPUT_CANCEL)) {
			input_wait_until_up(INPUT_CANCEL);
			return;
		}
	}
}

/*
 * Dialogue history (original look, measured in Wine): the scene darkened to
 * half brightness, entries 76 px apart (first one centred on y=22), text from
 * x=32 in 18 px lines, a speaker icon at x=4 for entries that had a voice
 * (click = hear it again), and the 44 px scroll bar of backlog.gcc on the
 * right edge (x=596): up arrow on top, down arrow at the bottom, a silver
 * diamond on the track that shows where we are. The newest entry is at the
 * bottom of the first page; Up / wheel / the arrows go back in time.
 */
#define BL_ENTRY_TOP   14
#define BL_PITCH       76
#define BL_PER_PAGE    6
#define BL_TEXT_X      32
#define BL_BAR_X       596

static void backlog_wrap(const char *text, char lines[4][512])
{
	for (int i = 0; i < 4; i++)
		lines[i][0] = 0;
	int li = 0, w = 0;
	const uint8_t *t = (const uint8_t*)text;
	while (*t && li < 4) {
		const uint8_t *start = t;
		bool wide;
		label_next(&t, false, &wide);
		int cw = wide ? FONT_SIZE : FONT_SIZE / 2;
		if (w + cw > 548) {
			li++;
			w = 0;
			if (li >= 4)
				break;
		}
		size_t len = t - start, cur = strlen(lines[li]);
		if (cur + len < 500) {
			memcpy(lines[li] + cur, start, len);
			lines[li][cur + len] = 0;
		}
		w += cw;
	}
}

static void backlog_screen(void)
{
	// `scroll` = how many entries newer than the bottom one are hidden
	int total = (int)backlog_count;
	int max_scroll = total > BL_PER_PAGE ? total - BL_PER_PAGE : 0;
	int scroll = 0;
	bool redraw = true;
	// darkened scene (without the message window and the menu logo)
	kz_copy(0, 0, SCREEN_W, SCREEN_H, SURF_SCREEN, 0, 0, SURF_NEW, false);
	{
		SDL_Surface *d = surf(SURF_NEW);
		for (int y = 0; y < SCREEN_H; y++) {
			uint8_t *p = px(d, 0, y);
			for (int x = 0; x < SCREEN_W * 3; x++)
				p[x] >>= 1;
		}
	}
	while (true) {
		if (redraw) {
			kz_copy(0, 0, SCREEN_W, SCREEN_H, SURF_NEW, 0, 0, SURF_FRONT, false);
			label_utf8 = true;
			for (int k = 0; k < BL_PER_PAGE; k++) {
				// k = 0 is the newest shown entry, at the bottom
				int idx = total - 1 - scroll - k;
				if (idx < 0)
					break;
				int slot = BL_PER_PAGE - 1 - k;
				int top = BL_ENTRY_TOP + slot * BL_PITCH;
				char lines[4][512];
				backlog_wrap(backlog[idx], lines);
				for (int l = 0; l < 4 && lines[l][0]; l++)
					draw_label(SURF_FRONT, BL_TEXT_X, top + l * 18 - 1, lines[l], 0xffffff);
				if (backlog_voice[idx][0])
					kz_copy(48, 99, 19, 22, SURF_BKLOG, 4, top - 2, SURF_FRONT, true);
			}
			label_utf8 = false;
			// scroll bar and the diamond
			kz_copy(0, 0, 44, 480, SURF_BKLOG, BL_BAR_X, 0, SURF_FRONT, true);
			int track_top = 36, track_bot = 430;
			int ty = max_scroll ? track_bot - (track_bot - track_top) * scroll / max_scroll : track_bot;
			kz_copy(44, 60, 20, 24, SURF_BKLOG, BL_BAR_X + 12, ty, SURF_FRONT, true);
			gfx_dirty(SURF_FRONT, 0, 0, SCREEN_W, SCREEN_H);
			redraw = false;
		}
		vm_peek();
		vm_delay(16);
		if (input_down(INPUT_CANCEL)) {
			input_wait_until_up(INPUT_CANCEL);
			return;
		}
		if (input_down(INPUT_UP) || input_down(INPUT_PAGE_UP)) {
			input_wait_until_up(INPUT_UP);
			if (scroll < max_scroll) { scroll++; redraw = true; }
		} else if (input_down(INPUT_DOWN) || input_down(INPUT_PAGE_DOWN)) {
			input_wait_until_up(INPUT_DOWN);
			if (scroll > 0) { scroll--; redraw = true; }
		} else if (input_down(INPUT_ACTIVATE)) {
			unsigned cx, cy;
			cursor_get_pos(&cx, &cy);
			input_wait_until_up(INPUT_ACTIVATE);
			if ((int)cx >= BL_BAR_X) {
				if (cy < 56) {
					if (scroll < max_scroll) { scroll++; redraw = true; }
				} else if (cy >= 440) {
					if (scroll > 0) { scroll--; redraw = true; }
				}
			} else if ((int)cx < 28) {
				// the speaker icon: hear the voice again
				for (int k = 0; k < BL_PER_PAGE; k++) {
					int idx = total - 1 - scroll - k;
					int top = BL_ENTRY_TOP + (BL_PER_PAGE - 1 - k) * BL_PITCH;
					if (idx >= 0 && backlog_voice[idx][0] && (int)cy >= top - 4 && (int)cy < top + 22) {
						audio_voice_play(backlog_voice[idx], 0);
						break;
					}
				}
			}
		}
	}
}

/*
 * Settings (original screen, setting.gcc 592x464 per page drawn at (24,8)):
 * page 1 = sound (BGM / effects / voice: on / off + volume bar, male and
 * female voices on / off) and text (skip read text on / off, auto advance
 * on / off + speed bar); page 2 = message window colour (R, G, B bars and a
 * transparency bar with a preview box) and screen effects on / off. Buttons
 * below: back / next page / defaults / OK / cancel / apply.
 * Positions were measured against the original in Wine (screen = sheet +
 * (24,8); page 2 starts at sheet y 464): toggle plates 33x19 (on) at the
 * listed x and 26x19 (off) 48 px to the right; bars: fill rows 20 px high
 * under the copper line, x from 296 to 570.
 */
static bool mute_bgm, mute_se, mute_voice;

struct kz_cfg {
	uint8_t magic;
	uint8_t on[3];     // BGM, effects, voice
	uint8_t vol[3];    // 0..255
	uint8_t man, girl; // male / female voices
	uint8_t skip, autoon, autospd;
	uint8_t r, g, b, mix, effect;
};
#define CFG_MAGIC 0x4b
static struct kz_cfg cfg;

static void cfg_defaults(struct kz_cfg *c)
{
	memset(c, 0, sizeof(*c));
	c->magic = CFG_MAGIC;
	for (int i = 0; i < 3; i++) {
		c->on[i] = 1;
		c->vol[i] = 255;
	}
	c->man = c->girl = 1;
	c->autospd = 128;
	c->r = c->g = c->b = 64;
	c->mix = 64;
	c->effect = 1;
}

static void apply_volumes(void)
{
	static const char *vkeys[3] = { "VOLBGM", "VOLEFFECT", "VOLVOICE" };
	static const char *mkeys[3] = { "MUTEBGM", "MUTEEFFECT", "MUTEVOICE" };
	for (int i = 0; i < 3; i++) {
		char buf[16];
		snprintf(buf, sizeof(buf), "%d", cfg.vol[i]);
		config_ini_set("SOUND", vkeys[i], buf);
		config_ini_set("SOUND", mkeys[i], cfg.on[i] ? "0" : "1");
	}
	mute_bgm = !cfg.on[0];
	mute_se = !cfg.on[1];
	mute_voice = !cfg.on[2];
	int v = cfg.on[0] ? -5000 + 5000 * cfg.vol[0] / 255 : AUDIO_VOLUME_MIN;
	audio_set_volume(AUDIO_CH_BGM, v);
	v = cfg.on[1] ? -5000 + 5000 * cfg.vol[1] / 255 : AUDIO_VOLUME_MIN;
	for (int c = 0; c < 3; c++)
		audio_set_volume(AUDIO_CH_SE(c), v);
	v = cfg.on[2] ? -5000 + 5000 * cfg.vol[2] / 255 : AUDIO_VOLUME_MIN;
	audio_set_volume(AUDIO_CH_VOICE0, v);
	// message window colour (read by msgwin_draw_frame)
	static const char *ckeys[4] = { "BGRED", "BGGREEN", "BGBLUE", "MIXED" };
	const uint8_t cv[4] = { cfg.r, cfg.g, cfg.b, cfg.mix };
	for (int i = 0; i < 4; i++) {
		char buf[16];
		snprintf(buf, sizeof(buf), "%d", cv[i]);
		config_ini_set("MESSAGE", ckeys[i], buf);
	}
}

static void settings_load(void)
{
	cfg_defaults(&cfg);
	struct kz_cfg tmp;
	uint8_t old[3];
	if (save_read("savedata/KZCFG.DAT", &tmp, sizeof(tmp)) && tmp.magic == CFG_MAGIC) {
		cfg = tmp;
	} else if (save_read("savedata/KZCONFIG.DAT", old, 3)) {
		for (int i = 0; i < 3; i++)
			cfg.vol[i] = min((int)old[i], 10) * 255 / 10; // earlier versions: 0..10
	} else {
		static const char *keys[3] = { "VOLBGM", "VOLEFFECT", "VOLVOICE" };
		for (int i = 0; i < 3; i++)
			cfg.vol[i] = min(max(ini_int("SOUND", keys[i], 255), 0), 255);
		static const char *mkeys[3] = { "MUTEBGM", "MUTEEFFECT", "MUTEVOICE" };
		for (int i = 0; i < 3; i++)
			cfg.on[i] = !ini_int("SOUND", mkeys[i], 0);
		cfg.r = ini_int("MESSAGE", "BGRED", 64);
		cfg.g = ini_int("MESSAGE", "BGGREEN", 64);
		cfg.b = ini_int("MESSAGE", "BGBLUE", 64);
		cfg.mix = ini_int("MESSAGE", "MIXED", 64);
	}
}

static void settings_store(void)
{
	save_write("savedata/KZCFG.DAT", &cfg, sizeof(cfg));
}

// ---- layout (screen coordinates) ----
struct st_toggle { int page, y, on_x; uint8_t *v; bool invert; };
struct st_bar { int page, y; uint8_t *v; int kind; }; // kind: 0 purple, 1 red, 2 green, 3 blue, 4 white
#define ST_BAR_X0 296
#define ST_BAR_W  274
#define ST_BTN_Y  421

static const struct { int x, w; } st_btn[6] = {
	{ 58, 42 }, { 126, 42 }, { 195, 112 }, { 334, 66 }, { 425, 75 }, { 519, 72 } };
static const struct { int sx, w; } st_btn_src[6] = {
	{ 5, 42 }, { 57, 42 }, { 112, 112 }, { 240, 66 }, { 321, 75 }, { 404, 72 } };

static void st_blit_strip(int sx, int w, int state, int dx, int dy)
{
	kz_copy(sx, 931 + 24 * state, w, 19, SURF_SETTING, dx, dy, SURF_FRONT, false);
}

static void st_draw_toggle(int on_x, int y, bool is_on, int hover)
{
	// the selected plate is red, the other one normal (cyan when the mouse is over it)
	st_blit_strip(483, 33, is_on ? 2 : (hover == 0 ? 1 : 0), on_x, y);
	st_blit_strip(519, 26, !is_on ? 2 : (hover == 1 ? 1 : 0), on_x + 48, y);
}

static void st_draw_bar(int y, int value, bool active)
{
	// the page picture holds the whole gradient; the original keeps it and only
	// moves the marker, and blanks the bar while the sound is switched off
	if (!active) {
		kz_fill(ST_BAR_X0, y, ST_BAR_W, 20, SURF_FRONT, 0x000000);
		return;
	}
	int x = ST_BAR_X0 + value * ST_BAR_W / 255;
	kz_copy(552, 926, 20, 22, SURF_SETTING, x - 10, y - 1, SURF_FRONT, true);
}

static void settings_screen(void)
{
	static const struct { int page, y, on_x; int field; bool inv; } toggles[] = {
		{ 0, 79, 179, 0, false }, { 0, 127, 179, 1, false }, { 0, 175, 179, 2, false },
		{ 0, 223, 291, 3, false }, { 0, 223, 507, 4, false },
		{ 0, 311, 291, 5, true }, { 0, 359, 179, 6, true },
		{ 1, 357, 206, 7, false } };
	static const struct { int page, y, field; } bars[] = {
		{ 0, 78, 0 }, { 0, 126, 1 }, { 0, 174, 2 }, { 0, 358, 3 },
		{ 1, 78, 4 }, { 1, 134, 5 }, { 1, 190, 6 }, { 1, 246, 7 } };
	struct kz_cfg work = cfg, before = cfg;
	int page = 0, drag = -1, shown_sig = -1;
	kz_copy(0, 0, SCREEN_W, SCREEN_H, SURF_SCREEN, 0, 0, SURF_WORK, false);
	while (true) {
		vm_peek();
		vm_delay(16);
		// (the position is read after the events were handled: a fast move+click works)
		unsigned cx, cy;
		cursor_get_pos(&cx, &cy);
		int hover_btn = -1;
		for (int i = 0; i < 6; i++)
			if ((int)cx >= st_btn[i].x && (int)cx < st_btn[i].x + st_btn[i].w && (int)cy >= ST_BTN_Y
					&& (int)cy < ST_BTN_Y + 19 && !((i == 0 && page == 0) || (i == 1 && page == 1)))
				hover_btn = i;
		int hover_tog = -1, hover_side = -1;
		for (unsigned t = 0; t < sizeof(toggles) / sizeof(toggles[0]); t++) {
			if (toggles[t].page != page)
				continue;
			if ((int)cy >= toggles[t].y && (int)cy < toggles[t].y + 19) {
				if ((int)cx >= toggles[t].on_x && (int)cx < toggles[t].on_x + 33) {
					hover_tog = t;
					hover_side = 0;
				} else if ((int)cx >= toggles[t].on_x + 48 && (int)cx < toggles[t].on_x + 74) {
					hover_tog = t;
					hover_side = 1;
				}
			}
		}
		// current values as an array view
		uint8_t *f[8] = { &work.on[0], &work.on[1], &work.on[2], &work.man, &work.girl, &work.skip,
			&work.autoon, &work.effect };
		uint8_t *bv[8] = { &work.vol[0], &work.vol[1], &work.vol[2], &work.autospd, &work.r, &work.g,
			&work.b, NULL };
		uint8_t alpha_view = 255 - work.mix;
		int sig = page * 7 + hover_btn * 131 + hover_tog * 17 + hover_side * 3;
		for (int i = 0; i < 8; i++)
			sig = sig * 31 + *f[i];
		for (int i = 0; i < 7; i++)
			sig = sig * 31 + *bv[i];
		sig = sig * 31 + alpha_view;
		if (sig != shown_sig) {
			shown_sig = sig;
			kz_copy(0, 0, SCREEN_W, SCREEN_H, SURF_WORK, 0, 0, SURF_FRONT, false);
			kz_copy(0, 464 * page, 592, 464, SURF_SETTING, 24, 8, SURF_FRONT, false);
			for (unsigned t = 0; t < sizeof(toggles) / sizeof(toggles[0]); t++) {
				if (toggles[t].page != page)
					continue;
				bool is_on = *f[toggles[t].field] != 0;
				if (toggles[t].inv) // skip / auto: the value is "on = 1"
					is_on = *f[toggles[t].field] != 0;
				st_draw_toggle(toggles[t].on_x, toggles[t].y, is_on,
						(int)t == hover_tog ? hover_side : -1);
			}
			for (unsigned k = 0; k < sizeof(bars) / sizeof(bars[0]); k++) {
				if (bars[k].page != page)
					continue;
				int fld = bars[k].field;
				int val;
				bool active = true;
				if (fld < 3) { val = work.vol[fld]; active = work.on[fld]; }
				else if (fld == 3) { val = work.autospd; active = work.autoon; }
				else if (fld == 4) val = work.r;
				else if (fld == 5) val = work.g;
				else if (fld == 6) val = work.b;
				else val = alpha_view;
				st_draw_bar(bars[k].y, val, active);
			}
			if (page == 1) { // preview of the window colour
				int m = work.mix;
				uint32_t col = (((work.r * (255 - m) + 40 * m) / 255) << 16) |
					(((work.g * (255 - m) + 40 * m) / 255) << 8) | ((work.b * (255 - m) + 40 * m) / 255);
				kz_fill(272, 288, 326, 48, SURF_FRONT, col);
			}
			for (int i = 0; i < 6; i++) {
				bool disabled = (i == 0 && page == 0) || (i == 1 && page == 1);
				st_blit_strip(st_btn_src[i].sx, st_btn_src[i].w, disabled ? 3 : (i == hover_btn ? 1 : 0),
						st_btn[i].x, ST_BTN_Y);
			}
			gfx_dirty(SURF_FRONT, 0, 0, SCREEN_W, SCREEN_H);
		}
		if (input_down(INPUT_CANCEL)) {
			input_wait_until_up(INPUT_CANCEL);
			break;
		}
		bool down = input_down(INPUT_ACTIVATE);
		if (!down) {
			drag = -1;
			continue;
		}
		if (getenv("KZ_DBG_SET"))
			NOTICE("settings click at %u,%u page %d btn %d tog %d side %d", cx, cy, page, hover_btn, hover_tog, hover_side);
		// bars: click or drag
		if (drag < 0) {
			for (unsigned k = 0; k < sizeof(bars) / sizeof(bars[0]); k++)
				if (bars[k].page == page && (int)cy >= bars[k].y - 3 && (int)cy < bars[k].y + 23 &&
						(int)cx >= ST_BAR_X0 - 8 && (int)cx < ST_BAR_X0 + ST_BAR_W + 8)
					drag = k;
		}
		if (drag >= 0) {
			int v = ((int)cx - ST_BAR_X0) * 255 / ST_BAR_W;
			v = v < 0 ? 0 : (v > 255 ? 255 : v);
			int fld = bars[drag].field;
			if (fld < 3) work.vol[fld] = v;
			else if (fld == 3) work.autospd = v;
			else if (fld == 4) work.r = v;
			else if (fld == 5) work.g = v;
			else if (fld == 6) work.b = v;
			else work.mix = 255 - v;
			cfg = work;
			apply_volumes();
			continue; // keep reading the mouse while the button is down
		}
		input_wait_until_up(INPUT_ACTIVATE);
		if (hover_tog >= 0) {
			*f[toggles[hover_tog].field] = hover_side == 0;
			cfg = work;
			apply_volumes();
			continue;
		}
		if (hover_btn >= 0) {
			switch (hover_btn) {
			case 0: page = 0; break;
			case 1: page = 1; break;
			case 2: {
				struct kz_cfg d;
				cfg_defaults(&d);
				work = d;
				break;
			}
			case 3: // OK
				cfg = work;
				apply_volumes();
				settings_store();
				return;
			case 4: // cancel
				cfg = before;
				apply_volumes();
				return;
			case 5: // apply
				cfg = work;
				apply_volumes();
				settings_store();
				before = cfg;
				break;
			}
		}
	}
	cfg = before;
	apply_volumes();
}

static void back_to_title(void)
{
	struct vm_resume_frame frame = { .ip = 0 };
	snprintf(frame.mes_name, sizeof(frame.mes_name), "%s", "START.MES");
	vm_call_stack_set_resume(&frame, 1);
	kz_unwinding = true;
	vm.ip.code = (uint8_t*)end_code;
	vm.ip.ptr = 0;
	audio_stop(AUDIO_CH_BGM);
	for (int c = 0; c < 3; c++)
		audio_stop(AUDIO_CH_SE(c));
	audio_voice_stop(0);
	wave_on = false;
	// the title has no message window (the script that shows it is not run again)
	msgwin_hide();
	msgwin_clear_text();
	for (unsigned k = 0; k < AX_STREAMS; k++)
		ax[k].state = 0xff;
}

/*
 * The original system menu (seen in Wine): the scene without the message
 * window, the title logo at the top left (8,15) and eight picture buttons
 * from menu.gcc, each 192x36 (top row of the sheet: save / load / history /
 * cancel, second row: hide window / settings / title / quit). Positions:
 * save, load, history at x=436 (y 16, 64, 112), hide, settings, title, quit
 * at x=20 (y 292, 340, 388, 436), cancel at (436, 436). Load is grey while
 * there is no save at all. Hover = the cyan text cell (checked: grey cell is
 * drawn over the button at (+12,+4), 168x28).
 */
static const struct { int x, y; int col, row; } sm_btn[8] = {
	{ 436, 16, 0, 0 }, { 436, 64, 1, 0 }, { 436, 112, 2, 0 }, { 436, 436, 3, 0 },
	{ 20, 292, 0, 1 }, { 20, 340, 1, 1 }, { 20, 388, 2, 1 }, { 20, 436, 3, 1 },
};
// action of each button (index of the switch below)
static const int sm_action[8] = { 0, 1, 2, 7, 3, 4, 5, 6 };

static bool any_slot_used(void)
{
	for (unsigned n = 1; n <= NR_SLOTS; n++)
		if (slot_used(n))
			return true;
	return false;
}

// state: 0 normal, 1 hover (cyan), 2 pressed (red), 3 grey
static void sm_draw_button(int i, int state)
{
	int x = sm_btn[i].x, y = sm_btn[i].y;
	kz_copy(sm_btn[i].col * 192, sm_btn[i].row * 36, 192, 36, SURF_MENU, x, y, SURF_FRONT, true);
	if (state) {
		// 4 states of 28 rows: group A (save/load/history/cancel) from y=72,
		// group B (hide/settings/title/quit) from y=184
		int base = (sm_btn[i].row ? 184 : 72) + state * 28;
		kz_copy(sm_btn[i].col * 168, base, 168, 28, SURF_MENU, x + 12, y + 4, SURF_FRONT, true);
	}
}

static void system_menu(void)
{
	present();
	// background: the scene without the message window
	kz_copy(0, 0, SCREEN_W, SCREEN_H, SURF_SCREEN, 0, 0, SURF_WORK, false);
	kz_copy(0, 299, 367, 71, SURF_MENU, 8, 15, SURF_WORK, true);
	bool load_ok = any_slot_used();
	int state[8];
	for (int i = 0; i < 8; i++)
		state[i] = (i == 1 && !load_ok) ? 3 : 0;
	int shown[8];
	for (int i = 0; i < 8; i++)
		shown[i] = -1;
	int chosen = -1;
	while (chosen < 0) {
		int h = -1;
		unsigned cx, cy;
		cursor_get_pos(&cx, &cy);
		for (int i = 0; i < 8; i++) {
			if ((int)cx >= sm_btn[i].x && (int)cx < sm_btn[i].x + 192 && (int)cy >= sm_btn[i].y
					&& (int)cy < sm_btn[i].y + 36)
				h = i;
		}
		bool changed = false;
		for (int i = 0; i < 8; i++) {
			int st = (i == 1 && !load_ok) ? 3 : (i == h ? 1 : 0);
			if (st != shown[i]) {
				if (!changed) {
					if (shown[0] < 0)
						kz_copy(0, 0, SCREEN_W, SCREEN_H, SURF_WORK, 0, 0, SURF_FRONT, false);
					changed = true;
				}
				kz_copy(sm_btn[i].x, sm_btn[i].y, 192, 36, SURF_WORK, sm_btn[i].x, sm_btn[i].y,
						SURF_FRONT, false);
				sm_draw_button(i, st);
				shown[i] = st;
			}
		}
		if (changed)
			gfx_dirty(SURF_FRONT, 0, 0, SCREEN_W, SCREEN_H);
		vm_peek();
		vm_delay(16);
		if (input_down(INPUT_CANCEL)) {
			input_wait_until_up(INPUT_CANCEL);
			chosen = 7;
		} else if (h >= 0 && input_down(INPUT_ACTIVATE)) {
			input_wait_until_up(INPUT_ACTIVATE);
			if (!(h == 1 && !load_ok))
				chosen = sm_action[h];
		}
	}
	(void)state;
	label_utf8 = false;
	switch (chosen) {
	case 0:
		slot_screen(true);
		break;
	case 1:
		slot_screen(false);
		break;
	case 2:
		backlog_screen();
		break;
	case 3:
		kz_copy(0, 0, SCREEN_W, SCREEN_H, SURF_SCREEN, 0, 0, SURF_FRONT, false);
		wait_any_click();
		break;
	case 4:
		settings_screen();
		break;
	case 5:
		if (slot_confirm("타이틀로 돌아가시겠습니까?"))
			back_to_title();
		break;
	case 6:
		if (slot_confirm("게임을 종료하시겠습니까?"))
			sys_exit(0);
		break;
	}
	if (!kz_unwinding)
		present();
}

// ---- sound ----
/*
 * BGM and effects come from AWF archives holding raw 44.1 kHz 16-bit PCM:
 * bgm.AWF is stereo, effect.AWF / effect2.AWF / effect3.AWF are mono. Loop
 * points are in the archive index. Voices are Ogg files in voice.ARC.
 * Script side: 0x2f name (BGM), 0x30 name, ch (effect for channel 0..2),
 * 0x31 name (voice), 0x32 sub-command (below).
 */
static struct archive *bgm_arc, *se_arc[3];
static char bgm_name[40], se_name[3][40];
static bool mute_bgm, mute_se, mute_voice;

static struct archive *open_sound_archive(const char *name, unsigned flags)
{
	char *path = path_get_icase(name);
	if (!path)
		return NULL;
	struct archive *a = archive_open(path, ARCHIVE_RAW | flags);
	free(path);
	return a;
}

static void sound_init(void)
{
	bgm_arc = open_sound_archive("bgm.AWF", ARCHIVE_STEREO);
	se_arc[0] = open_sound_archive("effect.AWF", 0);
	se_arc[1] = open_sound_archive("effect2.AWF", 0);
	se_arc[2] = open_sound_archive("effect3.AWF", 0);
	if (!bgm_arc)
		WARNING("bgm.AWF not found");
	settings_load();
	apply_volumes();
}

static struct archive_data *find_effect(const char *name)
{
	for (int i = 0; i < 3; i++) {
		if (!se_arc[i])
			continue;
		struct archive_data *d = archive_get(se_arc[i], name);
		if (d)
			return d;
	}
	return NULL;
}

static void play_bgm_named(const char *name)
{
	if (mute_bgm || !bgm_arc)
		return;
	struct archive_data *d = archive_get(bgm_arc, name);
	if (!d) {
		WARNING("BGM not found: %s", name);
		return;
	}
	audio_play(AUDIO_CH_BGM, d, false);
	archive_data_release(d);
}

static void play_se_named(unsigned ch, const char *name)
{
	if (mute_se || ch > 2)
		return;
	struct archive_data *d = find_effect(name);
	if (!d) {
		WARNING("Effect not found: %s", name);
		return;
	}
	audio_play(AUDIO_CH_SE(ch), d, false);
	archive_data_release(d);
}

static void stmt_load_bgm(void)
{
	PARAMS(params);
	snprintf(bgm_name, sizeof(bgm_name), "%s", vm_string_param(&params, 0));
}

static void stmt_load_effect(void)
{
	PARAMS(params);
	unsigned ch = param(&params, 1, 0);
	if (ch > 2)
		VM_ERROR("Invalid effect channel: %u", ch);
	snprintf(se_name[ch], sizeof(se_name[ch]), "%s", vm_string_param(&params, 0));
}

static void stmt_voice(void)
{
	PARAMS(params);
	snprintf(cur_voice, sizeof(cur_voice), "%s", vm_string_param(&params, 0));
	if (mute_voice || input_down(INPUT_CTRL))
		return;
	audio_voice_play(vm_string_param(&params, 0), 0);
}

static void bgm_wait(void)
{
	while (audio_is_playing(AUDIO_CH_BGM) || audio_is_fading(AUDIO_CH_BGM)) {
		kz_peek();
		vm_delay(16);
	}
}

/*
 * 0x32: 0 BGM play, 1 BGM stop, 3 BGM fade out, 5 BGM volume, 6 wait for the BGM,
 * 16 (ch) effect play, 17 (ch) effect stop, 19 (ch, t) effect fade out,
 * 20 / 21 voice stop / wait, 22 voice volume.
 */
static void stmt_audio(void)
{
	PARAMS(params);
	unsigned ch;
	switch (param(&params, 0, 0)) {
	case 0:
		if (mute_bgm || !bgm_arc)
			break;
		{
			struct archive_data *d = archive_get(bgm_arc, bgm_name);
			if (!d) {
				WARNING("BGM not found: %s", bgm_name);
				break;
			}
			audio_play(AUDIO_CH_BGM, d, false);
			archive_data_release(d);
		}
		break;
	case 1:
		audio_stop(AUDIO_CH_BGM);
		break;
	case 3:
		audio_fade(AUDIO_CH_BGM, AUDIO_VOLUME_MIN, 1500, true, false);
		break;
	case 5:
		audio_set_volume(AUDIO_CH_BGM, -5000 + 50 * min(param(&params, 1, 100), 100));
		break;
	case 6:
		bgm_wait();
		break;
	case 16:
		ch = param(&params, 1, 0);
		if (ch > 2 || mute_se || !se_name[ch][0])
			break;
		{
			struct archive_data *d = find_effect(se_name[ch]);
			if (!d) {
				WARNING("Effect not found: %s", se_name[ch]);
				break;
			}
			audio_play(AUDIO_CH_SE(ch), d, false);
			archive_data_release(d);
		}
		break;
	case 17:
		ch = param(&params, 1, 0);
		if (ch <= 2)
			audio_stop(AUDIO_CH_SE(ch));
		break;
	case 19:
		ch = param(&params, 1, 0);
		if (ch <= 2)
			audio_fade(AUDIO_CH_SE(ch), AUDIO_VOLUME_MIN, 1000, true, false);
		break;
	case 20:
		audio_voice_stop(0);
		break;
	case 21:
		while (audio_is_playing(AUDIO_CH_VOICE0)) {
			vm_peek();
			vm_delay(16);
		}
		break;
	case 22:
		audio_set_volume(AUDIO_CH_VOICE0, -5000 + 50 * min(param(&params, 1, 100), 100));
		break;
	default:
		WARNING("Audio.function[%u] not implemented", param(&params, 0, 0));
	}
}

// ---- Util ----

static void util_msgwin_show(struct param_list *params)
{
	msgwin_show();
}

static void util_msgwin_hide(struct param_list *params)
{
	msgwin_hide();
}

// Util 3,n: 0 fade to black, 1 cross-fade to the new screen, 2 fade to white
/*
 * Util 3 (AI.exe 0x435780 / 0x4355f0 / 0x435870). 0 and 2 fade the screen to
 * black / white and stop the animations; the screen then stays as it is (the
 * original shows a copy) until 3, 1 brings in the picture of surface 0. 3, 1
 * without such a fade blends surface 1 over surface 0 instead (the galleries
 * prepare their page in surface 1 this way).
 */
static bool fade_mode;

static void util_fade(struct param_list *params)
{
	switch (param(params, 1, 1)) {
	case 0:
	case 2:
		for (unsigned k = 0; k < AX_STREAMS; k++)
			ax[k].state = 0xff;
		transition(0, 0, SCREEN_W, SCREEN_H, param(params, 1, 1) ? 0xffffff : 0x000000, 500);
		fade_mode = true;
		break;
	default:
		if (!fade_mode)
			kz_copy(0, 0, SCREEN_W, SCREEN_H, 1, 0, 0, SURF_SCREEN, false);
		transition(0, 0, SCREEN_W, SCREEN_H, -1, 500);
		fade_mode = false;
		break;
	}
}

/*
 * Util 5 / 8 / 35: the picture prepared in surface 1 is brought to the screen
 * with a transition (5: rectangle in system variables 8..11, 8: x, y, w, h,
 * 35: whole screen with the mask NN.msk).
 */
static void bring_from_back(int x, int y, int w, int h, unsigned ms)
{
	kz_copy(x, y, w, h, 1, x, y, SURF_SCREEN, false);
	transition(x, y, w, h, -1, ms);
}

static void util_rect_fade(struct param_list *params)
{
	bring_from_back(sv(SV_CG_X), sv(SV_CG_Y), sv(SV_CG_W), sv(SV_CG_H), 400);
}

// test switch KZ_DBG_SLOW=n: effects n times slower (to take screenshots)
static unsigned effect_slow(void)
{
	static int slow = -1;
	if (slow < 0) {
		const char *e = getenv("KZ_DBG_SLOW");
		slow = e ? max(1, atoi(e)) : 1;
	}
	return slow;
}

static bool skip_effect(void)
{
	return input_down(INPUT_CTRL) || input_down(INPUT_SHIFT);
}

/*
 * Util 8, x, y, w, h (AI.exe 0x43e933): surface 1's rectangle is drawn with its
 * mask over the screen; the new picture replaces the old two rows per step,
 * even rows from the top down and odd rows from the bottom up, ~1 ms a step.
 */
static void util_stripe(struct param_list *params)
{
	int x = param(params, 1, 0), y = param(params, 2, 0);
	int w = param(params, 3, SCREEN_W), h = param(params, 4, SCREEN_H);
	kz_copy(x, y, w, h, 1, x, y, SURF_SCREEN, true);
	if (x < 0) { w += x; x = 0; }
	if (y < 0) { h += y; y = 0; }
	w = min(w, SCREEN_W - x);
	h = min(h, SCREEN_H - y);
	compose_to(SURF_NEW);
	if (w > 0 && h > 1) {
		unsigned steps = h / 2, done = 0;
		const unsigned step_us = 1500 * effect_slow(); // the original waits for the next millisecond
		uint32_t start = vm_get_ticks();
		while (done < steps && !skip_effect()) {
			unsigned due = min(steps, (vm_get_ticks() - start) * 1000 / step_us + 1);
			for (; done < due; done++) {
				int top = y + done * 2, bottom = y + h - 1 - done * 2;
				kz_copy(x, top, w, 1, SURF_NEW, x, top, SURF_FRONT, false);
				kz_copy(x, bottom, w, 1, SURF_NEW, x, bottom, SURF_FRONT, false);
			}
			vm_peek();
			vm_delay(8);
		}
	}
	kz_copy(0, 0, SCREEN_W, SCREEN_H, SURF_NEW, 0, 0, SURF_FRONT, false);
}

/*
 * Util 35, n, 0 (AI.exe 0x43a0a0): wipe with NN.msk (sequence.ARC, 640x480
 * bytes, top down). For frames F = 32, 64 .. 352 every pixel whose mask band
 * k = m / 32 has started (0 < F - 32k <= 0x110) gets alpha min(255, F + 16 - m)
 * and the new picture is blended over the screen with it, again every frame;
 * then the new picture is copied. The frames are not timed in the original
 * (one screen update each); we take 30 ms.
 */
/*
 * AI.exe 0x43a0a0: wipe surface 1 onto the screen through mask NN.msk.  With
 * abortable set (its last argument 1, used by Util 40) a mouse click ends the
 * wipe early; returns true if it did.
 */
static bool mask_wipe(unsigned n, bool abortable)
{
	bool aborted = false;
	kz_copy(0, 0, SCREEN_W, SCREEN_H, 1, 0, 0, SURF_SCREEN, false);
	compose_to(SURF_NEW);
	char name[16];
	snprintf(name, sizeof(name), "%02u.msk", n);
	if (!seq_arc) {
		char *path = path_get_icase("sequence.ARC");
		if (path) {
			seq_arc = archive_open(path, ARCHIVE_RAW);
			free(path);
		}
	}
	struct archive_data *d = seq_arc ? archive_get(seq_arc, name) : NULL;
	if (!d || d->size < SCREEN_W * SCREEN_H) {
		WARNING("mask not found: %s", name);
		if (d)
			archive_data_release(d);
		kz_copy(0, 0, SCREEN_W, SCREEN_H, SURF_NEW, 0, 0, SURF_FRONT, false);
		fade_mode = false;
		return false;
	}
	uint8_t *alpha = xcalloc(SCREEN_W, SCREEN_H);
	SDL_Surface *nw = surf(SURF_NEW), *fr = surf(SURF_FRONT);
	vm_timer_t timer = vm_timer_create();
	for (int f = 0x20; f < 0x180 && !skip_effect(); f += 0x20) {
		if (abortable && (input_down(INPUT_ACTIVATE) || input_down(INPUT_CANCEL))) {
			aborted = true;
			break;
		}
		for (int yy = 0; yy < SCREEN_H; yy++) {
			const uint8_t *m = d->data + yy * SCREEN_W;
			uint8_t *a = alpha + yy * SCREEN_W;
			uint8_t *np = px(nw, 0, yy), *fp = px(fr, 0, yy);
			for (int xx = 0; xx < SCREEN_W; xx++, np += 3, fp += 3) {
				int c = f - (m[xx] & 0xe0);
				if (c > 0 && c <= 0x110)
					a[xx] = min(255, f + 16 - m[xx]);
				unsigned v = a[xx];
				if (!v)
					continue;
				fp[0] += ((int)np[0] - fp[0]) * (int)v / 255;
				fp[1] += ((int)np[1] - fp[1]) * (int)v / 255;
				fp[2] += ((int)np[2] - fp[2]) * (int)v / 255;
			}
		}
		gfx_dirty(SURF_FRONT, 0, 0, SCREEN_W, SCREEN_H);
		vm_peek();
		vm_timer_tick(&timer, 30 * effect_slow());
	}
	free(alpha);
	archive_data_release(d);
	kz_copy(0, 0, SCREEN_W, SCREEN_H, SURF_NEW, 0, 0, SURF_FRONT, false);
	fade_mode = false;
	return aborted;
}

static void util_mask_wipe(struct param_list *params)
{
	mask_wipe(param(params, 1, 0), false);
}

/*
 * Util 40 (AI.exe 0x43ad90), used by the bad endings OVER3/16/18 after the
 * spg00 picture: spg01, spg01_1, spg01_2, spg02, spg03 and spg04 are wiped in
 * one after another through 09.msk, then spg10..spg19 cycle (wipe after wipe,
 * no other wait) until a click, right click or skip.
 */
static void util_spg_show(struct param_list *params)
{
	static const char *const intro[] = {
		"spg01.gcc", "spg01_1.gcc", "spg01_2.gcc", "spg02.gcc", "spg03.gcc", "spg04.gcc"
	};
	for (unsigned i = 0; i < ARRAY_SIZE(intro); i++) {
		load_cg_surface(intro[i], 1);
		mask_wipe(9, false);
	}
	vm_peek();
	for (unsigned i = 0; !input_down(INPUT_ACTIVATE) && !input_down(INPUT_CANCEL)
			&& !input_down(INPUT_CTRL); i = (i + 1) % 10) {
		char name[16];
		snprintf(name, sizeof(name), "spg%02u.gcc", 10 + i);
		load_cg_surface(name, 1);
		if (mask_wipe(9, true))
			break;
		vm_peek();
	}
}

static void util_ignore(struct param_list *params)
{
}

static void util_wait_ms(struct param_list *params)
{
	unsigned ms = param(params, 1, 0);
	present();
	vm_timer_t timer = vm_timer_create();
	vm_timer_t target = timer + ms;
	while (timer < target && !input_down(INPUT_CTRL)) {
		kz_peek();
		vm_timer_tick(&timer, min(target - timer, 16));
	}
}

static void util_random(struct param_list *params)
{
	set_result(1 + (rand() & 1));
}

/*
 * Util 37: title menu (AI.exe 0x44b3a0 / 0x447430 / 0x447620 / 0x447750).
 * Logo and buttons come from title_pt.gcc (surface 7); the clean background is
 * in surface 2. Button k is at (116, 244 + 36 k), 408x36, three states stacked
 * (normal, hover, pressed). Result -> var32[18]: 1 new game, 2 continue,
 * 3 CG, 4 scene, 5 music, 6 ending.
 */
#define TITLE_X       116
#define TITLE_Y       244
#define TITLE_BTN_W   408
#define TITLE_BTN_H   36
#define TITLE_LOGO_X  28
#define TITLE_LOGO_Y  108
#define TITLE_LOGO_W  584
#define TITLE_LOGO_H  120

struct title_item { unsigned src_y; unsigned result; };

// AI5_OPEN_ALL=1 (launcher setting): every gallery entry is open
static bool open_all(void)
{
	// unset = open (like the other games); the launcher sets 0 / 1
	const char *v = getenv("AI5_OPEN_ALL");
	return !v || *v != '0';
}

static bool flag_on(unsigned i)
{
	return open_all() || mem_get_var4_packed(i) == 1;
}

/*
 * The gallery scripts test the var4 flags themselves (which CG / scene / ending
 * / tune is open), so with AI5_OPEN_ALL they are set while a gallery runs and
 * put back when the title menu comes again (and before anything is saved).
 */
static const struct { uint16_t first, count; } oa_ranges[] = {
	{ 130, 19 }, { 152, 1 }, { 200, 123 }, { 401, 40 }, { 1510, 14 },
};
static uint8_t oa_backup[19 + 1 + 123 + 40 + 14];
static bool oa_applied;
static bool oa_gallery; // a gallery was picked on the title menu

static void open_all_apply(void)
{
	if (oa_applied)
		return;
	unsigned n = 0;
	for (unsigned r = 0; r < ARRAY_SIZE(oa_ranges); r++) {
		for (unsigned i = 0; i < oa_ranges[r].count; i++) {
			oa_backup[n++] = mem_get_var4_packed(oa_ranges[r].first + i);
			mem_set_var4_packed(oa_ranges[r].first + i, 1);
		}
	}
	oa_applied = true;
}

static void open_all_restore(void)
{
	if (!oa_applied)
		return;
	unsigned n = 0;
	for (unsigned r = 0; r < ARRAY_SIZE(oa_ranges); r++) {
		for (unsigned i = 0; i < oa_ranges[r].count; i++)
			mem_set_var4_packed(oa_ranges[r].first + i, oa_backup[n++]);
	}
	oa_applied = false;
}

static bool any_flag(unsigned first, unsigned count)
{
	if (open_all())
		return true;
	for (unsigned i = 0; i < count; i++) {
		if (mem_get_var4_packed(first + i) == 1)
			return true;
	}
	return false;
}

static void title_draw_item(unsigned k, const struct title_item *it, unsigned state, unsigned gain)
{
	int y = TITLE_Y + TITLE_BTN_H * k;
	// restore the clean background, then draw the button
	kz_copy(TITLE_X, y, TITLE_BTN_W, TITLE_BTN_H, 2, TITLE_X, y, SURF_SCREEN, false);
	kz_copy_ex(0, it->src_y + TITLE_BTN_H * state, TITLE_BTN_W, TITLE_BTN_H, SURF_TITLE,
			TITLE_X, y, SURF_SCREEN, true, gain);
	present();
}

static int title_hit(unsigned nr, int mx, int my)
{
	if (mx < TITLE_X || mx >= TITLE_X + TITLE_BTN_W || my < TITLE_Y)
		return -1;
	unsigned k = (my - TITLE_Y) / TITLE_BTN_H;
	return k < nr ? (int)k : -1;
}

static void slot_screen(bool save_mode);

static void util_title_menu(struct param_list *params)
{
	static bool dbg_done;
	const char *dbg = getenv("KZ_DBG_SCREEN");
	if (dbg && !dbg_done) {
		dbg_done = true;
		slot_screen(dbg[0] == 's');
		if (kz_unwinding)
			return;
	}
	open_all_restore();
	oa_gallery = false;
	struct title_item items[6];
	unsigned nr = 0;
	items[nr++] = (struct title_item) { 0,     1 };   // new game
	if (mem_get_var4_packed(1001) == 1)
		items[nr++] = (struct title_item) { 108, 2 }; // continue
	items[nr++] = (struct title_item) { 432,   5 };   // music
	if (any_flag(200, 120))
		items[nr++] = (struct title_item) { 216, 3 }; // CG
	if (any_flag(400, 40))
		items[nr++] = (struct title_item) { 324, 4 }; // scene
	if (flag_on(152))
		items[nr++] = (struct title_item) { 540, 6 }; // ending

	present();
	// logo (the red one) and buttons fade in over the background
	for (unsigned g = 32; g <= 255; g += 32) {
		kz_copy(TITLE_LOGO_X, TITLE_LOGO_Y, TITLE_LOGO_W, TITLE_LOGO_H, 2,
				TITLE_LOGO_X, TITLE_LOGO_Y, SURF_SCREEN, false);
		kz_copy_ex(0, 768, TITLE_LOGO_W, TITLE_LOGO_H, SURF_TITLE,
				TITLE_LOGO_X, TITLE_LOGO_Y, SURF_SCREEN, true, g);
		for (unsigned k = 0; k < nr; k++)
			title_draw_item(k, &items[k], 0, g);
		present();
		vm_peek();
		vm_delay(30);
	}
	for (unsigned k = 0; k < nr; k++)
		title_draw_item(k, &items[k], 0, 255);

	int hover = -1;
	while (true) {
		vm_peek();
		vm_delay(16);
		unsigned cx, cy;
		cursor_get_pos(&cx, &cy);
		int h = title_hit(nr, cx, cy);
		if (h != hover) {
			if (hover >= 0)
				title_draw_item(hover, &items[hover], 0, 255);
			if (h >= 0)
				title_draw_item(h, &items[h], 1, 255);
			hover = h;
		}
		if (hover >= 0 && input_down(INPUT_ACTIVATE)) {
			title_draw_item(hover, &items[hover], 2, 255);
			input_wait_until_up(INPUT_ACTIVATE);
			title_draw_item(hover, &items[hover], 0, 255);
			freeze();
			if (items[hover].result >= 3)
				NOTICE("title menu %u, AI5_OPEN_ALL=%s", items[hover].result,
						getenv("AI5_OPEN_ALL") ? getenv("AI5_OPEN_ALL") : "(unset)");
			if (open_all() && items[hover].result >= 3) {
				oa_gallery = true;
				open_all_apply();
			}
			set_result(items[hover].result);
			return;
		}
	}
}


// ---- galleries (Util 41 music, 42 endings, 43 scenes, 44 CG) ----
/*
 * AI.exe menu classes (base loop 0x40f3d0: +0x14 every frame (hover), +0x18
 * press, +0x1c release, +0x20 right click). Each draws its parts from a sheet
 * the script (or the page) loaded, onto surface 0. Hit regions are inclusive
 * rectangles. Keyboard cursor moves (+0x24..+0x30) are not done.
 */
struct gallery {
	int (*hit)(int x, int y);
	void (*hover_off)(int h);
	void (*hover_on)(int h);
	void (*press)(int h);
	int (*release)(int h); // 0 stay, 1 leave, 2 stay and forget the hover
	void (*cancel)(void);
};

static void gallery_run(const struct gallery *g)
{
	// (a save in a replayed scene puts the real flags back)
	if (open_all() && oa_gallery)
		open_all_apply();
	int hover = -1;
	present();
	while (true) {
		kz_peek();
		vm_delay(16);
		unsigned cx, cy;
		cursor_get_pos(&cx, &cy);
		int h = g->hit(cx, cy);
		if (h != hover) {
			if (hover >= 0)
				g->hover_off(hover);
			hover = h;
			if (h >= 0)
				g->hover_on(h);
			present();
		}
		if (input_down(INPUT_ACTIVATE)) {
			hover = h;
			if (h >= 0) {
				g->press(h);
				present();
			}
			input_wait_until_up(INPUT_ACTIVATE);
			int r = h >= 0 ? g->release(h) : 0;
			present();
			if (r == 1)
				return;
			if (r == 2)
				hover = -1;
			continue;
		}
		if (input_down(INPUT_CANCEL)) {
			input_wait_until_up(INPUT_CANCEL);
			g->cancel();
			present();
			vm_delay(16);
			return;
		}
	}
}

struct grect { int x, y, w, h; };

static int grect_hit(const struct grect *r, int n, int x, int y)
{
	for (int i = 0; i < n; i++) {
		if (x >= r[i].x && x <= r[i].x + r[i].w && y >= r[i].y && y <= r[i].y + r[i].h)
			return i;
	}
	return -1;
}

static void gpart(unsigned sheet, int sx, int sy, int w, int h, int dx, int dy, bool masked)
{
	kz_copy(sx, sy, w, h, sheet, dx, dy, SURF_SCREEN, masked);
}

// fade the page prepared in surface 1 in (or just show it)
static void gallery_show_page(bool fade)
{
	kz_copy(0, 0, SCREEN_W, SCREEN_H, 1, 0, 0, SURF_SCREEN, false);
	if (fade && !ini_int("SYSTEM", "bViewSkip", 0))
		transition(0, 0, SCREEN_W, SCREEN_H, -1, 300);
	else
		present();
}

// -- Util 41: music (0x448710, sheet soundk_pt.gcc in surface 7) --
#define MUS_N 14
#define MUS_STOP 14
#define MUS_BACK 15
static const struct grect mus_rect[16] = {
	{ 64, 36, 244, 40 }, { 332, 36, 244, 40 }, { 64, 88, 244, 40 }, { 332, 88, 244, 40 },
	{ 64, 140, 244, 40 }, { 332, 140, 244, 40 }, { 64, 192, 244, 40 }, { 332, 192, 244, 40 },
	{ 64, 244, 244, 40 }, { 332, 244, 244, 40 }, { 64, 296, 244, 40 }, { 332, 296, 244, 40 },
	{ 64, 348, 244, 40 }, { 332, 348, 244, 40 }, { 62, 418, 128, 28 }, { 450, 418, 128, 28 },
};
static const char *const mus_file[MUS_N] = {
	"yokan.wav", "yokan2.wav", "yokan3.wav", "hallf.wav", "h1.wav", "h2.wav", "inbi1.wav",
	"kyofu.wav", "niwa2.wav", "misako.wav", "last.wav", "dead.wav", "gemend.wav", "or.wav",
};
static int mus_playing = -1;

static int mus_hit(int x, int y) { return grect_hit(mus_rect, 16, x, y); }

// state 0 normal, 1 hover, 2 pressed / playing, 3 off
static void mus_draw(int k, int state)
{
	const struct grect *r = &mus_rect[k];
	if (k < MUS_N)
		gpart(7, 244 * (k % 2), 160 * (k / 2) + 40 * state, 244, 40, r->x, r->y, true);
	else
		gpart(7, 128 * state, k == MUS_STOP ? 0x460 : 0x47c, 128, 28, r->x, r->y, true);
}

static bool mus_active(int k)
{
	if (k == MUS_STOP)
		return mus_playing >= 0;
	if (k == MUS_BACK)
		return true;
	return flag_on(1510 + k) && k != mus_playing;
}

static void mus_hover_off(int k) { if (mus_active(k)) mus_draw(k, 0); }
static void mus_hover_on(int k) { if (mus_active(k)) mus_draw(k, 1); }
static void mus_press(int k) { if (mus_active(k)) mus_draw(k, 2); }

static int mus_release(int k)
{
	if (k == MUS_BACK) {
		mus_draw(k, 0);
		return 1;
	}
	if (k == MUS_STOP) {
		if (mus_playing < 0)
			return 0;
		mus_draw(MUS_STOP, 3);
		mus_draw(mus_playing, 0);
		mus_playing = -1;
		audio_stop(AUDIO_CH_BGM);
		return 0;
	}
	if (!flag_on(1510 + k))
		return 0;
	if (mus_playing >= 0 && mus_playing != k)
		mus_draw(mus_playing, 0);
	mus_draw(MUS_STOP, 0);
	mus_draw(k, 2);
	mus_playing = k;
	play_bgm_named(mus_file[k]);
	return 0;
}

static void mus_cancel(void)
{
	mus_draw(MUS_BACK, 2);
}

static void util_music(struct param_list *params)
{
	mus_playing = -1;
	static const struct gallery g = { mus_hit, mus_hover_off, mus_hover_on, mus_press,
		mus_release, mus_cancel };
	gallery_run(&g);
}

// -- Util 42: endings (0x449170, sheet edk_pt.gcc in surface 8) --
#define END_N 19
#define END_BACK 19
static const struct grect end_hit_rect[20] = {
	{ 80, 24, 112, 92 }, { 200, 24, 112, 92 }, { 320, 24, 112, 92 }, { 440, 24, 112, 92 },
	{ 24, 116, 112, 92 }, { 144, 116, 112, 92 }, { 264, 116, 112, 92 }, { 384, 116, 112, 92 },
	{ 504, 116, 112, 92 }, { 24, 208, 112, 92 }, { 144, 208, 112, 92 }, { 264, 208, 112, 92 },
	{ 384, 208, 112, 92 }, { 504, 208, 112, 92 }, { 24, 300, 112, 92 }, { 144, 300, 112, 92 },
	{ 264, 300, 112, 92 }, { 384, 300, 112, 92 }, { 504, 300, 112, 92 }, { 256, 416, 128, 32 },
};

static int end_hit(int x, int y) { return grect_hit(end_hit_rect, 20, x, y); }

// the label under the picture: state 0 normal, 1 hover, 2 pressed
static void end_draw(int k, int state)
{
	if (k == END_BACK) {
		gpart(8, 128 * state, 0, 128, 32, 256, 416, true);
		return;
	}
	int dx, dy, sx, sy;
	if (k < 4) {
		dx = 88 + 120 * k; dy = 92; sx = 96 * k; sy = 32;
	} else {
		int i = k - 4;
		dx = 32 + 120 * (i % 5); dy = 184 + 92 * (i / 5); sx = 96 * (i % 5); sy = 128 + 96 * (i / 5);
	}
	gpart(8, sx, sy + 24 * state, 96, 24, dx, dy, true);
}

static bool end_active(int k) { return k == END_BACK || flag_on(130 + k); }
static void end_hover_off(int k) { if (end_active(k)) end_draw(k, 0); }
static void end_hover_on(int k) { if (end_active(k)) end_draw(k, 1); }
static void end_press(int k) { if (end_active(k)) end_draw(k, 2); }

static int end_release(int k)
{
	if (!end_active(k))
		return 0;
	end_draw(k, 0);
	mem_set_var32(18, k == END_BACK ? 0 : k + 1);
	return 1;
}

static void end_cancel(void)
{
	end_draw(END_BACK, 2);
	mem_set_var32(18, 0);
}

static void util_endings(struct param_list *params)
{
	static const struct gallery g = { end_hit, end_hover_off, end_hover_on, end_press,
		end_release, end_cancel };
	gallery_run(&g);
}

// -- Util 43: scenes (0x44af40, sheet sc_ptNN.gcc in surface 8, sc_ani.ax) --
#define SC_N 5
#define SC_PREV 0x14
#define SC_NEXT 0x15
#define SC_BACK 0x16
static const int sc_src[SC_N][2] = { { 896, 0 }, { 336, 384 }, { 896, 384 }, { 336, 768 }, { 896, 768 } };
static const int sc_src_pressed[SC_N][2] = { { 1008, 0 }, { 448, 384 }, { 1008, 384 }, { 448, 768 }, { 1008, 768 } };
static int sc_page;
static unsigned sc_btn_sheet = 8;

static int sc_hit(int x, int y)
{
	static const struct grect r[8] = {
		{ 24, 24, 112, 384 }, { 144, 24, 112, 384 }, { 264, 24, 112, 384 }, { 384, 24, 112, 384 },
		{ 504, 24, 112, 384 }, { 64, 432, 80, 24 }, { 228, 432, 80, 24 }, { 452, 432, 124, 24 },
	};
	int i = grect_hit(r, 8, x, y);
	return i < SC_N ? i : SC_PREV + (i - SC_N);
}

static bool sc_open(int k) { return flag_on(401 + sc_page * 5 + k); }

// buttons: state 0 normal, 1 hover, 2 pressed, 3 off (Korean text from cg_pt.gcc)
static void sc_button(int b, int state)
{
	static const int x[3] = { 0x40, 0xe4, 0x1c4 }, sx[3] = { 0, 0x50, 0xa0 }, w[3] = { 0x50, 0x50, 0x7c };
	int i = b - SC_PREV;
	gpart(sc_btn_sheet, sx[i], 0x18 * state, w[i], 0x18, x[i], 0x1b0, false);
}

static bool sc_btn_active(int b)
{
	return (b == SC_PREV && sc_page > 0) || (b == SC_NEXT && sc_page < 7) || b == SC_BACK;
}

static void sc_anim_stop(int k)
{
	// AI.exe: stream (0, k) stops at its next wait, then the picture is redrawn
	if (k >= AX_STREAMS || ax[k].state == 0xff)
		return;
	ax[k].state = 1;
	unsigned guard = 0;
	while (ax[k].state != 0xff && guard++ < 2000) {
		ax_update(false);
		vm_peek();
		vm_delay(4);
	}
	ax[k].state = 0xff;
}

static void sc_draw_page(bool fade)
{
	char name[24];
	snprintf(name, sizeof(name), "sc_pt%02d.gcc", sc_page + 1);
	load_cg_surface(name, 8);
	kz_copy(0, 0, SCREEN_W, SCREEN_H, 2, 0, 0, 1, false);
	for (int k = 0; k < SC_N; k++) {
		int sx = 0x1c0, sy = 0;
		if (sc_open(k)) {
			sx = sc_src[k][0];
			sy = sc_src[k][1];
		}
		kz_copy(sx, sy, 0x70, 0x180, 8, 24 + 120 * k, 24, 1, false);
	}
	kz_copy(sc_page * 16, 0x60, 16, 24, sc_btn_sheet, 0xa4, 0x1b0, 1, false);
	// the original only draws the off buttons; the background's own buttons
	// are the Korean ones, so in Korean mode all three are drawn
	for (int b = SC_PREV; b <= SC_BACK; b++) {
		if (!sc_btn_active(b))
			kz_copy(b == SC_PREV ? 0 : 0x50, 0x48, 0x50, 0x18, sc_btn_sheet,
					b == SC_PREV ? 0x40 : 0xe4, 0x1b0, 1, false);
		else if (sc_btn_sheet == SURF_ALT_PT)
			kz_copy(b == SC_PREV ? 0 : b == SC_NEXT ? 0x50 : 0xa0, 0,
					b == SC_BACK ? 0x7c : 0x50, 0x18, sc_btn_sheet,
					b == SC_PREV ? 0x40 : b == SC_NEXT ? 0xe4 : 0x1c4, 0x1b0, 1, false);
	}
	gallery_show_page(fade);
}

static void sc_hover_off(int h)
{
	if (h >= SC_PREV) {
		if (sc_btn_active(h))
			sc_button(h, 0);
	} else if (sc_open(h)) {
		sc_anim_stop(h);
		gpart(8, sc_src[h][0], sc_src[h][1], 0x70, 0x180, 24 + 120 * h, 24, false);
	}
}

static void sc_hover_on(int h)
{
	if (h >= SC_PREV) {
		if (sc_btn_active(h))
			sc_button(h, 1);
	} else if (sc_open(h)) {
		ax_start(0, h, 0);
	}
}

static void sc_press(int h)
{
	if (h >= SC_PREV) {
		if (sc_btn_active(h))
			sc_button(h, 2);
	} else if (sc_open(h)) {
		sc_anim_stop(h);
		gpart(8, sc_src_pressed[h][0], sc_src_pressed[h][1], 0x70, 0x180, 24 + 120 * h, 24, true);
	}
}

static int sc_release(int h)
{
	if (h == SC_PREV || h == SC_NEXT) {
		if (!sc_btn_active(h))
			return 0;
		sc_button(h, 0);
		sc_page += h == SC_PREV ? -1 : 1;
		sc_draw_page(false);
		return 2;
	}
	if (h == SC_BACK) {
		sc_button(h, 1);
		mem_set_var32(18, 0);
		mem_set_var32(20, 8);
		return 1;
	}
	if (!sc_open(h))
		return 0;
	sc_anim_stop(h);
	gpart(8, sc_src[h][0], sc_src[h][1], 0x70, 0x180, 24 + 120 * h, 24, true);
	mem_set_var32(18, h + 1);
	mem_set_var32(20, sc_page);
	return 1;
}

static void sc_cancel(void)
{
	sc_button(SC_BACK, 2);
	mem_set_var32(18, 0);
	mem_set_var32(20, 8);
}

static void util_scenes(struct param_list *params)
{
	sc_page = mem_get_var32(20);
	if (sc_page < 0 || sc_page > 7)
		sc_page = 0;
	sc_btn_sheet = 8;
	if (text_encoding_is_cp949()) {
		// sc_pt*.gcc kept the Japanese buttons; cg_pt.gcc has the same layout in Korean
		load_cg_surface("cg_pt.gcc", SURF_ALT_PT);
		sc_btn_sheet = SURF_ALT_PT;
	}
	sc_draw_page(true);
	static const struct gallery g = { sc_hit, sc_hover_off, sc_hover_on, sc_press,
		sc_release, sc_cancel };
	gallery_run(&g);
	for (unsigned k = 0; k < AX_STREAMS; k++)
		ax[k].state = 0xff;
}

// -- Util 44: CG (0x449ea0; thumbnails cg_tmNN.gcc in surface 3, parts cg_pt.gcc in 8) --
#define CG_PREV 0x14
#define CG_NEXT 0x15
#define CG_ALL  0x16
#define CG_BACK 0x17
static const uint16_t cg_flag[8 * 16] = {
	200, 201, 202, 203, 204, 205, 206, 321, 207, 208, 209, 210, 211, 212, 213, 214,
	215, 216, 217, 218, 219, 220, 221, 322, 222, 223, 224, 225, 226, 227, 228, 229,
	230, 231, 232, 233, 234, 235, 236, 237, 238, 239, 240, 241, 242, 243, 244, 245,
	246, 247, 248, 249, 250, 251, 252, 253, 254, 255, 256, 257, 258, 259, 260, 261,
	262, 263, 264, 265, 266, 267, 268, 269, 270, 271, 272, 273, 274, 275, 276, 277,
	278, 279, 280, 281, 282, 283, 284, 285, 286, 287, 288, 289, 290, 291, 292, 293,
	294, 295, 296, 297, 298, 299, 300, 301, 302, 303, 304, 305, 306, 307, 308, 309,
	310, 311, 312, 313, 314, 315, 316, 317, 318, 319, 320, 0, 0, 0, 0, 0,
};
static int cg_page;

static int cg_count(void) { return cg_page == 7 ? 11 : 16; }
static bool cg_open(int k) { return k < cg_count() && flag_on(cg_flag[cg_page * 16 + k]); }
static int cg_x(int k) { return 0x42 + 0x84 * (k % 4); }
static int cg_y(int k) { return 0x18 + 100 * (k / 4); }

static int cg_hit(int x, int y)
{
	for (int k = 0; k < cg_count(); k++) {
		if (x >= cg_x(k) && x <= cg_x(k) + 0x70 && y >= cg_y(k) && y <= cg_y(k) + 0x54)
			return k;
	}
	static const struct grect r[4] = {
		{ 64, 432, 80, 24 }, { 228, 432, 80, 24 }, { 328, 432, 100, 24 }, { 452, 432, 124, 24 },
	};
	int i = grect_hit(r, 4, x, y);
	return i < 0 ? -1 : CG_PREV + i;
}

static void cg_button(int b, int state)
{
	static const int x[4] = { 0x40, 0xe4, 0x148, 0x1c4 }, sx[4] = { 0, 0x50, 0x11c, 0xa0 },
		w[4] = { 0x50, 0x50, 100, 0x7c };
	int i = b - CG_PREV;
	gpart(8, sx[i], 0x18 * state, w[i], 0x18, x[i], 0x1b0, false);
}

static bool cg_btn_active(int b)
{
	return (b == CG_PREV && cg_page > 0) || (b == CG_NEXT && cg_page < 7) || b >= CG_ALL;
}

static void cg_thumb(int k)
{
	gpart(3, 0x70 * (k % 4), 0x54 * (k / 4), 0x70, 0x54, cg_x(k), cg_y(k), false);
}

static void cg_draw_page(bool fade)
{
	char name[24];
	snprintf(name, sizeof(name), "cg_tm%02d.gcc", cg_page + 1);
	load_cg_surface(name, 3);
	load_cg_surface(cg_page == 7 ? "cg_bg2.gcc" : "cg_bg1.gcc", 1);
	for (int k = 0; k < cg_count(); k++) {
		if (cg_open(k))
			kz_copy(0x70 * (k % 4), 0x54 * (k / 4), 0x70, 0x54, 3, cg_x(k), cg_y(k), 1, false);
	}
	kz_copy(cg_page * 16, 0x60, 16, 24, 8, 0xa4, 0x1b0, 1, false);
	if (cg_page != 0)
		kz_copy(0, 0, 0x50, 0x18, 8, 0x40, 0x1b0, 1, false);
	gallery_show_page(fade);
}

static void cg_hover_off(int h)
{
	if (h >= CG_PREV) {
		if (cg_btn_active(h))
			cg_button(h, 0);
	} else if (cg_open(h)) {
		cg_thumb(h);
	}
}

static void cg_hover_on(int h)
{
	if (h >= CG_PREV) {
		if (cg_btn_active(h))
			cg_button(h, 1);
	} else if (cg_open(h)) {
		gpart(8, 0, 0x78, 0x70, 0x54, cg_x(h), cg_y(h), true);
	}
}

static void cg_press(int h)
{
	if (h >= CG_PREV) {
		if (cg_btn_active(h))
			cg_button(h, 2);
	} else if (cg_open(h)) {
		gpart(8, 0x70, 0x78, 0x70, 0x54, cg_x(h), cg_y(h), true);
	}
}

static int cg_release(int h)
{
	switch (h) {
	case CG_PREV:
	case CG_NEXT:
		if (!cg_btn_active(h))
			return 0;
		cg_button(h, 0);
		cg_page += h == CG_PREV ? -1 : 1;
		cg_draw_page(false);
		return 2;
	case CG_ALL:
		cg_button(h, 1);
		mem_set_var32(18, 1);
		mem_set_var32(9, 1);
		return 1;
	case CG_BACK:
		cg_button(h, 1);
		mem_set_var32(18, 0);
		return 1;
	}
	if (!cg_open(h))
		return 0;
	gpart(8, 0, 0x78, 0x70, 0x54, cg_x(h), cg_y(h), true);
	mem_set_var32(18, cg_page * 16 + 1 + h);
	mem_set_var32(20, cg_page);
	return 1;
}

static void cg_cancel(void)
{
	cg_button(CG_BACK, 2);
	mem_set_var32(18, 0);
}

static void util_cg(struct param_list *params)
{
	cg_page = mem_get_var32(20);
	if (cg_page < 0 || cg_page > 7)
		cg_page = 0;
	cg_draw_page(true);
	static const struct gallery g = { cg_hit, cg_hover_off, cg_hover_on, cg_press,
		cg_release, cg_cancel };
	gallery_run(&g);
}

/*
 * Util 46 (AI.exe 0x43e6a0 case 0x2e): wait for a click; a right click clears
 * var32[9] (stops the CG slide show).
 */
static void util_view_wait(struct param_list *params)
{
	present();
	while (true) {
		kz_peek();
		vm_delay(16);
		if (input_down(INPUT_ACTIVATE)) {
			input_wait_until_up(INPUT_ACTIVATE);
			return;
		}
		if (input_down(INPUT_CANCEL)) {
			input_wait_until_up(INPUT_CANCEL);
			mem_set_var32(9, 0);
			return;
		}
		if (input_down(INPUT_CTRL))
			return;
	}
}

// a load leaves the code pointer on a stub; once a real script runs again we are done
static void kz_update(void)
{
	if (kz_unwinding && vm.ip.code == memory.file_data)
		kz_unwinding = false;
}

static void kz_init(void)
{
	// test switch KZ_DBG_SET32 also applies at startup (for scripts started directly)
	const char *e32 = getenv("KZ_DBG_SET32");
	for (const char *p = e32; p && *p; p = strchr(p, ',') ? strchr(p, ',') + 1 : NULL) {
		unsigned i, v;
		if (sscanf(p, "%u:%u", &i, &v) == 2 && i < NR_VAR32)
			mem_set_var32(i, v);
	}
	alpha_init();
	sound_init();
	load_cg_surface("selparts.gcc", SURF_SELPARTS);
	// STARTUP.MES does this too; scripts started directly (tests) skip it
	load_cg_surface("menu.gcc", SURF_MENU);
	load_cg_surface("sl_pt.gcc", SURF_SLPT);
	load_cg_surface("setting.gcc", SURF_SETTING);
	load_cg_surface("backlog.gcc", SURF_BKLOG);
	gfx_set_screen_surface(SURF_FRONT);
	text_fg = 0xffffff;
	text_bg = 0;
	sv_set(SV_AREA_X1, 32);
	sv_set(SV_AREA_Y1, 414);
	sv_set(SV_AREA_X2, 624);
	sv_set(SV_AREA_Y2, 480);
	sv_set(SV_TEXT_X, 48);
	sv_set(SV_TEXT_Y, 414);
}

struct game game_kawarazaki = {
	.id = GAME_KAWARAZAKIKE,
	.handle_event = kz_handle_event,
	.view = { SCREEN_W, SCREEN_H },
	.surface_sizes = {
		[0] = { 960, 960 },
		[1] = { 960, 960 },
		[2] = { 960, 480 },
		[3] = { 960, 960 },
		[4] = { 640, 600 },
		[5] = { 640, 960 },
		[6] = { 640, 208 },
		[7] = { 1024, 1280 },
		[8] = { 1280, 1280 },
		[9] = { 656, 480 },
		[10] = { 592, 1096 },
		[11] = { 840, 392 },
		[12] = { 172, 480 },
		[SURF_BACKUP] = { 640, 480 },
		[SURF_WORK] = { 640, 480 },
		[SURF_SELPARTS] = { 320, 68 },
		[SURF_FRONT] = { 640, 480 },
		[SURF_NEW] = { 640, 480 },
		[SURF_SAVE] = { 640, 480 },
		[SURF_ALT_PT] = { 480, 204 },
	},
	.bpp = 24,
	.var4_size = VAR4_SIZE,
	.mem16_size = MEM16_SIZE,
	.mem_init = kz_mem_init,
	.init = kz_init,
	.update = kz_update,
	.unprefixed_zen = unprefixed_text,
	.unprefixed_han = unprefixed_text,
	.vm = {
		.exec = vm_exec_aiw,
		.eval = vm_eval_aiw,
		.read_params = kz_read_params,
		.end_code = 0xff,
	},
	.expr_op = {
		[0xe0] = vm_expr_plus,
		[0xe1] = vm_expr_minus_unsigned,
		[0xe2] = vm_expr_mul,
		[0xe3] = vm_expr_div,
		[0xe4] = vm_expr_mod,
		[0xe5] = vm_expr_rand_with_imm_range,
		[0xe6] = vm_expr_and,
		[0xe7] = vm_expr_or,
		[0xe8] = vm_expr_bitand,
		[0xe9] = vm_expr_bitior,
		[0xea] = vm_expr_bitxor,
		[0xeb] = vm_expr_lt,
		[0xec] = vm_expr_gt,
		[0xed] = vm_expr_lte,
		[0xee] = vm_expr_gte,
		[0xef] = vm_expr_eq,
		[0xf0] = vm_expr_neq,
		[0xf1] = vm_expr_imm16,
		[0xf2] = vm_expr_imm32,
		[0xf3] = vm_expr_cflag_packed,
		[0xf4] = vm_expr_eflag_packed,
		[0xf6] = vm_expr_var16_const16,
		[0xf7] = vm_expr_var16_expr,
		[0xf8] = expr_sysvar_const,
		[0xf9] = expr_sysvar_expr,
	},
	.stmt_op = {
		[0x00] = stmt_txt,
		[0x01] = stmt_jmp,
		[0x02] = stmt_util,
		[0x03] = stmt_mesjmp,
		[0x04] = stmt_mescall,
		[0x05] = stmt_set_flags_const,
		[0x06] = stmt_set_flags_expr,
		[0x07] = stmt_set_var32,
		[0x0a] = stmt_set_var16_const,
		[0x0b] = stmt_set_var16_expr,
		[0x0c] = stmt_set_sysvar_const,
		[0x0d] = stmt_set_sysvar_expr,
		[0x0e] = stmt_load,
		[0x0f] = stmt_save,
		[0x10] = stmt_jz,
		[0x11] = stmt_defproc,
		[0x12] = stmt_call,
		[0x13] = vm_stmt_defmenu_aiw,
		[0x14] = stmt_menuexec,
		[0x16] = stmt_set_text_color,
		[0x20] = stmt_wait,
		[0x21] = stmt_text_clear,
		[0x22] = stmt_commit_message,
		[0x23] = stmt_load_image,
		[0x24] = stmt_surface_copy,
		[0x25] = stmt_surface_copy_masked,
		[0x27] = stmt_surface_fill,
		[0x2e] = stmt_anim,
		[0x2f] = stmt_load_bgm,
		[0x30] = stmt_load_effect,
		[0x31] = stmt_voice,
		[0x32] = stmt_audio,
		[0x35] = stmt_save_point,
		[0x37] = stmt_skip_dword,
		[0xfe] = stmt_nop,
	},
	.flags = {
		[FLAG_WAIT_KEYUP] = FLAG_ALWAYS_ON,
	},
	.util = {
		[1] = util_msgwin_show,
		[2] = util_msgwin_hide,
		[3] = util_fade,
		[5] = util_rect_fade,
		[8] = util_stripe,
		[35] = util_mask_wipe,
		[24] = util_records,
		[34] = util_wave,
		[36] = util_ignore,
		[37] = util_title_menu,
		[38] = util_load_screen,
		[40] = util_spg_show,
		[41] = util_music,
		[42] = util_endings,
		[43] = util_scenes,
		[44] = util_cg,
		[45] = util_random,
		[46] = util_view_wait,
		[47] = util_ignore,
		[48] = util_wait_ms,
		[49] = util_ignore,
	},
};
