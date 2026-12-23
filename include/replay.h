/* Copyright (C) 2026 ai5-sdl2 contributors
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifndef AI5_REPLAY_H
#define AI5_REPLAY_H

#include <stdbool.h>
#include <stdint.h>
#include <SDL.h>

/*
 * Scene replay ("recollection") for games whose own gallery only shows CGs:
 * plays the original story script of a CG and returns to the gallery when the
 * script leaves the scene. The whole VM memory is restored afterwards, so the
 * flags of the player's game are never changed.
 */

struct replay_scene {
	uint8_t group;      // gallery entry this scene belongs to (1..)
	const char *mes;    // script to start, without ".mes" (lower case)
	const char *cg;     // thumbnail, without extension
	uint16_t date;      // game date (MMDD)
	uint8_t dow;        // day of the week (0 = Sunday)
	uint16_t time;      // game time (HHMM)
	// for scenes inside a location script: the flag which the scene sets last
	uint16_t end_var;
	// "N:V,..." = var4[N] = V, "hN:V" = heap word N = V
	const char *vars;
	// part of a location script (game specific end condition)
	bool arrival;
};

struct replay_game {
	// is the script part of a scene? (false = it is a location/map: scene over)
	bool (*is_scene)(const char *mes);
	// after memory was restored: clean up and load the gallery script
	void (*finish)(void);
	// before the title script is started again (after the gallery returned)
	void (*to_title)(void);
};

// result of replay_pick()
#define REPLAY_PICK_CANCEL (-1)

// show the scenes of `group`; returns an index into `scenes` or REPLAY_PICK_CANCEL
int replay_pick(const struct replay_scene *scenes, int nr_scenes, int group,
		const char *cg_ext);

struct replay_group {
	const char *name;   // UTF-8
	const char *cg;     // thumbnail, without extension
};

// show the groups (portraits with the transparent color `mask`); returns the group number (1..) or REPLAY_PICK_CANCEL
int replay_pick_group(const struct replay_group *groups, int nr_groups, const char *cg_ext,
		int mask);

// a button drawn over the game screen; set the geometry and text, then call
// replay_button_reset() and replay_button_update() from the update function
struct replay_button {
	int x, y, w, h;
	const char *text;
	// draws the button on the overlay (NULL = plain box)
	void (*draw)(SDL_Surface *s, const struct replay_button *b, bool hover);
	int hover;          // state on screen (-1 = not drawn)
	unsigned presses;   // clicks seen so far
};
void replay_button_reset(struct replay_button *b);
// draws the button; true if it was clicked
bool replay_button_update(struct replay_button *b);
void replay_button_hide(void);

// save the state (to be restored at the end)
void replay_save(void);
// start running scene->mes (the caller has set up the game state)
void replay_start(const struct replay_game *game, const struct replay_scene *scene);

// true while a scene is being replayed
extern bool replay_active;
// called before every statement while replay_active; `op` = next opcode.
// true if the scene ended (FLAG_RETURN is set)
bool replay_statement(uint8_t op);
// end the scene as soon as possible
void replay_abort(void);
// scene being replayed
const struct replay_scene *replay_scene(void);
// a script jump to `name`: true if it ended the scene
bool replay_mesjmp(const char *name);
// the outermost script returned: true if there is something else to run
bool replay_toplevel_return(void);
// an image was loaded (log: was the CG of the scene really shown?)
void replay_image(const char *name);
// draw/handle the "end replay" button (called from the game's update function)
void replay_update(void);

#endif // AI5_REPLAY_H
