/* Copyright (C) 2026 ai5-sdl2 contributors
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

/*
 * Hang diagnostics (for bugs seen only on a phone, where no debugger can be
 * attached): the last script statements and System / Util calls are kept in
 * small ring buffers. Creating the file "ai5-dump" in the game folder (e.g.
 * `adb shell touch <game folder>/ai5-dump`) prints them to the log (logcat
 * tag "ai5diag" on Android) within a second, together with where the script
 * is now, how many statements and screen updates ran in the last second
 * (a script loop or a loop inside the engine) and the input / sound state.
 * The file is deleted afterwards; touching it again prints a new dump.
 */

#include <stdio.h>
#include <stdarg.h>
#include <sys/stat.h>
#include <SDL.h>

#include "nulib.h"
#include "ai5/mes.h"

#include "audio.h"
#include "input.h"
#include "memory.h"
#include "vm.h"
#include "vm_private.h"
#include "diag.h"

#ifdef __ANDROID__
#include <android/log.h>
#endif

#define DIAG_FILE "ai5-dump"
#define NR_STMTS 1024
#define NR_CALLS 128

struct diag_stmt {
	const uint8_t *code;
	uint32_t ptr;
	uint8_t op;
	uint8_t depth;
};

struct diag_call {
	char kind; // 'S' System, 'U' Util
	uint16_t no;
	uint8_t nr;
	uint32_t p[4];
	const uint8_t *code;
	uint32_t ptr;
	uint32_t t;
	uint32_t stmt_no;
};

static struct diag_stmt stmts[NR_STMTS];
static struct diag_call calls[NR_CALLS];
static uint32_t nr_stmts, nr_calls, nr_peeks;
static uint32_t sec_t, sec_stmts, sec_peeks, last_sec_stmts, last_sec_peeks;
static uint32_t poll_t;
static time_t dumped_mtime;

static void out(const char *fmt, ...)
{
	char buf[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
#ifdef __ANDROID__
	__android_log_write(ANDROID_LOG_WARN, "ai5diag", buf);
#else
	fprintf(stderr, "ai5diag: %s\n", buf);
#endif
}

void diag_stmt(uint8_t op)
{
	struct diag_stmt *s = &stmts[nr_stmts++ % NR_STMTS];
	s->code = vm.ip.code;
	s->ptr = vm.ip.ptr;
	s->op = op;
	s->depth = vm.scope_counter > 255 ? 255 : vm.scope_counter;
}

void diag_call(char kind, unsigned no, struct param_list *params)
{
	struct diag_call *c = &calls[nr_calls++ % NR_CALLS];
	c->kind = kind;
	c->no = no;
	c->nr = params->nr_params;
	for (int i = 0; i < 4; i++) {
		c->p[i] = 0;
		if (i < (int)params->nr_params && params->params[i].type == MES_PARAM_EXPRESSION)
			c->p[i] = params->params[i].val;
	}
	c->code = vm.ip.code;
	c->ptr = vm.ip.ptr;
	c->t = SDL_GetTicks();
	c->stmt_no = nr_stmts;
}

// "M" = the MES file, "S<n>+<off>" = inside library subroutine n (nearest start)
static void where(const uint8_t *code, uint32_t ptr, char *buf, size_t size)
{
	if (code == memory.file_data) {
		snprintf(buf, size, "M%05x", (unsigned)ptr);
		return;
	}
	int best = -1;
	for (int i = 0; i < VM_MAX_SUBS; i++) {
		if (vm_subs[i].code != code || vm_subs[i].ptr > ptr)
			continue;
		if (best < 0 || vm_subs[i].ptr > vm_subs[best].ptr)
			best = i;
	}
	if (best >= 0)
		snprintf(buf, size, "S%d+%x", best, (unsigned)(ptr - vm_subs[best].ptr));
	else
		snprintf(buf, size, "?%p+%x", (const void*)code, (unsigned)ptr);
}

static void dump(void)
{
	char w[48];
	where(vm.ip.code, vm.ip.ptr, w, sizeof(w));
	out("==== dump at %u ms: MES %s, now %s, scope %u, call stack %u",
			SDL_GetTicks(), mem_mes_name(), w, vm.scope_counter,
			(unsigned)vm.mes_call_stack_ptr);
	out("last second: %u statements, %u screen updates (total %u / %u)",
			last_sec_stmts, last_sec_peeks, nr_stmts, nr_peeks);
	out("input: enter %d esc %d ctrl %d shift %d space %d",
			input_down(INPUT_ACTIVATE), input_down(INPUT_CANCEL),
			input_down(INPUT_CTRL), input_down(INPUT_SHIFT), input_down(INPUT_SPACE));
	out("sound playing: bgm %d se0 %d se1 %d se2 %d voice0 %d voice1 %d",
			audio_is_playing(AUDIO_CH_BGM), audio_is_playing(AUDIO_CH_SE0),
			audio_is_playing(AUDIO_CH_SE1), audio_is_playing(AUDIO_CH_SE2),
			audio_is_playing(AUDIO_CH_VOICE0), audio_is_playing(AUDIO_CH_VOICE1));

	unsigned n = nr_calls < NR_CALLS ? nr_calls : NR_CALLS;
	out("-- last %u System/Util calls (time, statement no, where, call)", n);
	for (unsigned i = nr_calls - n; i != nr_calls; i++) {
		struct diag_call *c = &calls[i % NR_CALLS];
		where(c->code, c->ptr, w, sizeof(w));
		out("%8u #%u %s %c[%u](%u,%u,%u,%u) n=%u", c->t, c->stmt_no, w,
				c->kind, c->no, c->p[0], c->p[1], c->p[2], c->p[3], c->nr);
	}

	n = nr_stmts < NR_STMTS ? nr_stmts : NR_STMTS;
	if (n > 400)
		n = 400;
	out("-- last %u statements (where:opcode/depth), oldest first", n);
	char line[480];
	size_t len = 0;
	for (unsigned i = nr_stmts - n; i != nr_stmts; i++) {
		struct diag_stmt *s = &stmts[i % NR_STMTS];
		where(s->code, s->ptr, w, sizeof(w));
		len += snprintf(line + len, sizeof(line) - len, "%s:%02x/%u ", w, s->op, s->depth);
		if (len > sizeof(line) - 64) {
			out("%s", line);
			len = 0;
		}
	}
	if (len)
		out("%s", line);
	out("==== end of dump");
}

void diag_peek(void)
{
	nr_peeks++;
	uint32_t t = SDL_GetTicks();
	if (t - sec_t >= 1000) {
		last_sec_stmts = nr_stmts - sec_stmts;
		last_sec_peeks = nr_peeks - sec_peeks;
		sec_stmts = nr_stmts;
		sec_peeks = nr_peeks;
		sec_t = t;
	}
	if (t - poll_t < 1000)
		return;
	poll_t = t;
	struct stat st;
	if (stat(DIAG_FILE, &st) || st.st_mtime == dumped_mtime)
		return;
	dumped_mtime = st.st_mtime;
	dump();
	remove(DIAG_FILE);
}
