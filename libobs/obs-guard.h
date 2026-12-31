/******************************************************************************
    Copyright (C) 2026 by Veilcast contributors

    This program is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.
******************************************************************************/

#pragma once

#include "graphics/graphics.h"

/* Everything that is encoded or recorded leaves this much later than it was
 * rendered, so a frame can be checked before anyone sees it. */
#define OBS_GUARD_DELAY_NS 400000000ULL

struct obs_guard;

/* Takes the freshly rendered canvas and returns the texture that may go out:
 * the newest frame that passed the check and is old enough, or the shield.
 * Never returns `output`.
 * Call inside the graphics context. */
gs_texture_t *obs_guard_filter(struct obs_guard **guard, gs_texture_t *canvas, gs_texture_t *output, uint64_t now,
			       uint64_t frame_interval);
/* Call inside the graphics context. */
void obs_guard_free(struct obs_guard *guard);
