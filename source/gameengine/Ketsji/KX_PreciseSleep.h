/*
 * ***** BEGIN GPL LICENSE BLOCK *****
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * ***** END GPL LICENSE BLOCK *****
 */

/** \file KX_PreciseSleep.h
 *  \ingroup ketsji
 *
 * Sleep the calling thread for a short duration with sub-millisecond accuracy where the OS
 * allows it. Used by the frame limiter instead of busy waiting (which burnt a whole CPU core
 * whenever "Use Frame Rate" was enabled).
 */

#pragma once

/**
 * Sleep for about \a seconds. The function may return a little early, never meaningfully
 * late: callers should keep a small safety margin and let the main loop finish the wait.
 */
void KX_PreciseSleep(double seconds);
