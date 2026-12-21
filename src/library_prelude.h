#pragma once

// The library floor, precompiled for the units that draw without being
// systems: preload, the UI context registration and the font system.
//
// Those three had no prelude at all, so each one parsed Sokol, the UI layer,
// autolayout and the input system from scratch -- 143 headers they hold in
// common, most of them vendored and none of them theirs to edit. rl.h is
// exactly that common floor and no more, which is why this isn't the system
// prelude: that one carries ecs/components.h, a file half the app's commits
// touch, and none of these three reads it. Giving them the system prelude
// would have bought a faster clean build by making the font system rebuild
// whenever a component gained a field.

#include "rl.h"
