/* Copyright (C) 2023 Nunuhara Cabbage <nunuhara@haniwa.technology>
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

#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include <sys/stat.h>
#include <unistd.h>
#include <getopt.h>

#include <SDL.h>

#include "ai5.h"
#include "ai5/arc.h"
#include "ai5/game.h"
#include "nulib/file.h"
#include "nulib/string.h"
#include "nulib/utfsjis.h"

#include "asset.h"
#include "audio.h"
#include "cursor.h"
#include "debug.h"
#include "encoding.h"
#include "game.h"
#include "gfx.h"
#include "ini.h"
#include "input.h"
#include "memory.h"
#include "vm.h"

#include "../version.h"

#define DEFAULT_MSG_SKIP_DELAY 16
struct config config = {
	// XXX: Different games have different defaults for bMESTYPE/bDATATYPE.
	//      We follow Kakyuusei here because that's the only game (so far) that relies
	//      on the default rather than an explicit value in AI5WIN.ini
	.mes = { .mes_type = 1 },
	.data = { .data_type = 0 },
	.font_face = -1,
	.transition_speed = 1.0,
	.msg_skip_delay = DEFAULT_MSG_SKIP_DELAY,
	.volume.music = -1,
	.volume.se = -1,
	.volume.effect = -1,
	.volume.voice = -1,
	.controller = {
		.enabled = true,
		.dead_zone = 0.15f,
		.cursor_speed = 16,
		.left_stick = CONFIG_STICK_CURSOR,
		.right_stick = CONFIG_STICK_CURSOR,
	},
};
bool yuno_eng = false;
bool yuno_voice_off = false;

static enum config_stick_behavior parse_stick_behavior(const char *str)
{
	if (!strcasecmp(str, "DISABLED"))
		return CONFIG_STICK_DISABLED;
	if (!strcasecmp(str, "CURSOR"))
		return CONFIG_STICK_CURSOR;
	if (!strcasecmp(str, "DPAD"))
		return CONFIG_STICK_DPAD;
	WARNING("Invalid stick configuration: \"%s\"", str);
	return CONFIG_STICK_DISABLED;
}

// INI values not handled by cfg_handler (section, key, value)
struct ini_extra { char *section, *key, *value; };
static vector_t(struct ini_extra) ini_extra = vector_initializer;
static bool ini_new_format = false;

static void ini_extra_set(const char *section, const char *key, const char *value)
{
	struct ini_extra *e;
	vector_foreach_p(e, ini_extra) {
		if (!strcasecmp(e->section, section) && !strcasecmp(e->key, key)) {
			free(e->value);
			e->value = xstrdup(value);
			return;
		}
	}
	struct ini_extra n = { xstrdup(section), xstrdup(key), xstrdup(value) };
	vector_push(struct ini_extra, ini_extra, n);
}

const char *config_ini_get(const char *section, const char *key)
{
	struct ini_extra *e;
	vector_foreach_p(e, ini_extra) {
		if (!strcasecmp(e->section, section) && !strcasecmp(e->key, key))
			return e->value;
	}
	return NULL;
}

void config_ini_set(const char *section, const char *key, const char *value)
{
	ini_extra_set(section, key, value);
}

static int cfg_handler(void *user, const char *section, const char *name, const char *value)
{
	if (!strcasecmp(section, "Common") || !strcasecmp(section, "ARC"))
		ini_new_format = true;
	struct config *config = user;

#define MATCH(s, n) (!strcasecmp(section, s) && !strcasecmp(name, n))
	// [CONFIG]
	if (MATCH("CONFIG", "TITLE")) {
		config->title = sjis_cstring_to_utf8(value, strlen(value));
	} else if (MATCH("CONFIG", "STARTMES")) {
		config->start_mes = string_new(value);
	} else if (MATCH("CONFIG", "VOICE")) {
		config->voice = atoi(value);
	} else if (MATCH("CONFIG", "SOUND")) {
		config->sound = atoi(value);
	} else if (MATCH("CONFIG", "MUSIC")) {
		config->music = atoi(value);
	} else if (MATCH("CONFIG", "EFFECT")) {
		config->effect = atoi(value);
	} else if (MATCH("CONFIG", "SCREEN")) {
		config->screen = atoi(value);
	} else if (MATCH("CONFIG", "bNOTIFY")) {
		config->notify = atoi(value);
	} else if (MATCH("CONFIG", "DUNGEON")) {
		// ignore
	} else if (MATCH("CONFIG", "bDEBUG")) {
		// ignore
	// [FILE]
	} else if (MATCH("FILE", "bARCBG")) {
		config->file.bg.arc = atoi(value);
	} else if (MATCH("FILE", "bARCMES")) {
		config->file.mes.arc = atoi(value);
	} else if (MATCH("FILE", "bARCBGM")) {
		config->file.bgm.arc = atoi(value);
	} else if (MATCH("FILE", "bARCVOICE")) {
		config->file.voice.arc = atoi(value);
	} else if (MATCH("FILE", "bARCVOICESUB")) {
		config->file.voicesub.arc = atoi(value);
	} else if (MATCH("FILE", "bARCEFFECT")) {
		config->file.effect.arc = atoi(value);
	} else if (MATCH("FILE", "bARCDATA")) {
		config->file.data.arc = atoi(value);
	} else if (MATCH("FILE", "bARCPRIV")) {
		config->file.priv.arc = atoi(value);
	} else if (MATCH("FILE", "ARCBGNAME")) {
		config->file.bg.name = string_new(value);
	} else if (MATCH("FILE", "ARCMESNAME")) {
		config->file.mes.name = string_new(value);
	} else if (MATCH("FILE", "ARCBGMNAME")) {
		config->file.bgm.name = string_new(value);
	} else if (MATCH("FILE", "ARCVOICENAME")) {
		config->file.voice.name = string_new(value);
	} else if (MATCH("FILE", "ARCVOICESUBNAME")) {
		config->file.voicesub.name = string_new(value);
	} else if (MATCH("FILE", "ARCEFFECTNAME")) {
		config->file.effect.name = string_new(value);
	} else if (MATCH("FILE", "ARCDATANAME")) {
		config->file.data.name = string_new(value);
	} else if (MATCH("FILE", "ARCSPECIALNAME")) {
		config->file.priv.name = string_new(value);
	} else if (MATCH("FILE", "CDDRV")) {
		config->file.cddrv = string_new(value);
	} else if (MATCH("FILE", "MES")) {
		config->file.mes.arc = 1;
		config->file.mes.name = string_new(value);
	} else if (MATCH("FILE", "PIC")) {
		config->file.bg.arc = 1;
		config->file.bg.name = string_new(value);
	} else if (MATCH("FILE", "SEQ")) {
		config->file.data.arc = 1;
		config->file.data.name = string_new(value);
	} else if (MATCH("FILE", "BGM")) {
		config->file.bgm.arc = 1;
		config->file.bgm.name = string_new(value);
	} else if (MATCH("FILE", "SE")) {
		config->file.effect.arc = 1;
		config->file.effect.name = string_new(value);
	} else if (MATCH("FILE", "SYSSE")) {
		config->file.sysse.arc = 1;
		config->file.sysse.name = string_new(value);
	} else if (MATCH("FILE", "MOVIE")) {
		config->file.movie.arc = 1;
		config->file.movie.name = string_new(value);
	} else if (MATCH("FILE", "VOICE")) {
		config->file.voice.arc = 1;
		config->file.voice.name = string_new(value);
	// Hana to Hebi (2005) style INI: [Common] and [ARC] sections
	} else if (MATCH("COMMON", "STARTMES")) {
		config->start_mes = string_new(value);
	} else if (MATCH("COMMON", "MESTYPE")) {
		config->mes.mes_type = atoi(value);
	} else if (MATCH("COMMON", "DATATYPE")) {
		config->data.data_type = atoi(value);
	} else if (MATCH("COMMON", "BGTYPE")) {
		config->graphics.bg_type = atoi(value);
	} else if (MATCH("ARC", "ISARCMES")) {
		config->file.mes.arc = atoi(value);
	} else if (MATCH("ARC", "ARCMESNAME")) {
		config->file.mes.name = string_new(value);
	} else if (MATCH("ARC", "ISARCDATA")) {
		config->file.data.arc = atoi(value);
	} else if (MATCH("ARC", "ARCDATANAME")) {
		config->file.data.name = string_new(value);
	} else if (MATCH("ARC", "ISARCBG")) {
		config->file.bg.arc = atoi(value);
	} else if (MATCH("ARC", "ARCBGNAME")) {
		config->file.bg.name = string_new(value);
	} else if (MATCH("ARC", "ISARCMUSIC")) {
		config->file.bgm.arc = atoi(value);
	} else if (MATCH("ARC", "ARCMUSICNAME")) {
		config->file.bgm.name = string_new(value);
	} else if (MATCH("ARC", "ISARCEFFECT")) {
		config->file.effect.arc = atoi(value);
	} else if (MATCH("ARC", "ARCEFFECTNAME")) {
		config->file.effect.name = string_new(value);
	} else if (MATCH("ARC", "ISARCVOICE")) {
		config->file.voice.arc = atoi(value);
	} else if (MATCH("ARC", "ARCVOICENAME")) {
		config->file.voice.name = string_new(value);
	} else if (MATCH("ARC", "ISARCMAM") || MATCH("ARC", "ARCMAMNAME")) {
		// ignore
	// [GRAPHICS]
	} else if (MATCH("GRAPHICS", "bBGTYPE")) {
		config->graphics.bg_type = atoi(value);
	// [MES]
	} else if (MATCH("MES", "bMESTYPE")) {
		config->mes.mes_type = atoi(value);
	// [DATA]
	} else if (MATCH("DATA", "bDATATYPE")) {
		config->data.data_type = atoi(value);
	// [MONITOR]
	} else if (MATCH("MONITOR", "SCREEN")) {
		config->monitor.screen = atoi(value);
	// [ENV]
	} else if (MATCH("ENV", "SOUNDBGM")) {
		config->soundinfo.music = !!atoi(value);
	} else if (MATCH("ENV", "SOUNDSE")) {
		config->soundinfo.effect = !!atoi(value);
	} else if (MATCH("ENV", "SOUNDVOICE")) {
		config->soundinfo.voice = !!atoi(value);
	} else if (MATCH("ENV", "VOLUMEBGM")) {
		config->volume.music = atoi(value);
	} else if (MATCH("ENV", "VOLUMESE")) {
		config->volume.se = atoi(value);
	} else if (MATCH("ENV", "VOLUMEVOICE")) {
		config->volume.voice = atoi(value);
	} else if (MATCH("ENV", "KETTEI")) {
		config->shuusaku.kettei = !!atoi(value);
	// [VOLUME] / [VOLUMEINFO]
	} else if (MATCH("VOLUME", "MUSIC") || MATCH("VOLUMEINFO", "MUSIC")) {
		config->volume.music = atoi(value);
	} else if (MATCH("VOLUME", "SE") || MATCH("VOLUMEINFO", "SE")) {
		config->volume.se = atoi(value);
	} else if (MATCH("VOLUME", "EFFECT") || MATCH("VOLUMEINFO", "EFFECT")) {
		config->volume.effect = atoi(value);
	} else if (MATCH("VOLUME", "VOICE") || MATCH("VOLUMEINFO", "VOICE")) {
		config->volume.voice = atoi(value);
	// [SOUNDINFO]
	} else if (MATCH("SOUNDINFO", "MUSIC")) {
		config->soundinfo.music = atoi(value);
	} else if (MATCH("SOUNDINFO", "VOICE")) {
		config->soundinfo.voice = atoi(value);
	} else if (MATCH("SOUNDINFO", "EFFECT")) {
		config->soundinfo.effect = atoi(value);
	// [ITEMWIN]
	} else if (MATCH("ITEMWIN", "X")) {
		config->itemwin.x = atoi(value);
	} else if (MATCH("ITEMWIN", "Y")) {
		config->itemwin.y = atoi(value);
	// [AI5SDL2]
	} else if (MATCH("AI5SDL2", "FONT")) {
		config->font_path = strdup(value);
	} else if (MATCH("AI5SDL2", "FONTFACE")) {
		config->font_face = atoi(value);
	} else if (MATCH("AI5SDL2", "TRANSITIONSPEED")) {
		config->transition_speed = clamp(0.0, 10.0, atof(value));
	} else if (MATCH("AI5SDL2", "MSGSKIPDELAY")) {
		config->msg_skip_delay = clamp(0, 5000, atoi(value));
	} else if (MATCH("AI5SDL2", "TEXTHOOKCLIPBOARD")) {
		config->texthook_clipboard = !!atoi(value);
	} else if (MATCH("AI5SDL2", "TEXTHOOKSTDOUT")) {
		config->texthook_stdout = !!atoi(value);
	} else if (MATCH("AI5SDL2", "NOWARPMOUSE")) {
		config->no_warp_mouse = !!atoi(value);
	} else if (MATCH("AI5SDL2", "MAPNOWALLSLIDE")) {
		config->map_no_wallslide = !!atoi(value);
	} else if (MATCH("CONTROLLER", "ENABLED")) {
		config->controller.enabled = !!atoi(value);
	} else if (MATCH("CONTROLLER", "DEADZONE")) {
		char *endptr;
		float f = strtof(value, &endptr);
		if (*value == '\0' || *endptr != '\0' || f < 0.0f || f > 1.0f)
			WARNING("Invalid value for CONTROLLER.DEADZONE: \"%s\"", value);
		else
			config->controller.dead_zone = f;
	} else if (MATCH("CONTROLLER", "CURSORSPEED")) {
		char *endptr;
		long i = strtol(value, &endptr, 10);
		if (*value == '\0' || *endptr != '\0' || i < 0 || i > 128)
			WARNING("Invalid value for CONTROLLER.CURSORSPEED: \"%s\"", value);
		else
			config->controller.cursor_speed = i;
	} else if (MATCH("CONTROLLER", "LEFTANALOG")) {
		config->controller.left_stick = parse_stick_behavior(value);
	} else if (MATCH("CONTROLLER", "RIGHTANALOG")) {
		config->controller.right_stick = parse_stick_behavior(value);
	} else if (MATCH("CONTROLLER", "LEFTTRIGGER")) {
		map_controller_button(INPUT_LTRIGGER_BUTTON,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "RIGHTTRIGGER")) {
		map_controller_button(INPUT_RTRIGGER_BUTTON,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "A")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_A,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "B")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_B,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "X")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_X,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "Y")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_Y,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "BACK")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_BACK,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "GUIDE")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_GUIDE,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "START")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_START,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "LEFTSTICK")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_LEFTSTICK,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "RIGHTSTICK")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_RIGHTSTICK,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "LEFTSHOULDER")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_LEFTSHOULDER,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "RIGHTSHOULDER")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "UP")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_DPAD_UP,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "DOWN")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_DPAD_DOWN,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "LEFT")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_DPAD_LEFT,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "RIGHT")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_DPAD_RIGHT,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "MISC1")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_MISC1,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "PADDLE1")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_PADDLE1,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "PADDLE2")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_PADDLE2,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "PADDLE3")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_PADDLE3,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "PADDLE4")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_PADDLE4,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "TOUCHPAD")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_TOUCHPAD,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "UI")) {
		config->controller.ui = !!atoi(value);
	} else {
		// keep unknown values; newer games read their INI at runtime
		ini_extra_set(section, name, value);
		if (!ini_new_format)
			WARNING("Unknown INI value: %s.%s", section, name);
		return 0;
	}
#undef MATCH
	return 1;
}

/*
 * Controller settings from the environment (Android launcher):
 * AI5_CONTROLLER="A=ENTER;B=ESCAPE;LEFTANALOG=CURSOR" (as INI [CONTROLLER]).
 * Called at startup and from the event loop, so that a change made in the
 * launcher's settings applies at once.
 */
void controller_env_apply(void)
{
	static char *last = NULL;
	const char *ctl = getenv("AI5_CONTROLLER");
	if (!ctl || !*ctl || (last && !strcmp(last, ctl)))
		return;
	free(last);
	last = xstrdup(ctl);
	char *buf = xstrdup(ctl);
	for (char *tok = strtok(buf, ";"); tok; tok = strtok(NULL, ";")) {
		char *eq = strchr(tok, '=');
		if (!eq)
			continue;
		*eq = '\0';
		cfg_handler(&config, "CONTROLLER", tok, eq + 1);
	}
	free(buf);
}

static void usage(void)
{
	printf("Usage: ai5 [options] [inifile-or-directory]\n");
	printf("    --controller-cursor-speed=<n>  Set the cursor movement speed (default: 16)\n");
	printf("    --controller-dead-zone=<n>     Set the dead zone for analog stick input (default: 0.15)\n");
	printf("    --controller-disable           Disable controller input\n");
	printf("    --controller-ui                Use controller-friendly interface\n");
	printf("    -d, --debug                    Start in the debugger REPL\n");
	printf("    --font                         Specify the font\n");
	printf("    --font-face=<n>                Specify the font face index\n");
	printf("    --game=<game>                  Specify the game to run\n");
	printf("                                   (valid options are: yuno, yuno-eng)\n");
	printf("    -h, --help                     Display this message and exit\n");
	printf("    --korean                       Korean translation mode (CP949 text, PATCH/ folder)\n");
	printf("    --msg-skip-delay=<ms>          Set the message skip delay time (default: %u)\n",
			DEFAULT_MSG_SKIP_DELAY);
	printf("    --no-warp-mouse                Don't move the mouse\n");
	printf("    --texthook-clipboard           Copy text to the system clipboard\n");
	printf("    --texthook-stdout              Copy text to standard output\n");
	printf("    --transition-speed=<ms>        Set the speed of CG transition effects (default: 1.0)\n");
	printf("    --version                      Display the AI5-SDL2 version and exit\n");

	if (ai5_target_game == GAME_DOUKYUUSEI) {
		printf("    --map-no-wallslide       Don't slide character along walls of map\n");
	}

}

static _Noreturn void _usage_error(const char *fmt, ...)
{
	usage();
	puts("");

	va_list ap;
	va_start(ap, fmt);
	sys_verror(fmt, ap);
}
#define usage_error(fmt, ...) _usage_error("Error: " fmt "\n", ##__VA_ARGS__)

static void set_game(const char *name)
{
	// "<game>-korean": Korean fan translation (CP949 script text)
	char *base_name = NULL;
	size_t name_len = strlen(name);
	if (name_len > 7 && !strcmp(name + name_len - 7, "-korean")) {
		base_name = xstrdup(name);
		base_name[name_len - 7] = '\0';
		name = base_name;
		text_encoding = TEXT_ENCODING_CP949;
	}
	if (!strcmp(name, "yuno-eng")) {
		yuno_eng = true;
		name = "yuno";
	}
	ai5_set_game(name);
	switch (ai5_target_game) {
	case GAME_AI_SHIMAI:
		game = &game_ai_shimai;
		break;
	case GAME_ISAKU:
		game = &game_isaku;
		break;
	case GAME_SHUUSAKU:
		game = &game_shuusaku;
		break;
#ifdef BUILD_DEBUG
	case GAME_SHANGRLIA:
		game = &game_shangrlia;
		break;
	case GAME_BEYOND:
		game = &game_beyond;
		break;
#endif
	case GAME_KAKYUUSEI:
		game = &game_kakyuusei;
		config.file.bg.arc = true;
		config.file.mes.arc = true;
		config.file.bgm.arc = true;
		config.file.voice.arc = true;
		config.file.voice2.arc = true;
		config.file.data.arc = true;
		if (!config.file.voice.name)
			config.file.voice.name = string_new("EVENT.ARC");
		if (!config.file.voice2.name)
			config.file.voice2.name = string_new("EVERY.ARC");
		break;
	case GAME_DOUKYUUSEI:
		game = &game_doukyuusei;
		break;
	case GAME_DOUKYUUSEI2:
		game = &game_doukyuusei2;
		break;
	case GAME_YUNO:
		game = &game_yuno;
		break;
	case GAME_HANAHEBI:
		game = &game_hanahebi;
		break;
	case GAME_NONOMURA:
		game = &game_nonomura;
		break;
	case GAME_KAKYUUSEI2008:
		game = &game_kakyuusei2008;
		break;
	case GAME_KAWARAZAKIKE:
		game = &game_kawarazaki;
		// archives are not compressed (opened ARCHIVE_RAW by asset_init)
		config.mes.mes_type = 0;
		config.file.mes.arc = true;
		config.file.bg.arc = true;
		config.file.voice.arc = true;
		config.file.data.arc = true;
		if (!config.file.mes.name)
			config.file.mes.name = string_new("mes.ARC");
		if (!config.file.bg.name)
			config.file.bg.name = string_new("gcc.ARC");
		if (!config.file.voice.name)
			config.file.voice.name = string_new("voice.ARC");
		if (!config.file.data.name)
			config.file.data.name = string_new("sequence.ARC");
		// sound archives (bgm.AWF, effect*.AWF) are opened by kawarazaki.c
		if (!config.start_mes)
			config.start_mes = string_new("STARTUP.MES");
		break;
	default:
		sys_error("Game \"%s\" not supported", name);
	}
	free(base_name);
}

static bool set_game_from_config(void)
{
	const char *name = NULL;
	if (!strcmp(config.title, "～この世の果てで恋を唄う少女～")) {
		name = "yuno";
	} else if (!strcmp(config.title, "この世の果てで恋を唄う少女YU-NO")) {
		name = "yuno";
	} else if (!strcmp(config.title, "YU-NO - The Girl that Chants Love at the Edge of the World")) {
		name = "yuno-eng";
	} else if (strstr(config.title, "YU-NO")) {
		// Korean patch: UTF-16 title, non-ASCII read as '?'
		name = "yuno";
	} else if (!strcmp(config.title, "ｼｬﾝｸﾞﾘﾗ")) {
		name = "shangrlia";
	} else if (!strcmp(config.title, "ｼｬﾝｸﾞﾘﾗ2")) {
		name = "shangrlia2";
	} else if (!strcmp(config.title, "遺作９８")) {
		name = "isaku";
	} else if (!strcmp(config.title, "Isaku98")) {
		name = "isaku";
	} else if (!strcmp(config.title, "AISHIMAI")) {
		name = "aishimai";
	} else if (!strcmp(config.title, "DOUKYUSEI")) {
		name = "doukyuusei";
	} else if (!strcmp(config.title, "同級生２")) {
		name = "doukyuusei2";
	} else if (!strcmp(config.title, "Be-Yond")) {
		name = "beyond";
	} else if (!strcmp(config.title, "下級生")) {
		name = "kakyuusei";
	} else if (!strcmp(config.title, "臭作")) {
		name = "shuusaku";
	} else if (!strcmp(config.title, "花と蛇")) {
		name = "hanahebi";
	} else if (!strcmp(config.title, "河原崎家の一族")) {
		name = "kawarazakike";
	}
	if (!name)
		return false;
	set_game(name);
	return true;
}

enum {
	LOPT_HELP = 256,
	LOPT_VERSION,
	LOPT_CONTROLLER_CURSOR_SPEED,
	LOPT_CONTROLLER_DEAD_ZONE,
	LOPT_CONTROLLER_DISABLE,
	LOPT_CONTROLLER_UI,
	LOPT_DEBUG,
	LOPT_FONT,
	LOPT_FONT_FACE,
	LOPT_GAME,
	LOPT_KOREAN,
	LOPT_MAP_NO_WALLSLIDE,
	LOPT_NO_WARP_MOUSE,
	LOPT_MSG_SKIP_DELAY,
	LOPT_TEXTHOOK_CLIPBOARD,
	LOPT_TEXTHOOK_STDOUT,
	LOPT_TRANSITION_SPEED,
};

static int saved_argc;
static char **saved_argv;
static char saved_cwd[PATH_MAX];

void restart(void)
{
	if (saved_cwd[0] && chdir(saved_cwd))
		ERROR("chdir(\"%s\"): %s", saved_cwd, strerror(errno));
	execv(saved_argv[0], saved_argv);
}

/*
 * Hana to Hebi: the Korean patch replaces the script text with CP949 but
 * keeps the file names. Tell the two apart by the lead bytes of the text:
 * Shift-JIS kana/kanji mostly start with 0x82/0x83/0x88-0x9f, CP949 Hangul
 * with 0xb0-0xc8.
 */
static bool mes_text_is_cp949(const char **names, unsigned nr_names)
{
	if (!config.file.mes.name)
		return false;
	// Windows-style relative path in the INI (".\ELFIMAGE\Mes.Arc")
	char norm[1024];
	snprintf(norm, sizeof(norm), "%s", config.file.mes.name);
	for (char *p = norm; *p; p++) {
		if (*p == '\\')
			*p = '/';
	}
	const char *n = norm;
	while (n[0] == '.' && n[1] == '/')
		n += 2;
	char *path = path_get_icase(n);
	if (!path)
		return false;
	// Kakyuusei (2008) stores its scripts uncompressed (INI MesType=0)
	unsigned flags = (ai5_target_game == GAME_KAKYUUSEI2008
			|| ai5_target_game == GAME_KAWARAZAKIKE) ? ARCHIVE_RAW : 0;
	struct archive *arc = archive_open(path, flags);
	free(path);
	if (!arc)
		return false;
	unsigned sjis = 0, cp949 = 0;
	for (unsigned i = 0; i < nr_names; i++) {
		struct archive_data *d = archive_get(arc, names[i]);
		if (!d)
			continue;
		for (size_t j = 0; j < d->size; j++) {
			uint8_t b = d->data[j];
			if (b == 0x82 || b == 0x83 || (b >= 0x88 && b <= 0x9f))
				sjis++;
			else if (b >= 0xb0 && b <= 0xc8)
				cp949++;
		}
		archive_data_release(d);
	}
	archive_close(arc);
	NOTICE("script text: %u Shift-JIS / %u CP949 lead bytes", sjis, cp949);
	return cp949 > 100 && cp949 > sjis * 4;
}

static bool hanahebi_text_is_cp949(void)
{
	const char *names[] = { "FAS000.MES", "START.MES", "MAIN.MES" };
	return mes_text_is_cp949(names, ARRAY_SIZE(names));
}

/*
 * YU-NO: one folder can hold the Japanese original (MES/BG.ARC), the English
 * patch (AI5ENG.INI -> zMES/zBG.ARC) and the Korean patch (AI5WIN.INI in
 * UTF-16 -> vMES/vBG.ARC). --game=yuno / yuno-eng / yuno-korean picks one.
 */
static bool yuno_korean_files(void)
{
	char *p = path_get_icase("vMES.ARC");
	free(p);
	return p != NULL;
}

#ifdef __ANDROID__
#include <android/log.h>
// show fatal errors instead of silently closing the app
static void android_error_handler(const char *msg)
{
	__android_log_print(ANDROID_LOG_ERROR, "ai5", "%s", msg);
	SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "AI5 오류", msg, NULL);
}

// The engine prints its warnings and notices with printf (nulib), which go
// nowhere on Android: send stdout / stderr to logcat (tag "ai5"), line by line.
#include <pthread.h>
#include <unistd.h>
static int stdio_pipe[2];

static void *stdio_log_thread(void *arg)
{
	(void)arg;
	char buf[1024];
	size_t len = 0;
	ssize_t r;
	while ((r = read(stdio_pipe[0], buf + len, sizeof(buf) - 1 - len)) > 0) {
		len += r;
		buf[len] = '\0';
		char *start = buf, *nl;
		while ((nl = memchr(start, '\n', buf + len - start))) {
			*nl = '\0';
			if (*start)
				__android_log_write(ANDROID_LOG_INFO, "ai5", start);
			start = nl + 1;
		}
		len = buf + len - start;
		memmove(buf, start, len);
		if (len == sizeof(buf) - 1) {
			buf[len] = '\0';
			__android_log_write(ANDROID_LOG_INFO, "ai5", buf);
			len = 0;
		}
	}
	return NULL;
}

static void android_stdio_to_logcat(void)
{
	static bool done = false; // main() can run again in the same process
	if (done)
		return;
	done = true;
	setvbuf(stdout, NULL, _IOLBF, 0);
	setvbuf(stderr, NULL, _IONBF, 0);
	if (pipe(stdio_pipe))
		return;
	dup2(stdio_pipe[1], STDOUT_FILENO);
	dup2(stdio_pipe[1], STDERR_FILENO);
	pthread_t t;
	if (!pthread_create(&t, NULL, stdio_log_thread, NULL))
		pthread_detach(t);
}

// exit() runs static destructors while SDL's threads are still running,
// which aborts the process; end it right away instead (registered last, so
// it runs first)
static void android_quick_exit(void)
{
	_exit(0);
}
#endif

int main(int argc, char *argv[])
{
#ifdef __ANDROID__
	android_stdio_to_logcat();
	// launcher settings as the engine got them (checked over adb / logcat)
	printf("launcher env: AI5_OPEN_ALL=%s AI5_EXE=%s AI5_STRETCH=%s\n",
			getenv("AI5_OPEN_ALL") ? getenv("AI5_OPEN_ALL") : "(unset)",
			getenv("AI5_EXE") ? getenv("AI5_EXE") : "(unset)",
			getenv("AI5_STRETCH") ? getenv("AI5_STRETCH") : "(unset)");
	sys_error_handler = android_error_handler;
	atexit(android_quick_exit);
#endif
	saved_argc = argc;
	saved_argv = argv;
	if (!getcwd(saved_cwd, PATH_MAX)) {
		WARNING("Failed to get cwd");
		saved_cwd[0] = '\0';
	}

	ai5_target_game = -1;
	bool have_game = false;
	char *ini_name = NULL;
	bool debug = false;

	while (1) {
		static struct option long_options[] = {
			{ "game", required_argument, 0, LOPT_GAME },
			{ "controller-cursor-speed", required_argument, 0, LOPT_CONTROLLER_CURSOR_SPEED },
			{ "controller-dead-zone", required_argument, 0, LOPT_CONTROLLER_DEAD_ZONE },
			{ "controller-disable", no_argument, 0, LOPT_CONTROLLER_DISABLE },
			{ "controller-ui", no_argument, 0, LOPT_CONTROLLER_UI },
			{ "debug", no_argument, 0, LOPT_DEBUG },
			{ "font", required_argument, 0, LOPT_FONT },
			{ "font-face", required_argument, 0, LOPT_FONT_FACE },
			{ "help", no_argument, 0, LOPT_HELP },
			{ "korean", no_argument, 0, LOPT_KOREAN },
			{ "msg-skip-delay", required_argument, 0, LOPT_MSG_SKIP_DELAY },
			{ "no-warp-mouse", no_argument, 0, LOPT_NO_WARP_MOUSE },
			{ "texthook-clipboard", no_argument, 0, LOPT_TEXTHOOK_CLIPBOARD },
			{ "texthook-stdout", no_argument, 0, LOPT_TEXTHOOK_STDOUT },
			{ "transition-speed", required_argument, 0, LOPT_TRANSITION_SPEED },
			{ "version", no_argument, 0, LOPT_VERSION },
			// doukyuusei-specific
			{ "map-no-wallslide", no_argument, 0, LOPT_MAP_NO_WALLSLIDE },
			{0}
		};
		int option_index = 0;
		int c = getopt_long(argc, argv, "hd", long_options, &option_index);
		if (c == -1)
			break;

		switch (c) {
		case 'h':
		case LOPT_HELP:
			usage();
			return 0;
		case LOPT_VERSION:
			NOTICE("AI5-SDL2 version %s", AI5_SDL2_VERSION);
			sys_exit(0);
			break;
		case LOPT_GAME:
			set_game(optarg);
			have_game = true;
			break;
		case LOPT_CONTROLLER_CURSOR_SPEED: {
			char *endptr;
			long i = strtol(optarg, &endptr, 10);
			if (*optarg == '\0' || *endptr != '\0' || i < 0 || i > 128)
				WARNING("Invalid value for --controller-cursor-speed: \"%s\"",
						optarg);
			else
				config.controller.cursor_speed = i;
			break;
		}
		case LOPT_CONTROLLER_DEAD_ZONE: {
			char *endptr;
			float f = strtof(optarg, &endptr);
			if (*optarg == '\0' || *endptr != '\0' || f < 0.0f || f > 1.0f)
				WARNING("Invalid value for --controller-dead-zone: \"%s\"",
						optarg);
			else
				config.controller.dead_zone = f;
			break;
		}
		case LOPT_CONTROLLER_DISABLE:
			config.controller.enabled = false;
			break;
		case LOPT_CONTROLLER_UI:
			config.controller.ui = true;
			break;
		case 'd':
		case LOPT_DEBUG:
			debug = true;
			debug_on_error = true;
			debug_on_F12 = true;
			break;
		case LOPT_FONT:
			config.font_path = strdup(optarg);
			break;
		case LOPT_FONT_FACE:
			config.font_face = atoi(optarg);
			break;
		case LOPT_MSG_SKIP_DELAY:
			config.msg_skip_delay = clamp(0, 5000, atoi(optarg));
			break;
		case LOPT_NO_WARP_MOUSE:
			config.no_warp_mouse = true;
			break;
		case LOPT_TEXTHOOK_CLIPBOARD:
			config.texthook_clipboard = true;
			break;
		case LOPT_TEXTHOOK_STDOUT:
			config.texthook_stdout = true;
			break;
		case LOPT_TRANSITION_SPEED:
			config.transition_speed = clamp(0.0, 10.0, atof(optarg));
			break;
		case LOPT_KOREAN:
			text_encoding = TEXT_ENCODING_CP949;
			break;
		case LOPT_MAP_NO_WALLSLIDE:
			config.map_no_wallslide = true;
			break;
		}
	}
	argc -= optind;
	argv += optind;

	if (argc > 1)
		usage_error("Too many arguments");

	if (argc > 0) {
		ustat s;
		if (stat_utf8(argv[0], &s))
			usage_error("Couldn't read \"%s\": %s", argv[0], strerror(errno));
		if (S_ISDIR(s.st_mode)) {
			// if argv[0] is a directory, chdir to it
			if (chdir(argv[0]))
				ERROR("chdir(\"%s\"): %s", argv[0], strerror(errno));
		} else if (S_ISREG(s.st_mode)) {
			// if argv[0] is a regular file, set as ini filename and chdir
			// to directory
			char *dir = path_dirname(argv[0]);
			char *base = path_basename(argv[0]);
			if (chdir(dir))
				ERROR("chdir(\"%s\"): %s", dir, strerror(errno));
			ini_name = strdup(base);
		} else {
			usage_error("\"%s\" isn't a regular file or directory", argv[0]);
		}
	}

	// get ini filename if not specified
	if (!ini_name && have_game && ai5_target_game == GAME_YUNO) {
		ini_name = path_get_icase(yuno_eng ? "AI5ENG.INI" : "AI5WIN.INI");
	} else if (!ini_name && !have_game && yuno_korean_files()) {
		ini_name = path_get_icase("AI5WIN.INI");
	}
	if (!ini_name && text_encoding_is_cp949()) {
		// Korean translations ship their own INI (used by the loader EXE)
		ini_name = path_get_icase("Isaku98.ini");
		if (!ini_name)
			ini_name = path_get_icase("AIWINK.INI");
		if (!ini_name)	// Doukyuusei 2 Korean translation (HMES.ARC etc.)
			ini_name = path_get_icase("AI5J2K.INI");
	}
	if (!ini_name) {
		// try AI5ENG.INI first (YU-NO Eng TL)
		ini_name = path_get_icase("AI5ENG.INI");
		if (!ini_name)
			ini_name = path_get_icase("AI5WIN.INI");
		if (!ini_name)
			ini_name = path_get_icase("syuusaku.ini");
		if (!ini_name)
			ini_name = path_get_icase("aiwin.ini");
		// Kawarazaki-ke (2003): AI.INI next to AI.exe
		if (!ini_name && path_get_icase("AI.exe") && path_get_icase("gcc.ARC"))
			ini_name = path_get_icase("AI.INI");
		// Kakyuusei (no-CD Korean edition): the INI is in ELFIMAGE/, archive
		// paths in it are relative to the game folder (".\ELFIMAGE\Mes.Arc")
		if (!ini_name)
			ini_name = path_get_icase("ELFIMAGE/AI5WIN.INI");
	}
	if (!ini_name)
		usage_error("Couldn't find AI5WIN.INI (not a game directory?)");

	// parse ini file
	if (ini_parse(ini_name, cfg_handler, &config) < 0)
		sys_error("Failed to read INI file \"%s\"\n", ini_name);

	// handle ini without title
	if (!config.title) {
		// path_get_icase() below reuses path_basename()'s buffer: copy the name
		char name[PATH_MAX];
		snprintf(name, sizeof(name), "%s", path_basename(ini_name));
		// FIXME: other games probably use aiwin.ini
		char *hh2d = NULL;
		if (!strcasecmp(name, "syuusaku.ini") || !strcasecmp(name, "aiwin.ini")) {
			config.title = string_new("臭作");
		} else if ((hh2d = path_get_icase("HH2D.exe"))) {
			free(hh2d);
			config.title = string_new("花と蛇");
		} else if (!strcasecmp(name, "AI.INI")) {
			config.title = string_new("河原崎家の一族");
		} else if (have_game) {
			config.title = string_new(ai5_games[ai5_target_game].description);
		} else {
			usage_error("Unable to detect game, and --game option not given.");
		}
	}

	// parse ai5-sdl2 ini file
	char *our_ini_name = path_get_icase("AI5SDL2.INI");
	if (our_ini_name) {
		if (ini_parse(our_ini_name, cfg_handler, &config) < 0)
			sys_error("Failed to read INI file \"%s\"\n", our_ini_name);
		free(our_ini_name);
	}

	// controller settings from the environment (Android launcher)
	controller_env_apply();

	// Korean translation: message archive with .KOR extension
	if (config.file.mes.arc && config.file.mes.name) {
		const char *ext = file_extension(config.file.mes.name);
		if (ext && !strcasecmp(ext, "KOR"))
			text_encoding = TEXT_ENCODING_CP949;
	}

	string exe_name = file_replace_extension(ini_name, "EXE");
	config.exe_path = path_get_icase(exe_name);
	string_free(exe_name);
	// INI may not be named after the EXE (e.g. Isaku98.ini)
	if (!config.exe_path)
		config.exe_path = path_get_icase("AI5WIN.EXE");
	free(ini_name);

	if (!have_game && !set_game_from_config()) {
		usage();
		puts("");
		puts("Valid game names are:");
		for (unsigned i = 0; i < ARRAY_SIZE(ai5_games); i++) {
			printf("    %-11s - %s\n", ai5_games[i].name, ai5_games[i].description);
		}
		printf("    %-11s - %s\n", "yuno-eng", "English translation of YU-NO");
		puts("");
		sys_error("Error: No game specified");
	}

	if (!config.start_mes)
		config.start_mes = string_new("START.MES");
#define DEFAULT_NAME(f, n) if (f.arc && !f.name) { f.name = string_new(n); }
	DEFAULT_NAME(config.file.bg, "BG.ARC");
	DEFAULT_NAME(config.file.mes, "MES.ARC");
	DEFAULT_NAME(config.file.bgm, "BGM.ARC");
	DEFAULT_NAME(config.file.voice, "VOICE.ARC");
	DEFAULT_NAME(config.file.effect, "BGM.ARC");
	DEFAULT_NAME(config.file.data, "DATA.ARC");
	DEFAULT_NAME(config.file.priv, "PRIV.ARC");
#undef DEFAULT_NAME

	// Hana to Hebi Korean patch: detect it from the script text
	if (ai5_target_game == GAME_HANAHEBI && !text_encoding_is_cp949()
			&& hanahebi_text_is_cp949()) {
		NOTICE("Korean patch detected: using Korean mode");
		text_encoding = TEXT_ENCODING_CP949;
	}

	// Doukyuusei Korean patch (it rewrites AI5WIN.EXE and the archives in place,
	// no marker file): detect it from the script text as well
	if (ai5_target_game == GAME_DOUKYUUSEI && !text_encoding_is_cp949()) {
		const char *names[] = { "START.MES", "MAIN.MES", "DEFMAIN.MES" };
		if (mes_text_is_cp949(names, ARRAY_SIZE(names))) {
			NOTICE("Korean patch detected: using Korean mode");
			text_encoding = TEXT_ENCODING_CP949;
		}
	}

	// Kakyuusei (2008) Korean patch: script text in CP949, no marker file
	if (ai5_target_game == GAME_KAKYUUSEI2008 && !text_encoding_is_cp949()) {
		const char *names[] = { "SCENE_A01.MES", "01M.MES", "A_TALK.MES" };
		if (mes_text_is_cp949(names, ARRAY_SIZE(names))) {
			NOTICE("Korean patch detected: using Korean mode");
			text_encoding = TEXT_ENCODING_CP949;
		}
	}

	// Kawarazaki-ke Korean patch: script text in CP949, no marker file
	if (ai5_target_game == GAME_KAWARAZAKIKE && !text_encoding_is_cp949()) {
		const char *names[] = { "S1.MES", "S2.MES", "S3.MES" };
		if (mes_text_is_cp949(names, ARRAY_SIZE(names))) {
			NOTICE("Korean patch detected: using Korean mode");
			text_encoding = TEXT_ENCODING_CP949;
		}
	}

	if (ai5_target_game == GAME_YUNO && !yuno_eng) {
		const char *mes = config.file.mes.name;
		bool v_arc = mes && (mes[0] == 'v' || mes[0] == 'V');
		if (have_game && !text_encoding_is_cp949() && v_arc) {
			// Japanese requested in a Korean-patched folder: original archives
			char *m = path_get_icase("MES.ARC"), *b = path_get_icase("BG.ARC");
			if (m && b) {
				string_free(config.file.mes.name);
				string_free(config.file.bg.name);
				config.file.mes.name = string_new("MES.ARC");
				config.file.bg.name = string_new("BG.ARC");
			}
			free(m);
			free(b);
		} else if (!have_game && !text_encoding_is_cp949()) {
			const char *names[] = { "START.MES", "01.MES" };
			if (mes_text_is_cp949(names, ARRAY_SIZE(names))) {
				NOTICE("Korean patch detected: using Korean mode");
				text_encoding = TEXT_ENCODING_CP949;
			}
		}
	}

	// Nonomura Byouin Korean patch: Hangul drawn for kanji codes (NonoKR.dll)
	if (ai5_target_game == GAME_NONOMURA) {
		char *dll = path_get_icase("NonoKR.dll");
		if (dll && !sjis_remap_load_nonokr(dll))
			WARNING("NonoKR.dll: character table not found");
		free(dll);
	}

	// the executable chosen in the launcher (AI5_EXE): YU-NO plays the Saturn
	// voices only as one of the *_VOICE.exe versions
	const char *exe_env = getenv("AI5_EXE");
	if (ai5_target_game == GAME_YUNO && exe_env && *exe_env) {
		yuno_voice_off = true;
		for (const char *p = exe_env; *p; p++) {
			if (!strncasecmp(p, "_voice", 6))
				yuno_voice_off = false;
		}
		NOTICE("executable %s: voices %s", exe_env, yuno_voice_off ? "off" : "on");
	}

	mes_text_cp949 = text_encoding_is_cp949();

	// intitialize subsystems
	srand(time(NULL));
	asset_init();
	game->mem_init();
	gfx_init(config.title);
	gfx_text_init(config.font_path, config.font_face);
	input_init();
	cursor_init(config.exe_path);
	gfx_set_icon();
	audio_init();
	vm_init();

	if (game->init)
		game->init();

	// execute start mes file
	vm_load_mes(config.start_mes);
	if (debug)
		dbg_repl();
	game->vm.exec();
	while (vm_resume_pop())
		game->vm.exec();
	return 0;
}
