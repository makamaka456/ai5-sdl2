/* Copyright (C) 2026 ai5-sdl2 contributors
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include <SDL.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "nulib.h"
#include "ai5/cg.h"

#include "asset.h"
#include "cursor.h"
#include "game.h"
#include "gfx_private.h"
#include "input.h"
#include "memory.h"
#include "replay.h"
#include "vm.h"

#define PICK_OVERLAY 1
#define BUTTON_OVERLAY 2

/* ---- scene picker ------------------------------------------------------ */

#define COLS 4
#define ROWS 3
#define PER_PAGE (COLS * ROWS)
#define THUMB_W 140
#define THUMB_H 88
#define CELL_W 152
#define CELL_H 108
#define GRID_X 16
#define GRID_Y 34
#define FOOT_Y 364
#define FOOT_H 28
#define MAX_ITEMS 64

// hot spots besides the thumbnails
enum { HOT_NONE = -1, HOT_PREV = 1000, HOT_NEXT, HOT_BACK };

struct picker {
	const char *title;
	const char *cg[MAX_ITEMS];
	const char *label[MAX_ITEMS]; // NULL = "Scene n"
	int item[MAX_ITEMS];
	int nr;
	int page, pages;
	SDL_Surface *thumb[PER_PAGE];
	const char *cg_ext;
	int mask;    // >= 0: pictures are portraits with this transparent color
};

static const SDL_Color white = { 248, 248, 248, 255 };
static const SDL_Color dim = { 170, 176, 190, 255 };

static void fill(SDL_Surface *s, int x, int y, int w, int h, int r, int g, int b)
{
	SDL_Rect rc = { x, y, w, h };
	SDL_FillRect(s, &rc, SDL_MapRGBA(s->format, r, g, b, 255));
}

static void text_center(SDL_Surface *s, int x, int y, int w, const char *t, SDL_Color c)
{
	ui_draw_text(s, x + (w - ui_measure_text(t)) / 2, y, t, c);
}

static SDL_Surface *load_thumb(const char *name, const char *ext, int mask)
{
	char file[32];
	snprintf(file, sizeof(file), "%s%s", name, ext);
	struct cg *cg = asset_cg_load(file);
	if (!cg)
		return NULL;
	SDL_Surface *out = NULL;
	SDL_Surface *src = SDL_CreateRGBSurfaceWithFormat(0, cg->metrics.w, cg->metrics.h,
			32, SDL_PIXELFORMAT_RGBA32);
	SDL_Rect src_r = { 0, 0, cg->metrics.w, cg->metrics.h };
	if (src) {
		for (unsigned y = 0; y < cg->metrics.h; y++) {
			uint8_t *d = (uint8_t *)src->pixels + y * src->pitch;
			const uint8_t *p = cg->pixels + y * cg->metrics.w * (cg->palette ? 1 : 4);
			for (unsigned x = 0; x < cg->metrics.w; x++, d += 4) {
				if (cg->palette && p[x] == mask) {
					d[0] = 52; d[1] = 60; d[2] = 86;
				} else if (cg->palette) {
					const uint8_t *c = cg->palette + p[x] * 4;
					d[0] = c[2]; d[1] = c[1]; d[2] = c[0];
				} else {
					memcpy(d, p + x * 4, 3);
				}
				d[3] = 255;
			}
		}
		out = SDL_CreateRGBSurfaceWithFormat(0, THUMB_W, THUMB_H, 32, SDL_PIXELFORMAT_RGBA32);
		if (out) {
			fill(out, 0, 0, THUMB_W, THUMB_H, 0, 0, 0);
			if (mask >= 0) {
				// portrait: only the upper part
				fill(out, 0, 0, THUMB_W, THUMB_H, 52, 60, 86);
				if (src->w * THUMB_H < src->h * THUMB_W)
					src_r.h = src->w * THUMB_H / THUMB_W;
			}
			// keep the aspect ratio
			int w = THUMB_W, h = src_r.h * THUMB_W / src_r.w;
			if (h > THUMB_H) {
				h = THUMB_H;
				w = src_r.w * THUMB_H / src_r.h;
			}
			SDL_Rect r = { (THUMB_W - w) / 2, (THUMB_H - h) / 2, w, h };
			if (SDL_SoftStretchLinear(src, &src_r, out, &r) < 0)
				SDL_BlitScaled(src, &src_r, out, &r);
		}
		SDL_FreeSurface(src);
	}
	cg_free(cg);
	return out;
}

static void load_page(struct picker *p)
{
	for (int i = 0; i < PER_PAGE; i++) {
		SDL_FreeSurface(p->thumb[i]);
		p->thumb[i] = NULL;
		int n = p->page * PER_PAGE + i;
		if (n < p->nr)
			p->thumb[i] = load_thumb(p->cg[n], p->cg_ext, p->mask);
	}
}

static SDL_Rect foot_rect(int hot)
{
	switch (hot) {
	case HOT_PREV: return (SDL_Rect) { 244, FOOT_Y, 60, FOOT_H };
	case HOT_NEXT: return (SDL_Rect) { 380, FOOT_Y, 60, FOOT_H };
	default:       return (SDL_Rect) { 504, FOOT_Y, 120, FOOT_H };
	}
}

static void draw_button(SDL_Surface *s, int id, int hot, const char *t)
{
	SDL_Rect r = foot_rect(id);
	bool on = id == hot;
	fill(s, r.x, r.y, r.w, r.h, on ? 90 : 48, on ? 130 : 56, on ? 200 : 78);
	text_center(s, r.x, r.y + r.h / 2, r.w, t, white);
}

static void draw_picker(struct picker *p, int hot)
{
	SDL_Surface *s = gfx_get_overlay(PICK_OVERLAY);
	fill(s, 0, 0, s->w, s->h, 20, 24, 36);
	ui_draw_text(s, GRID_X, 17, p->title, white);
	for (int i = 0; i < PER_PAGE; i++) {
		int n = p->page * PER_PAGE + i;
		if (n >= p->nr)
			break;
		int x = GRID_X + (i % COLS) * CELL_W + (CELL_W - THUMB_W) / 2;
		int y = GRID_Y + (i / COLS) * CELL_H;
		if (hot == i)
			fill(s, x - 3, y - 3, THUMB_W + 6, THUMB_H + 6, 255, 210, 90);
		SDL_Rect d = { x, y, THUMB_W, THUMB_H };
		if (p->thumb[i])
			SDL_BlitSurface(p->thumb[i], NULL, s, &d);
		else
			fill(s, x, y, THUMB_W, THUMB_H, 60, 60, 60);
		char t[32];
		if (p->label[n])
			snprintf(t, sizeof(t), "%s", p->label[n]);
		else
			snprintf(t, sizeof(t), UI_TEXT("Scene %d", "장면 %d"), n + 1);
		text_center(s, x, y + THUMB_H + 10, THUMB_W, t, hot == i ? white : dim);
	}
	if (p->pages > 1) {
		char t[16];
		snprintf(t, sizeof(t), "%d / %d", p->page + 1, p->pages);
		draw_button(s, HOT_PREV, hot, UI_TEXT("Prev", "이전"));
		text_center(s, 304, FOOT_Y + FOOT_H / 2, 76, t, white);
		draw_button(s, HOT_NEXT, hot, UI_TEXT("Next", "다음"));
	}
	draw_button(s, HOT_BACK, hot, UI_TEXT("Back", "돌아가기"));
	gfx_overlay_enable(PICK_OVERLAY);
}

static int hit_test(struct picker *p, int mx, int my)
{
	SDL_Point m = { mx, my };
	for (int i = 0; i < PER_PAGE && p->page * PER_PAGE + i < p->nr; i++) {
		SDL_Rect r = { GRID_X + (i % COLS) * CELL_W, GRID_Y + (i / COLS) * CELL_H,
			CELL_W, CELL_H };
		if (SDL_PointInRect(&m, &r))
			return i;
	}
	static const int ids[] = { HOT_BACK, HOT_PREV, HOT_NEXT };
	for (int i = 0; i < (p->pages > 1 ? 3 : 1); i++) {
		SDL_Rect r = foot_rect(ids[i]);
		if (SDL_PointInRect(&m, &r))
			return ids[i];
	}
	return HOT_NONE;
}

static int page_items(struct picker *p)
{
	int n = p->nr - p->page * PER_PAGE;
	return n > PER_PAGE ? PER_PAGE : n;
}

// arrow keys / D-pad
static int move_hot(struct picker *p, int hot, enum input_event_type dir)
{
	int n = page_items(p);
	if (hot == HOT_NONE)
		return 0;
	if (hot < HOT_PREV) {
		if (dir == INPUT_LEFT)
			return hot > 0 ? hot - 1 : hot;
		if (dir == INPUT_RIGHT)
			return hot + 1 < n ? hot + 1 : hot;
		if (dir == INPUT_UP)
			return hot >= COLS ? hot - COLS : hot;
		if (hot + COLS < n)
			return hot + COLS;
		return HOT_BACK;
	}
	if (dir == INPUT_UP)
		return (n - 1) / COLS * COLS;
	if (p->pages > 1 && dir == INPUT_LEFT && hot > HOT_PREV)
		return hot - 1;
	if (p->pages > 1 && dir == INPUT_RIGHT && hot < HOT_BACK)
		return hot + 1;
	return hot;
}

static int run_picker(struct picker *pp)
{
	struct picker p = *pp;
	if (!p.nr)
		return REPLAY_PICK_CANCEL;
	p.pages = (p.nr + PER_PAGE - 1) / PER_PAGE;
	load_page(&p);

	int hot = HOT_NONE, result = REPLAY_PICK_CANCEL;
	unsigned mx, my, lx, ly;
	cursor_show();
	cursor_get_pos(&lx, &ly);
	hot = hit_test(&p, lx, ly);
	draw_picker(&p, hot);
	_input_wait_until_up(INPUT_ACTIVATE);
	_input_wait_until_up(INPUT_CANCEL);

	while (true) {
		vm_peek();
		int prev = hot, page = p.page;
		// (reads events: must come before the cursor position)
		bool click = input_down(INPUT_ACTIVATE);
		cursor_get_pos(&mx, &my);
		if (mx != lx || my != ly) {
			hot = hit_test(&p, mx, my);
			lx = mx;
			ly = my;
		}
		for (int d = INPUT_UP; d <= INPUT_RIGHT; d++) {
			if (input_down(d)) {
				hot = move_hot(&p, hot, d);
				_input_wait_until_up(d);
			}
		}
		if (input_down(INPUT_CANCEL)) {
			_input_wait_until_up(INPUT_CANCEL);
			break;
		}
		if (click) {
			_input_wait_until_up(INPUT_ACTIVATE);
			if (hot == HOT_BACK)
				break;
			if (hot == HOT_PREV)
				p.page = (p.page + p.pages - 1) % p.pages;
			else if (hot == HOT_NEXT)
				p.page = (p.page + 1) % p.pages;
			else if (hot != HOT_NONE) {
				result = p.item[p.page * PER_PAGE + hot];
				break;
			}
		}
		if (p.page != page)
			load_page(&p);
		if (hot != prev || p.page != page)
			draw_picker(&p, hot);
		vm_delay(16);
	}
	for (int i = 0; i < PER_PAGE; i++)
		SDL_FreeSurface(p.thumb[i]);
	gfx_overlay_disable(PICK_OVERLAY);
	return result;
}

int replay_pick(const struct replay_scene *scenes, int nr_scenes, int group,
		const char *cg_ext)
{
	struct picker p = {
		.title = UI_TEXT("Scene replay: choose a scene to play",
				"회상씬 감상 — 플레이할 장면을 고르세요"),
		.cg_ext = cg_ext,
		.mask = -1,
	};
	for (int i = 0; i < nr_scenes && p.nr < MAX_ITEMS; i++) {
		if (scenes[i].group == group) {
			p.cg[p.nr] = scenes[i].cg;
			p.item[p.nr++] = i;
		}
	}
	return run_picker(&p);
}

int replay_pick_group(const struct replay_group *groups, int nr_groups, const char *cg_ext,
		int mask)
{
	struct picker p = {
		.title = UI_TEXT("Scene replay: choose a character",
				"회상씬 감상 — 인물을 고르세요"),
		.cg_ext = cg_ext,
		.mask = mask,
	};
	for (int i = 0; i < nr_groups && p.nr < MAX_ITEMS; i++) {
		p.cg[p.nr] = groups[i].cg;
		p.label[p.nr] = groups[i].name;
		p.item[p.nr++] = i + 1;
	}
	return run_picker(&p);
}

/* ---- running a scene ---------------------------------------------------- */

bool replay_active = false;

static struct {
	struct memory memory;
	struct vm_pointer procedures[VM_MAX_PROCEDURES];
} *saved;

static struct {
	const struct replay_game *game;
	const struct replay_scene *scene;
	bool abort;
	bool cg_seen;
	// the gallery was restarted as the outermost script: run the title
	// script when it returns (originally the title called it)
	bool gallery_on_top;
	char title_mes[32];
} rp;

static struct replay_button end_button;

#define BTN_W 92
#define BTN_H 20

void replay_save(void)
{
	if (!saved)
		saved = xmalloc(sizeof(*saved));
	memcpy(&saved->memory, &memory, sizeof(memory));
	memcpy(saved->procedures, vm.procedures, sizeof(vm.procedures));
	// script which called the gallery
	if (vm.mes_call_stack_ptr > 0)
		snprintf(rp.title_mes, sizeof(rp.title_mes), "%s", vm.mes_call_stack[0].mes_name);
}

void replay_start(const struct replay_game *game, const struct replay_scene *scene)
{
	char name[40];
	snprintf(name, sizeof(name), "%s.mes", scene->mes);
	NOTICE("replay: start %s", name);
	rp.game = game;
	rp.scene = scene;
	rp.abort = false;
	rp.cg_seen = false;
	end_button = (struct replay_button) {
		.x = gfx_view.w - BTN_W - 4, .y = 4, .w = BTN_W, .h = BTN_H,
		.text = UI_TEXT("End replay", "회상 끝내기"),
	};
	replay_button_reset(&end_button);
	rp.gallery_on_top = false;
	replay_active = true;
	vm_load_mes(name);
	vm_flag_on(FLAG_RETURN);
}

static void replay_end(const char *why)
{
	NOTICE("replay: end of %s (%s)", rp.scene->mes, why);
	replay_active = false;
	replay_button_hide();
	memcpy(&memory, &saved->memory, sizeof(memory));
	memcpy(vm.procedures, saved->procedures, sizeof(vm.procedures));
	rp.gallery_on_top = true;
	rp.game->finish();
	vm_flag_on(FLAG_RETURN);
}

// is the script the scene was started with running (not one it called)?
static bool in_start_script(void)
{
	const char *name = mem_mes_name();
	size_t len = strlen(rp.scene->mes);
	return !vm.mes_call_stack_ptr && !strncasecmp(name, rp.scene->mes, len) && name[len] == '.';
}

void replay_abort(void)
{
	rp.abort = true;
}

const struct replay_scene *replay_scene(void)
{
	return rp.scene;
}

bool replay_statement(uint8_t op)
{
	if (rp.abort) {
		replay_end("aborted");
		return true;
	}
	// a flag set at the end of a scene; the script may still jump/call on to
	// the next part, so wait until it does something else
	// (AI5 opcodes: 1/2/0x20.. text, 0x0b System, 0x10 Util, 0x13 menuexec)
	if (rp.scene->end_var && mem_get_var4(rp.scene->end_var)
			&& (op == 0x01 || op == 0x02 || op == 0x0b || op == 0x10
				|| op == 0x13 || op >= 0x20)
			&& in_start_script()) {
		replay_end("end flag");
		return true;
	}
	return false;
}

bool replay_mesjmp(const char *name)
{
	if (!replay_active)
		return false;
	if (rp.game->is_scene(name)) {
		NOTICE("replay: on to %s", name);
		return false;
	}
	char why[64];
	snprintf(why, sizeof(why), "jump to %s", name);
	replay_end(why);
	return true;
}

bool replay_toplevel_return(void)
{
	if (replay_active) {
		replay_end("return");
		return true;
	}
	if (rp.gallery_on_top && rp.title_mes[0]) {
		rp.gallery_on_top = false;
		if (rp.game->to_title)
			rp.game->to_title();
		vm_load_mes(rp.title_mes);
		vm_flag_on(FLAG_RETURN);
		return true;
	}
	return false;
}

void replay_image(const char *name)
{
	size_t len;
	if (!replay_active)
		return;
	if (getenv("AI5_REPLAY_LOG"))
		NOTICE("replay: image %s", name);
	if (rp.cg_seen)
		return;
	len = strlen(rp.scene->cg);
	if (!strncasecmp(name, rp.scene->cg, len) && name[len] == '.') {
		rp.cg_seen = true;
		NOTICE("replay: CG %s shown", rp.scene->cg);
	}
}

void replay_button_reset(struct replay_button *b)
{
	b->hover = -1;
	b->presses = input_press_count(INPUT_ACTIVATE);
}

bool replay_button_update(struct replay_button *b)
{
	// (reads events: must come before the cursor position)
	unsigned presses = input_press_count(INPUT_ACTIVATE);
	unsigned x, y;
	cursor_get_pos(&x, &y);
	SDL_Point m = { x, y };
	SDL_Rect r = { b->x, b->y, b->w, b->h };
	int hover = SDL_PointInRect(&m, &r);
	if (hover != b->hover) {
		SDL_Surface *s = gfx_get_overlay(BUTTON_OVERLAY);
		SDL_FillRect(s, NULL, 0);
		if (b->draw) {
			b->draw(s, b, hover);
		} else {
			fill(s, b->x, b->y, b->w, b->h, hover ? 170 : 30, hover ? 60 : 34, hover ? 60 : 48);
			text_center(s, b->x, b->y + b->h / 2, b->w, b->text, white);
		}
		gfx_overlay_enable(BUTTON_OVERLAY);
		b->hover = hover;
	}
	bool clicked = presses != b->presses && hover;
	b->presses = presses;
	return clicked;
}

void replay_button_hide(void)
{
	gfx_overlay_disable(BUTTON_OVERLAY);
}

void replay_update(void)
{
	if (replay_active && !rp.abort && replay_button_update(&end_button))
		rp.abort = true;
}
