/*
 * Copyright (C) 2026 Nitronic contributors
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, see <http://www.gnu.org/licenses/>.
 */

#pragma once

#include "clutter/clutter.h"
#include "meta/common.h"

#define META_TYPE_BACKDROP_EFFECT (meta_backdrop_effect_get_type ())

META_EXPORT
G_DECLARE_FINAL_TYPE (MetaBackdropEffect, meta_backdrop_effect,
                      META, BACKDROP_EFFECT, ClutterEffect)

META_EXPORT
ClutterEffect * meta_backdrop_effect_new (void);

META_EXPORT
void meta_backdrop_effect_set_radius (MetaBackdropEffect *self,
                                      float               radius);
META_EXPORT
float meta_backdrop_effect_get_radius (MetaBackdropEffect *self);

META_EXPORT
void meta_backdrop_effect_set_brightness (MetaBackdropEffect *self,
                                          float               brightness);
META_EXPORT
float meta_backdrop_effect_get_brightness (MetaBackdropEffect *self);

META_EXPORT
void meta_backdrop_effect_set_saturation (MetaBackdropEffect *self,
                                          float               saturation);
META_EXPORT
float meta_backdrop_effect_get_saturation (MetaBackdropEffect *self);

META_EXPORT
void meta_backdrop_effect_set_noise (MetaBackdropEffect *self,
                                     float               noise);
META_EXPORT
float meta_backdrop_effect_get_noise (MetaBackdropEffect *self);

META_EXPORT
void meta_backdrop_effect_set_corner_radius (MetaBackdropEffect *self,
                                             float               corner_radius);
META_EXPORT
float meta_backdrop_effect_get_corner_radius (MetaBackdropEffect *self);

META_EXPORT
void meta_backdrop_effect_set_margin (MetaBackdropEffect *self,
                                      float               top,
                                      float               right,
                                      float               bottom,
                                      float               left);
