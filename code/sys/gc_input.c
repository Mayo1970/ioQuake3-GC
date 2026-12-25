/*
===========================================================================
Copyright (C) 1999-2005 Id Software, Inc.

This file is part of Quake III Arena source code.

Quake III Arena source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

Quake III Arena source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Quake III Arena source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/

#include <gccore.h>
#include <ogc/pad.h>
#include <string.h>

/* libogc COLOR_* clash with the q_shared color escapes. */
#undef COLOR_BLACK
#undef COLOR_RED
#undef COLOR_GREEN
#undef COLOR_YELLOW
#undef COLOR_BLUE
#undef COLOR_WHITE

#include "../qcommon/q_shared.h"
#include "../qcommon/qcommon.h"
#include "../client/keys.h"
#ifdef GC_CLASSIC
/* client.h cannot be included here: it clashes with keys.h. */
extern cvar_t *j_forward, *j_side, *j_pitch, *j_yaw;
extern cvar_t *j_forward_axis, *j_side_axis, *j_pitch_axis, *j_yaw_axis;
#endif

extern int Key_GetCatcher( void );

#define GC_STICK_DEADZONE		20
#define GC_STICK_MAX			100
#define GC_CSTICK_DEADZONE		50
#define GC_CSTICK_MAX			85
#define GC_AXIS_SCALE			258
#define GC_TRIGGER_THRESHOLD	100
#define GC_MENU_CURSOR_SPEED	6.0f
#define GC_UNPLUG_SCANS			10

#define GC_AXIS_SIDE			0
#define GC_AXIS_FORWARD			1
#define GC_AXIS_PITCH			3
#define GC_AXIS_YAW				4
#define GC_AXIS_COUNT			5

#define GC_SYNTH_LTRIG			0x40000000u
#define GC_SYNTH_RTRIG			0x80000000u

#ifdef GC_CLASSIC
/* The Dreamcast menus read the gamepad keys, not the joystick keys. */
#define GC_KEY_A				K_PAD0_A
#define GC_KEY_B				K_PAD0_B
#define GC_KEY_X				K_PAD0_X
#define GC_KEY_Y				K_PAD0_Y
#define GC_KEY_Z				K_PAD0_RIGHTSHOULDER
#define GC_KEY_START			K_PAD0_START
#define GC_KEY_L				K_PAD0_LEFTTRIGGER
#define GC_KEY_R				K_PAD0_RIGHTTRIGGER
#define GC_KEY_UP				K_PAD0_DPAD_UP
#define GC_KEY_DOWN				K_PAD0_DPAD_DOWN
#define GC_KEY_LEFT				K_PAD0_DPAD_LEFT
#define GC_KEY_RIGHT			K_PAD0_DPAD_RIGHT
#define GC_STICK_KEY_LEVEL		50
#define GC_STICK_KEY_RELEASE	35
#else
#define GC_KEY_A				K_JOY1
#define GC_KEY_B				K_JOY2
#define GC_KEY_X				K_JOY3
#define GC_KEY_Y				K_JOY4
#define GC_KEY_Z				K_JOY5
#define GC_KEY_START			K_JOY6
#define GC_KEY_L				K_JOY7
#define GC_KEY_R				K_JOY8
#define GC_KEY_UP				K_UPARROW
#define GC_KEY_DOWN				K_DOWNARROW
#define GC_KEY_LEFT				K_LEFTARROW
#define GC_KEY_RIGHT			K_RIGHTARROW
#endif

typedef enum {
	GC_MODE_GAME,
	GC_MODE_MENU,
	GC_MODE_CONSOLE,
	GC_MODE_MESSAGE
} gc_mode_t;

#ifdef USE_SPLITSCREEN
#define GC_MAX_PADS		PAD_CHANMAX
#define GC_PadKey( key )	( (key) >= K_PAD0_A && (key) <= K_PAD0_TOUCHPAD ? PAD_KEY( key, (int)( s_pad - s_pads ) ) : (key) )
#define GC_PadAxis( axis )	( (axis) + (int)( s_pad - s_pads ) * MAX_JOYSTICK_AXIS )
#else
#define GC_MAX_PADS		1
#define GC_PadKey( key )	(key)
#define GC_PadAxis( axis )	(axis)
#endif

typedef struct {
	int			chan;
	qboolean	key_held[MAX_KEYS];
	gc_mode_t	mode;
	qboolean	mode_valid;
	u32			suppress;
	short		old_axis[GC_AXIS_COUNT];
	qboolean	combo_hold, aim_combo_held;
	qboolean	latch_a, latch_y, latch_start;
	qboolean	prev_a, prev_y, prev_start;
} gc_pad_t;

static gc_pad_t	s_pads[GC_MAX_PADS];
static gc_pad_t	*s_pad = s_pads;	/* the pad that the functions below work on */
static qboolean	s_connected[PAD_CHANMAX];
static int		s_unplug_scans[PAD_CHANMAX];
static float	s_accum_x, s_accum_y, s_accum_cx, s_accum_cy;
static qboolean	s_raw;
static qboolean	s_raw_used;

static void InjectKey( int q3key, qboolean down )
{
	if ( q3key < 0 || q3key >= MAX_KEYS ) {
		return;
	}
	if ( s_pad->key_held[q3key] == down ) {
		return;
	}
	s_pad->key_held[q3key] = down;
	Com_QueueEvent( 0, SE_KEY, GC_PadKey( q3key ), down, 0, NULL );
}

static void ReleaseAll( void )
{
	int i;

	for ( i = 0; i < MAX_KEYS; i++ ) {
		if ( s_pad->key_held[i] ) {
			s_pad->key_held[i] = qfalse;
			Com_QueueEvent( 0, SE_KEY, GC_PadKey( i ), qfalse, 0, NULL );
		}
	}

	Com_QueueEvent( 0, SE_JOYSTICK_AXIS, GC_PadAxis( GC_AXIS_SIDE ), 0, 0, NULL );
	Com_QueueEvent( 0, SE_JOYSTICK_AXIS, GC_PadAxis( GC_AXIS_FORWARD ), 0, 0, NULL );
	Com_QueueEvent( 0, SE_JOYSTICK_AXIS, GC_PadAxis( GC_AXIS_PITCH ), 0, 0, NULL );
	Com_QueueEvent( 0, SE_JOYSTICK_AXIS, GC_PadAxis( GC_AXIS_YAW ), 0, 0, NULL );
	memset( s_pad->old_axis, 0, sizeof( s_pad->old_axis ) );

	s_accum_x = s_accum_y = s_accum_cx = s_accum_cy = 0.0f;
	s_pad->suppress = 0;
	s_raw = qfalse;
	s_raw_used = qtrue;
	s_pad->combo_hold = qfalse;
	s_pad->latch_a = s_pad->latch_y = s_pad->latch_start = qfalse;
	s_pad->prev_a = s_pad->prev_y = s_pad->prev_start = qfalse;
}

static u32 GC_ReadMask( int chan )
{
	u32 mask = PAD_ButtonsHeld( chan );

	if ( PAD_TriggerL( chan ) > GC_TRIGGER_THRESHOLD ) {
		mask |= GC_SYNTH_LTRIG;
	}
	if ( PAD_TriggerR( chan ) > GC_TRIGGER_THRESHOLD ) {
		mask |= GC_SYNTH_RTRIG;
	}
	return mask;
}

#ifndef GC_CLASSIC
static short GC_FilterAxis( s8 raw, int deadzone )
{
	int v = (int)raw;

	if ( v > -deadzone && v < deadzone ) {
		return 0;
	}
	if ( v > 127 ) {
		v = 127;
	}
	if ( v < -127 ) {
		v = -127;
	}
	return (short)( v * GC_AXIS_SCALE );
}
#endif

static void GC_SetAxis( int axis, short value )
{
	if ( s_pad->old_axis[axis] != value ) {
		Com_QueueEvent( 0, SE_JOYSTICK_AXIS, GC_PadAxis( axis ), value, 0, NULL );
		s_pad->old_axis[axis] = value;
	}
}

#ifdef GC_CLASSIC
/* A stick direction with a move or look command drives that axis; qfalse = send it as a key. */
static qboolean GC_AnalogBind( int key, int amount, int *axes )
{
	const struct { const char *command; cvar_t *axis, *scale; int sign; } analog[] = {
		{ "+forward", j_forward_axis, j_forward, 1 }, { "+back", j_forward_axis, j_forward, -1 },
		{ "+moveright", j_side_axis, j_side, 1 }, { "+moveleft", j_side_axis, j_side, -1 },
		{ "+lookdown", j_pitch_axis, j_pitch, 1 }, { "+lookup", j_pitch_axis, j_pitch, -1 },
		{ "+left", j_yaw_axis, j_yaw, 1 }, { "+right", j_yaw_axis, j_yaw, -1 }
	};
	const char *bind = Key_GetBinding( GC_PadKey( key ) );
	int i;

	for ( i = 0; bind && i < (int)ARRAY_LEN( analog ); i++ ) {
		/* The menus can bind any axis, but s_pad->old_axis holds only the ones of this pad. */
		if ( !Q_stricmp( bind, analog[i].command ) && analog[i].axis->integer < GC_AXIS_COUNT ) {
			axes[analog[i].axis->integer] += amount * analog[i].sign * ( analog[i].scale->value < 0.0f ? -1 : 1 );
			return qtrue;
		}
	}
	return qfalse;
}

/* Ramps from 0 at the edge of the dead zone to 100 at full range. */
static int GC_StickPercent( int raw, int deadzone, int max )
{
	int size = abs( raw );

	if ( size <= deadzone ) {
		return 0;
	}
	size = ( size - deadzone ) * 100 / ( max - deadzone );
	if ( size > 100 ) {
		size = 100;
	}
	return raw < 0 ? -size : size;
}

static void GC_ClassicSticks( int chan, qboolean inGame )
{
	const struct { int value, negKey, posKey; } sticks[] = {
		{ GC_StickPercent( PAD_StickX( chan ), GC_STICK_DEADZONE, GC_STICK_MAX ), K_PAD0_LEFTSTICK_LEFT, K_PAD0_LEFTSTICK_RIGHT },
		{ GC_StickPercent( -PAD_StickY( chan ), GC_STICK_DEADZONE, GC_STICK_MAX ), K_PAD0_LEFTSTICK_UP, K_PAD0_LEFTSTICK_DOWN },
		{ GC_StickPercent( PAD_SubStickX( chan ), GC_STICK_DEADZONE, GC_CSTICK_MAX ), K_PAD0_RIGHTSTICK_LEFT, K_PAD0_RIGHTSTICK_RIGHT },
		{ GC_StickPercent( -PAD_SubStickY( chan ), GC_STICK_DEADZONE, GC_CSTICK_MAX ), K_PAD0_RIGHTSTICK_UP, K_PAD0_RIGHTSTICK_DOWN }
	};
	int axes[GC_AXIS_COUNT] = { 0 };
	int i;

	for ( i = 0; i < (int)ARRAY_LEN( sticks ); i++ ) {
		int amount = abs( sticks[i].value );
		int key = sticks[i].value < 0 ? sticks[i].negKey : sticks[i].posKey;

		InjectKey( key == sticks[i].posKey ? sticks[i].negKey : sticks[i].posKey, qfalse );
		if ( amount && inGame && GC_AnalogBind( key, amount, axes ) ) {
			amount = 0;
		}
		InjectKey( key, amount > ( s_pad->key_held[key] ? GC_STICK_KEY_RELEASE : GC_STICK_KEY_LEVEL ) ? qtrue : qfalse );
	}

	for ( i = 0; i < GC_AXIS_COUNT; i++ ) {
		int value = axes[i] * 32767 / 100;

		/* A map change clears the axes in the engine, so a held stick is sent every frame. */
		if ( value ) {
			s_pad->old_axis[i] = 0;
		}
		GC_SetAxis( i, (short)( value > 32767 ? 32767 : value < -32767 ? -32767 : value ) );
	}
}
#else
static void GC_InjectCursorStick( s8 x, s8 y, int max, int deadzone,
	float *ax, float *ay )
{
	int ix = x;
	int iy = y;
	int out_x, out_y;

	if ( ix > -deadzone && ix < deadzone ) {
		ix = 0;
	}
	if ( iy > -deadzone && iy < deadzone ) {
		iy = 0;
	}
	if ( ix == 0 && iy == 0 ) {
		*ax = *ay = 0.0f;
		return;
	}

	if ( ix > max ) {
		ix = max;
	}
	if ( ix < -max ) {
		ix = -max;
	}
	if ( iy > max ) {
		iy = max;
	}
	if ( iy < -max ) {
		iy = -max;
	}

	*ax += ( (float)ix / (float)max ) * GC_MENU_CURSOR_SPEED;
	*ay += ( (float)iy / (float)max ) * GC_MENU_CURSOR_SPEED;

	out_x = (int)*ax;
	out_y = (int)*ay;
	*ax -= (float)out_x;
	*ay -= (float)out_y;

	if ( out_x != 0 || out_y != 0 ) {
		Com_QueueEvent( 0, SE_MOUSE, out_x, -out_y, 0, NULL );
	}
}

#endif

static qboolean GC_AimAssistCombo( qboolean left, qboolean right )
{
	static int last_mode = 1;
	int mode;

	if ( s_pad->aim_combo_held ) {
		if ( !left && !right ) {
			s_pad->aim_combo_held = qfalse;
		}
		return s_pad->aim_combo_held;
	}
	if ( !left || !right ) {
		return qfalse;
	}

	mode = (int)Cvar_VariableValue( "cl_aimAssist" );
	if ( mode > 0 ) {
		last_mode = mode;
		Cvar_Set( "cl_aimAssist", "0" );
		Com_Printf( "DISABLED AIM ASSIST\n" );
	} else {
		Cvar_Set( "cl_aimAssist", va( "%d", last_mode ) );
		Com_Printf( "ENABLED AIM ASSIST\n" );
	}
	s_pad->aim_combo_held = qtrue;
	return qtrue;
}

static void GC_GameFrame( int chan, u32 eff )
{
	qboolean z = ( eff & PAD_TRIGGER_Z ) ? qtrue : qfalse;
	qboolean a = ( eff & PAD_BUTTON_A ) ? qtrue : qfalse;
	qboolean y = ( eff & PAD_BUTTON_Y ) ? qtrue : qfalse;
	qboolean start = ( eff & PAD_BUTTON_START ) ? qtrue : qfalse;
	qboolean a_press = ( a && !s_pad->prev_a ) ? qtrue : qfalse;
	qboolean y_press = ( y && !s_pad->prev_y ) ? qtrue : qfalse;
	qboolean start_press = ( start && !s_pad->prev_start ) ? qtrue : qfalse;
#ifndef GC_CLASSIC
	char *start_bind;
	int start_key;
#endif

	/* Combos need a press that starts while Z is already held. */
	if ( !z ) {
		s_pad->combo_hold = qfalse;
	} else if ( a_press || y_press || start_press ) {
		if ( a_press ) {
			Cbuf_AddText( "messagemode\n" );
			s_pad->latch_a = qtrue;
		} else if ( y_press ) {
			Cbuf_AddText( "toggleconsole\n" );
			s_pad->latch_y = qtrue;
		} else {
			Cbuf_AddText( "quit\n" );
			s_pad->latch_start = qtrue;
		}
		s_pad->combo_hold = qtrue;
	}

	if ( !a ) {
		s_pad->latch_a = qfalse;
	}
	if ( !y ) {
		s_pad->latch_y = qfalse;
	}
	if ( !start ) {
		s_pad->latch_start = qfalse;
	}

	InjectKey( GC_KEY_A, ( a && !s_pad->latch_a ) ? qtrue : qfalse );
	InjectKey( GC_KEY_B, ( eff & PAD_BUTTON_B ) ? qtrue : qfalse );
	InjectKey( GC_KEY_X, ( eff & PAD_BUTTON_X ) ? qtrue : qfalse );
	InjectKey( GC_KEY_Y, ( y && !s_pad->latch_y ) ? qtrue : qfalse );
	InjectKey( GC_KEY_Z, ( z && !s_pad->combo_hold ) ? qtrue : qfalse );

#ifdef GC_CLASSIC
	/* Without a command on START, the engine opens the in-game menu. */
	InjectKey( GC_KEY_START, ( start && !s_pad->latch_start ) ? qtrue : qfalse );
#else
	/* Unbound Start falls back to Escape so it can still leave menus. */
	start_bind = Key_GetBinding( K_JOY6 );
	start_key = ( start_bind && start_bind[0] ) ? K_JOY6 : K_ESCAPE;
	InjectKey( start_key, ( start && !s_pad->latch_start ) ? qtrue : qfalse );
#endif

	{
		qboolean left = ( eff & ( PAD_TRIGGER_L | GC_SYNTH_LTRIG ) ) ? qtrue : qfalse;
		qboolean right = ( eff & ( PAD_TRIGGER_R | GC_SYNTH_RTRIG ) ) ? qtrue : qfalse;

		if ( GC_AimAssistCombo( left, right ) ) {
			left = right = qfalse;
		}
		InjectKey( GC_KEY_L, left );
		InjectKey( GC_KEY_R, right );
	}

	InjectKey( GC_KEY_UP, ( eff & PAD_BUTTON_UP ) ? qtrue : qfalse );
	InjectKey( GC_KEY_DOWN, ( eff & PAD_BUTTON_DOWN ) ? qtrue : qfalse );
	InjectKey( GC_KEY_LEFT, ( eff & PAD_BUTTON_LEFT ) ? qtrue : qfalse );
	InjectKey( GC_KEY_RIGHT, ( eff & PAD_BUTTON_RIGHT ) ? qtrue : qfalse );

#ifdef GC_CLASSIC
	GC_ClassicSticks( chan, qtrue );
#else
	GC_SetAxis( GC_AXIS_SIDE,
		GC_FilterAxis( PAD_StickX( chan ), GC_STICK_DEADZONE ) );
	GC_SetAxis( GC_AXIS_FORWARD,
		(short)-GC_FilterAxis( PAD_StickY( chan ), GC_STICK_DEADZONE ) );
	GC_SetAxis( GC_AXIS_YAW,
		GC_FilterAxis( PAD_SubStickX( chan ), GC_CSTICK_DEADZONE ) );
	GC_SetAxis( GC_AXIS_PITCH,
		(short)-GC_FilterAxis( PAD_SubStickY( chan ), GC_CSTICK_DEADZONE ) );
#endif

	s_pad->prev_a = a;
	s_pad->prev_y = y;
	s_pad->prev_start = start;
}

static void GC_ConsoleFrame( u32 eff )
{
	qboolean z = ( eff & PAD_TRIGGER_Z ) ? qtrue : qfalse;
	qboolean y = ( eff & PAD_BUTTON_Y ) ? qtrue : qfalse;
	qboolean start = ( eff & PAD_BUTTON_START ) ? qtrue : qfalse;
	qboolean y_press = ( y && !s_pad->prev_y ) ? qtrue : qfalse;
	qboolean start_press = ( start && !s_pad->prev_start ) ? qtrue : qfalse;

	if ( z && y_press ) {
		Cbuf_AddText( "toggleconsole\n" );
		s_pad->latch_y = qtrue;
	}
	if ( z && start_press ) {
		Cbuf_AddText( "quit\n" );
		s_pad->latch_start = qtrue;
	}

	if ( !y ) {
		s_pad->latch_y = qfalse;
	}
	if ( !start ) {
		s_pad->latch_start = qfalse;
	}

	InjectKey( K_ENTER, ( eff & PAD_BUTTON_A ) ? qtrue : qfalse );
	InjectKey( K_ESCAPE, ( ( eff & PAD_BUTTON_B ) ||
		( start && !s_pad->latch_start ) ) ? qtrue : qfalse );

	InjectKey( K_UPARROW, ( eff & PAD_BUTTON_UP ) ? qtrue : qfalse );
	InjectKey( K_DOWNARROW, ( eff & PAD_BUTTON_DOWN ) ? qtrue : qfalse );
	InjectKey( K_LEFTARROW, ( eff & PAD_BUTTON_LEFT ) ? qtrue : qfalse );
	InjectKey( K_RIGHTARROW, ( eff & PAD_BUTTON_RIGHT ) ? qtrue : qfalse );

	s_pad->prev_y = y;
	s_pad->prev_start = start;
}

static void GC_MessageFrame( u32 eff )
{
	InjectKey( K_ENTER, ( eff & PAD_BUTTON_A ) ? qtrue : qfalse );
	InjectKey( K_ESCAPE,
		( eff & ( PAD_BUTTON_B | PAD_BUTTON_START ) ) ? qtrue : qfalse );

	InjectKey( K_UPARROW, ( eff & PAD_BUTTON_UP ) ? qtrue : qfalse );
	InjectKey( K_DOWNARROW, ( eff & PAD_BUTTON_DOWN ) ? qtrue : qfalse );
	InjectKey( K_LEFTARROW, ( eff & PAD_BUTTON_LEFT ) ? qtrue : qfalse );
	InjectKey( K_RIGHTARROW, ( eff & PAD_BUTTON_RIGHT ) ? qtrue : qfalse );
}

#ifdef GC_CLASSIC
static void GC_MenuFrame( int chan, u32 raw )
{
	u32 eff = raw & ~s_pad->suppress;

	InjectKey( GC_KEY_A, ( eff & PAD_BUTTON_A ) ? qtrue : qfalse );
	InjectKey( GC_KEY_B, ( eff & PAD_BUTTON_B ) ? qtrue : qfalse );
	InjectKey( GC_KEY_X, ( eff & PAD_BUTTON_X ) ? qtrue : qfalse );
	InjectKey( GC_KEY_Y, ( eff & PAD_BUTTON_Y ) ? qtrue : qfalse );
	InjectKey( GC_KEY_Z, ( eff & PAD_TRIGGER_Z ) ? qtrue : qfalse );
	InjectKey( GC_KEY_START, ( eff & PAD_BUTTON_START ) ? qtrue : qfalse );
	InjectKey( GC_KEY_L, ( eff & ( PAD_TRIGGER_L | GC_SYNTH_LTRIG ) ) ? qtrue : qfalse );
	InjectKey( GC_KEY_R, ( eff & ( PAD_TRIGGER_R | GC_SYNTH_RTRIG ) ) ? qtrue : qfalse );
	InjectKey( GC_KEY_UP, ( eff & PAD_BUTTON_UP ) ? qtrue : qfalse );
	InjectKey( GC_KEY_DOWN, ( eff & PAD_BUTTON_DOWN ) ? qtrue : qfalse );
	InjectKey( GC_KEY_LEFT, ( eff & PAD_BUTTON_LEFT ) ? qtrue : qfalse );
	InjectKey( GC_KEY_RIGHT, ( eff & PAD_BUTTON_RIGHT ) ? qtrue : qfalse );
	GC_ClassicSticks( chan, qfalse );
}
#else
static void GC_MenuFrame( int chan, u32 raw )
{
	u32 eff = raw & ~s_pad->suppress;
	qboolean z = ( eff & PAD_TRIGGER_Z ) ? qtrue : qfalse;

	/* Raw bind layer: Z held emits game JOY codes for the Controls screen. */
	if ( !s_raw && z ) {
		ReleaseAll();
		s_raw = qtrue;
		s_raw_used = qfalse;
		eff = raw;
	} else if ( s_raw && !z ) {
		qboolean tap = s_raw_used ? qfalse : qtrue;

		ReleaseAll();
		s_raw = qfalse;
		s_pad->suppress = raw & ~(u32)PAD_TRIGGER_Z;
		eff = raw & ~s_pad->suppress;
		if ( tap ) {
			/* Bind grabbers act on key-down; the immediate up keeps key_held honest. */
			InjectKey( K_JOY5, qtrue );
			InjectKey( K_JOY5, qfalse );
		}
	}

	if ( s_raw ) {
		InjectKey( K_JOY1, ( eff & PAD_BUTTON_A ) ? qtrue : qfalse );
		InjectKey( K_JOY2, ( eff & PAD_BUTTON_B ) ? qtrue : qfalse );
		InjectKey( K_JOY3, ( eff & PAD_BUTTON_X ) ? qtrue : qfalse );
		InjectKey( K_JOY4, ( eff & PAD_BUTTON_Y ) ? qtrue : qfalse );
		InjectKey( K_JOY6, ( eff & PAD_BUTTON_START ) ? qtrue : qfalse );
		InjectKey( K_JOY7, ( eff & ( PAD_TRIGGER_L | GC_SYNTH_LTRIG ) ) ? qtrue : qfalse );
		InjectKey( K_JOY8, ( eff & ( PAD_TRIGGER_R | GC_SYNTH_RTRIG ) ) ? qtrue : qfalse );

		if ( eff & ( PAD_BUTTON_A | PAD_BUTTON_B | PAD_BUTTON_X | PAD_BUTTON_Y |
			PAD_BUTTON_START | PAD_TRIGGER_L | PAD_TRIGGER_R |
			GC_SYNTH_LTRIG | GC_SYNTH_RTRIG | PAD_BUTTON_UP |
			PAD_BUTTON_DOWN | PAD_BUTTON_LEFT | PAD_BUTTON_RIGHT ) ) {
			s_raw_used = qtrue;
		}
	} else {
		InjectKey( K_ENTER, ( eff & PAD_BUTTON_A ) ? qtrue : qfalse );
		InjectKey( K_ESCAPE,
			( eff & ( PAD_BUTTON_B | PAD_BUTTON_START ) ) ? qtrue : qfalse );
	}

	InjectKey( K_UPARROW, ( eff & PAD_BUTTON_UP ) ? qtrue : qfalse );
	InjectKey( K_DOWNARROW, ( eff & PAD_BUTTON_DOWN ) ? qtrue : qfalse );
	InjectKey( K_LEFTARROW, ( eff & PAD_BUTTON_LEFT ) ? qtrue : qfalse );
	InjectKey( K_RIGHTARROW, ( eff & PAD_BUTTON_RIGHT ) ? qtrue : qfalse );

	GC_InjectCursorStick( PAD_StickX( chan ), PAD_StickY( chan ),
		GC_STICK_MAX, GC_STICK_DEADZONE, &s_accum_x, &s_accum_y );
	GC_InjectCursorStick( PAD_SubStickX( chan ), PAD_SubStickY( chan ),
		GC_CSTICK_MAX, GC_CSTICK_DEADZONE, &s_accum_cx, &s_accum_cy );
}
#endif

static gc_mode_t GC_CurrentMode( void )
{
	int catcher = Key_GetCatcher();

	if ( catcher & KEYCATCH_CONSOLE ) {
		return GC_MODE_CONSOLE;
	}
	if ( catcher & KEYCATCH_UI ) {
		return GC_MODE_MENU;
	}
	if ( catcher & KEYCATCH_MESSAGE ) {
		return GC_MODE_MESSAGE;
	}
	return GC_MODE_GAME;
}

void IN_Init( void )
{
	static const struct {
		int key;
		const char *cmd;
	} default_binds[] = {
#ifdef GC_CLASSIC
		{ K_PAD0_LEFTSTICK_UP, "+forward" }, { K_PAD0_LEFTSTICK_DOWN, "+back" },
		{ K_PAD0_LEFTSTICK_LEFT, "+moveleft" }, { K_PAD0_LEFTSTICK_RIGHT, "+moveright" },
		{ K_PAD0_RIGHTSTICK_UP, "+lookup" }, { K_PAD0_RIGHTSTICK_DOWN, "+lookdown" },
		{ K_PAD0_RIGHTSTICK_LEFT, "+left" }, { K_PAD0_RIGHTSTICK_RIGHT, "+right" },
		{ K_PAD0_A, "+moveup" }, { K_PAD0_B, "+movedown" },
		{ K_PAD0_X, "weapnext" }, { K_PAD0_Y, "weapprev" },
		{ K_PAD0_RIGHTSHOULDER, "+button2" }, { K_PAD0_LEFTTRIGGER, "+zoom" },
		{ K_PAD0_RIGHTTRIGGER, "+attack" }, { K_PAD0_DPAD_UP, "+scores" },
		{ K_PAD0_DPAD_LEFT, "+moveleft" }, { K_PAD0_DPAD_RIGHT, "+moveright" }
#else
		{ K_JOY1, "+moveup" },
		{ K_JOY2, "+movedown" },
		{ K_JOY3, "weapnext" },
		{ K_JOY4, "weapprev" },
		{ K_JOY5, "+scores" },
		{ K_JOY6, "togglemenu" },
		{ K_JOY7, "+zoom" },
		{ K_JOY8, "+attack" }
#endif
	};
	int i;
#ifdef GC_CLASSIC
	qboolean bound = qfalse;

	/* The menu can clear a key, so the defaults apply only when no pad key has a command. */
	for ( i = K_PAD0_A; i <= K_PAD0_TOUCHPAD; i++ ) {
		char *bind = Key_GetBinding( i );

		if ( bind && bind[0] ) {
			bound = qtrue;
		}
	}
#endif

	memset( s_pads, 0, sizeof( s_pads ) );
	for ( i = 0; i < GC_MAX_PADS; i++ ) {
		s_pads[i].chan = -1;
	}
	memset( s_connected, 0, sizeof( s_connected ) );
	memset( s_unplug_scans, 0, sizeof( s_unplug_scans ) );
	s_accum_x = s_accum_y = s_accum_cx = s_accum_cy = 0.0f;
	s_raw = qfalse;
	s_raw_used = qtrue;

	for ( i = 0; i < (int)( sizeof( default_binds ) / sizeof( default_binds[0] ) ); i++ ) {
		char *bind = Key_GetBinding( default_binds[i].key );

#ifdef GC_CLASSIC
		if ( bound ) {
			break;
		}
#endif
		if ( !bind || !bind[0] ) {
			Key_SetBinding( default_binds[i].key, default_binds[i].cmd );
		}
	}

#ifndef GC_CLASSIC
	Cvar_Set( "j_pitch", "0.002" );
	Cvar_Set( "j_yaw", "-0.002" );
#endif

	Com_Printf( "GC pad: input ready\n" );
}

/* Gives each connected channel a pad number. */
static void GC_AssignPads( u32 scan )
{
	int target[GC_MAX_PADS];
	int chan, i, count = 0;
	qboolean keep = qtrue;

	for ( chan = 0; chan < PAD_CHANMAX; chan++ ) {
		if ( scan & ( 1u << chan ) ) {
			s_connected[chan] = qtrue;
			s_unplug_scans[chan] = 0;
		} else if ( s_connected[chan] && ++s_unplug_scans[chan] >= GC_UNPLUG_SCANS ) {
			/* Debounce the scan bit so a single read error does not drop the pad. */
			s_connected[chan] = qfalse;
		}
	}

#ifdef USE_SPLITSCREEN
	/* The pads follow the port order, but in a split screen game each player keeps the same pad. */
	keep = Cvar_VariableIntegerValue( "cl_localClients" ) > 1 ? qtrue : qfalse;
#endif
	for ( i = 0; i < GC_MAX_PADS; i++ ) {
		target[i] = keep && s_pads[i].chan >= 0 && s_connected[s_pads[i].chan] ? s_pads[i].chan : -1;
	}
	for ( chan = 0; chan < PAD_CHANMAX; chan++ ) {
		int slot = -1;

		for ( i = GC_MAX_PADS - 1; i >= 0; i-- ) {
			if ( target[i] == chan ) {
				break;
			}
			if ( target[i] < 0 ) {
				slot = i;
			}
		}
		if ( s_connected[chan] && i < 0 && slot >= 0 ) {
			target[slot] = chan;
		}
	}

	for ( i = 0; i < GC_MAX_PADS; i++ ) {
		if ( target[i] >= 0 ) {
			count = i + 1;
		}
		if ( target[i] == s_pads[i].chan ) {
			continue;
		}
		s_pad = &s_pads[i];
		if ( s_pad->chan >= 0 ) {
			Com_Printf( "GC pad: port %d unplugged\n", s_pad->chan + 1 );
			ReleaseAll();
		}
		s_pad->chan = target[i];
		s_pad->mode_valid = qfalse;
		if ( s_pad->chan >= 0 ) {
			Com_Printf( "GC pad: port %d active\n", s_pad->chan + 1 );
		}
	}
#ifdef GC_CLASSIC
	if ( Cvar_VariableIntegerValue( "in_numGamepads" ) != count ) {
		Cvar_Set( "in_numGamepads", va( "%d", count ) );
	}
#else
	(void)count;
#endif
}

static void GC_PadFrame( void )
{
	u32 raw = GC_ReadMask( s_pad->chan );
	gc_mode_t mode = GC_CurrentMode();

	if ( !s_pad->mode_valid || mode != s_pad->mode ) {
		ReleaseAll();
		s_pad->mode = mode;
		s_pad->mode_valid = qtrue;
		/* Buttons held across the change stay quiet until released. */
		s_pad->suppress = raw;
	}

	s_pad->suppress &= raw;

	if ( mode == GC_MODE_MENU ) {
		GC_MenuFrame( s_pad->chan, raw );
	} else {
		u32 eff = raw & ~s_pad->suppress;

		switch ( mode ) {
		case GC_MODE_GAME:
			GC_GameFrame( s_pad->chan, eff );
			break;
		case GC_MODE_CONSOLE:
			GC_ConsoleFrame( eff );
			break;
		case GC_MODE_MESSAGE:
			GC_MessageFrame( eff );
			break;
		default:
			break;
		}
	}
}

void IN_Frame( void )
{
	u32 scan = PAD_ScanPads();
	int i;

	GC_AssignPads( scan );
	for ( i = 0; i < GC_MAX_PADS; i++ ) {
		s_pad = &s_pads[i];
		if ( s_pad->chan >= 0 && ( scan & ( 1u << s_pad->chan ) ) ) {
			GC_PadFrame();
		}
	}
}

void IN_Shutdown( void )
{
	int i;

	for ( i = 0; i < GC_MAX_PADS; i++ ) {
		s_pad = &s_pads[i];
		if ( s_pad->chan >= 0 ) {
			ReleaseAll();
		}
		s_pad->chan = -1;
	}
}

void IN_Restart( void )
{
	IN_Shutdown();
	IN_Init();
}

void Sys_SendKeyEvents( void )
{
}
