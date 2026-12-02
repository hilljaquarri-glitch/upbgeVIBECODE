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

/** \file KX_PhysicsCulling.h
 *  \ingroup ketsji
 *
 * Visibility culling and level of detail for the "secondary" simulations (jiggle bones,
 * game cloth, game hair) and for armature animation, so hidden / off-screen / distant
 * objects stop costing CPU (and their solver memory is released after a while).
 *
 * Settings come from Scene.upbge_performance (scripts/startup/bge_performance.py).
 * Rigid body (Bullet) physics is intentionally NOT culled here: invisible colliders must
 * keep working; the existing distance based Activity Culling handles that.
 */

#pragma once

#include <cstdint>

#include "MT_Vector3.h"
#include "SG_Frustum.h"

class KX_Scene;
class KX_GameObject;
class BL_ArmatureObject;

namespace blender {
struct Scene;
}

struct KX_PhysicsCullingSettings {
  /* Defaults MUST match the RNA defaults in bge_performance.py. */
  bool cull_hidden = true;              /* hidden objects: no simulation / animation */
  bool cull_offscreen = true;           /* off-screen cloth/hair/jiggle: no simulation */
  bool cull_offscreen_animation = false; /* off-screen armatures: no pose evaluation */
  bool physics_lod = true;              /* reduce update rate with distance */
  float lod_near = 8.0f;                /* full rate closer than this (meters) */
  float lod_far = 25.0f;                /* quarter rate farther than this */
  float free_after = 10.0f;             /* release solver memory after hidden this long (s) */
};

enum class KX_SimLevel : uint8_t {
  FULL,    /* simulate every frame */
  HALF,    /* every 2nd frame, fewer iterations */
  QUARTER, /* every 4th frame, fewer iterations */
  CULLED,  /* hidden or off-screen: no simulation at all */
};

/** Read a value of Scene.upbge_performance (system IDProperty group), or \a def. */
double KX_ScenePerformanceSetting(blender::Scene *scene, const char *name, double def);

class KX_PhysicsCulling {
 public:
  /** Read settings and the active camera, once per frame. */
  void BeginFrame(KX_Scene *scene, double frameTime);

  const KX_PhysicsCullingSettings &GetSettings() const
  {
    return m_settings;
  }

  /** Classify a simulated object from its world bounding sphere. */
  KX_SimLevel Classify(bool visible, const MT_Vector3 &center, float radius) const;

  /** True when \a level means the object should run its simulation on this frame.
   * \a phase staggers objects so they don't all simulate on the same frame. */
  bool ShouldSimulate(KX_SimLevel level, uint32_t phase) const;

  /** Visibility of an armature: false when it drives meshes and all of them are hidden. */
  static bool ArmatureVisible(BL_ArmatureObject *arm);
  /** World bounding sphere of an armature from its posed bones. */
  static void ArmatureBounds(BL_ArmatureObject *arm, MT_Vector3 &r_center, float &r_radius);

  /** Should this armature skip pose evaluation this frame. */
  bool CullArmatureAnimation(BL_ArmatureObject *arm) const;

  uint32_t GetFrameCounter() const
  {
    return m_frameCounter;
  }

 private:
  KX_PhysicsCullingSettings m_settings;
  bool m_hasCamera = false;
  SG_Frustum m_frustum;
  MT_Vector3 m_cameraPos;
  uint32_t m_frameCounter = 0;
  double m_lastFrameTime = -1.0;
};
