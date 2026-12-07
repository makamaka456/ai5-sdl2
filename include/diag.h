/* Copyright (C) 2026 ai5-sdl2 contributors
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifndef AI5_DIAG_H
#define AI5_DIAG_H

#include <stdint.h>

struct param_list;

// hang diagnostics, see src/diag.c
void diag_stmt(uint8_t op);
void diag_call(char kind, unsigned no, struct param_list *params);
void diag_peek(void);

#endif // AI5_DIAG_H
