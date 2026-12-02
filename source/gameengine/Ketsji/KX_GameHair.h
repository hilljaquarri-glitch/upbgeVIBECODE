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

/** \file KX_GameHair.h
 *  \ingroup ketsji
 *
 * Real-time strand hair physics for Blender hair (Curves objects), in the spirit of Unity's
 * strand hair systems.
 *
 * Every frame the depsgraph evaluates the hair (typically "Deform Curves on Surface", so
 * the roots follow the skinned head mesh, plus any child interpolation). This solver then
 * simulates every evaluated strand in world space:
 *   - the first point of each strand (root) is pinned to its evaluated position,
 *   - other points: verlet integration with gravity, air drag + wind, damping,
 *   - shape retention towards the styled (evaluated) shape, strong at the root and fading
 *     towards the tip (stiffness / tip softness),
 *   - inextensibility with Dynamic Follow The Leader (Mueller et al. 2012),
 *   - sphere/capsule colliders shared with jiggle bones and game cloth.
 * Strands are independent so the solver is fully multithreaded per strand.
 *
 * Settings are authored on the object through `Object.upbge_hair`
 * (scripts/startup/bge_game_hair.py), stored as system IDProperties: no DNA change.
 */

#pragma once

#include <vector>

#include "BL_JiggleBones.h" /* BL_JiggleCollider */
#include "KX_PhysicsCulling.h"

namespace blender {
struct Object;
struct Depsgraph;
}  // namespace blender

class KX_GameObject;

struct KX_GameHairSettings {
  /* Defaults MUST match the RNA defaults in bge_game_hair.py. */
  float stiffness = 0.3f;    /* shape retention at the root */
  float tip_softness = 0.8f; /* how much shape retention fades towards the tip */
  float damping = 0.05f;
  float air_drag = 1.0f;
  float gravity = 1.0f;
  float follow_damping = 0.9f; /* DFTL velocity correction */
  float thickness = 0.005f;    /* collision radius of the strands */
  float speed = 1.0f;
  float influence = 1.0f;
  float wind[3] = {0.0f, 0.0f, 0.0f};
  float turbulence = 0.3f;
};

class KX_GameHair {
 public:
  /** True when the blender object is a Curves (hair) object with `upbge_hair.enabled`. */
  static bool IsEnabled(blender::Object *ob);

  /** \a simulate false: reuse the last simulated offsets on top of the current groom (LOD
   * skipped frame). */
  void Step(KX_GameObject *owner,
            blender::Depsgraph *depsgraph,
            double curtime,
            const std::vector<BL_JiggleCollider> &colliders,
            bool simulate);

  void Reset();

  /** Free all solver memory (object hidden for a long time). */
  void ReleaseMemory();

  /** World bounding sphere of the last frame, false if unknown. */
  bool GetBounds(MT_Vector3 &r_center, float &r_radius) const;

  /* Culling bookkeeping used by KX_Scene. */
  KX_SimLevel m_level = KX_SimLevel::FULL;
  double m_culledSince = -1.0;

 private:
  bool ReadSettings(blender::Object *ob);

  KX_GameHairSettings m_settings;
  int m_numPoints = -1;
  int m_numCurves = -1;

  /* World space state, xyz interleaved. */
  std::vector<float> m_pos;
  std::vector<float> m_prev;
  std::vector<float> m_target;
  std::vector<float> m_prevTarget;
  std::vector<float> m_pointStiffness; /* per point multiplier from "hair_stiffness" */
  std::vector<float> m_targetNow;      /* this frame's groom (also on skipped frames) */
  std::vector<float> m_offset;         /* simulated - groom, world space */

  bool m_hasBounds = false;
  float m_boundsCenter[3] = {0, 0, 0};
  float m_boundsRadius = 0.0f;

  double m_lastTime = 0.0;
  float m_accumulator = 0.0f; /* fixed step time accumulator */
  bool m_hasTime = false;
  bool m_initialized = false;
  float m_lastObjectPos[3] = {0, 0, 0};
};
