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

/** \file KX_GameCloth.h
 *  \ingroup ketsji
 *
 * Real-time game cloth (Character Creator / Unreal style) for skinned meshes.
 *
 * Every frame the mesh is first deformed by its modifiers (armature skinning) through the
 * depsgraph, then this solver moves the vertices painted in the "cloth weight" vertex group
 * with a position based dynamics solver, in world space:
 *   - weight 0 (black / unpainted): vertex follows the skin exactly,
 *   - weight 1 (white): vertex fully simulated,
 *   - a vertex never moves farther than `max_distance * weight` from its skinned position,
 *     which keeps the cloth stable whatever happens (fast motion, teleports, ...).
 * Collisions use the sphere/capsule colliders shared with jiggle bones.
 *
 * Settings are authored on the object through `Object.upbge_cloth`
 * (scripts/startup/bge_game_cloth.py), stored as system IDProperties: no DNA change.
 */

#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "BL_JiggleBones.h" /* BL_JiggleCollider */

namespace blender {
struct Object;
struct Mesh;
struct Depsgraph;
}  // namespace blender

class KX_GameObject;

struct KX_GameClothSettings {
  /* Defaults MUST match the RNA defaults in bge_game_cloth.py. */
  std::string weight_group = "cloth_weight";
  float stiffness = 0.9f;
  float bending = 0.3f;
  float damping = 0.03f;
  float air_drag = 1.0f;
  float gravity = 1.0f;
  float max_distance = 0.15f;
  float shape_retention = 0.05f;
  float thickness = 0.01f;
  float speed = 1.0f;
  float influence = 1.0f;
  float wind[3] = {0.0f, 0.0f, 0.0f};
  float turbulence = 0.3f;
  int iterations = 6;
};

class KX_GameCloth {
 public:
  /** True when the blender object is a mesh with `upbge_cloth.enabled`. */
  static bool IsEnabled(blender::Object *ob);

  void Step(KX_GameObject *owner,
            blender::Depsgraph *depsgraph,
            double curtime,
            const std::vector<BL_JiggleCollider> &colliders);

  void Reset();

 private:
  struct Constraint {
    int a, b;
    float rest;
    bool bend;
  };

  bool ReadSettings(blender::Object *ob);
  void Build(blender::Object *ob, blender::Mesh *me, const float scale[3]);

  KX_GameClothSettings m_settings;
  std::string m_builtGroup;

  int m_numVerts = 0;
  int m_numEdges = -1;
  std::vector<Constraint> m_constraints;
  std::vector<float> m_weight; /* 0 = skinned, 1 = free */
  std::vector<int> m_simVerts; /* indices with weight > 0 */

  /* World space state, xyz interleaved. */
  std::vector<float> m_pos;
  std::vector<float> m_prev;
  std::vector<float> m_skin;
  std::vector<float> m_prevSkin;

  double m_lastTime = 0.0;
  bool m_hasTime = false;
  bool m_initialized = false;
  float m_lastObjectPos[3] = {0, 0, 0};
  bool m_warnedGpu = false;
  bool m_warnedGroup = false;
};
