// Test ids reserved by Maxon for local development. Request unique ids from
// developers.maxon.net before distributing the plugin.
#pragma once

#include "ge_math.h"

static constexpr Int32 ID_SPEKTRA_RENDERER = 1000001;
static constexpr Int32 ID_SPEKTRA_OBJECT_TAG = 1000002;
static constexpr Int32 ID_SPEKTRA_CAMERA_TAG = 1000003;
static constexpr Int32 ID_SPEKTRA_LIVE_VIEWER = 1000004;
static constexpr Int32 ID_SPEKTRA_MESSAGES = 1000005;
// Every window needs a command of its own: Cinema 4D restores windows through the command with their
// id. There are only ten ids for development, so the number of the messages serves twice.
static constexpr Int32 ID_SPEKTRA_NODE_EDITOR = ID_SPEKTRA_MESSAGES;
static constexpr Int32 ID_SPEKTRA_NEW_MATERIAL = 1000006;
static constexpr Int32 ID_SPEKTRA_CONVERT_MATERIALS = 1000007;
static constexpr Int32 ID_SPEKTRA_OCTANE_LOADER = 1000008;
static constexpr Int32 ID_SPEKTRA_OCTANE_SAVER = 1000009;
static constexpr Int32 ID_SPEKTRA_VECTRON = 1000010;
