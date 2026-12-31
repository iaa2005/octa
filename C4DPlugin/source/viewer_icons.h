// The icons of the Live Viewer, drawn from shapes so that they are sharp in every size.
#pragma once

#include "c4d.h"

namespace spektra
{

enum class Icon : Int32
{
	SEND,               // the green start button
	RESTART,
	PAUSE,              // state 1: paused
	RESET,
	SETTINGS,
	LOCK,               // state 1: locked
	CLAY,               // state: spkClayMode
	REGION,
	FILM_REGION,
	FOCUS,
	MATERIAL,
	GEOMETRY,
	LIGHT,
	CAMERA,
	SHADER,
	GHOST               // the logo
};

// Square picture of an icon on a plain background. state 0 is off, active is a pressed tool.
Bool DrawIcon(BaseBitmap* bitmap, Icon icon, Int32 state, Bool active, Int32 size, const Vector& background, Float brightness = 1.0);

// The same with a transparent background, for the object manager. Zero when there is no memory.
BaseBitmap* CreateIcon(Icon icon, Bool active);

// Registers a command that shows the logo.
Bool RegisterCommand(Int32 id, const String& name, const String& help, CommandData* data);

} // namespace spektra
