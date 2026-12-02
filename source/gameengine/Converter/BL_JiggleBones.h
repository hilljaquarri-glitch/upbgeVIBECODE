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

/** \file BL_JiggleBones.h
 *  \ingroup bgeconv
 *
 * Jiggle bones / bone dynamics for armatures (hair, tails, cloth strips...).
 *
 * Settings are authored in Blender on each pose bone through the
 * `PoseBone.upbge_jiggle` property group (see scripts/startup/bge_jiggle_bones.py)
 * and read here from the pose channel system IDProperties, so no DNA change is needed.
 *
 * Every frame, after actions are applied, each jiggle bone tail is simulated as a
 * damped spring particle that follows the animated pose. The result is written back
 * as a delta on the bone basis rotation (any rotation mode) and the pose is re-evaluated.
 */

#pragma once

#include <vector>

#include "MT_Vector3.h"

namespace blender {
struct Object;
struct bPoseChannel;
}  // namespace blender

class BL_ArmatureObject;

/** Sphere or capsule collider, gathered from game objects having a `jiggle_collider`
 * (sphere) or `capsule_collider` (capsule) game property. Shared by jiggle bones and game cloth.
 * A sphere has start == end. */
struct BL_JiggleCollider {
  MT_Vector3 start;
  MT_Vector3 end;
  float radius;
};

struct BL_JiggleSettings {
  /* Defaults MUST match the RNA defaults in bge_jiggle_bones.py. */
  float mass = 0.3f;
  float friction = 12.0f;
  float damping = 10.0f;
  float strength = 0.7f;
  float stiffness = 0.9f;
  float speed = 1.0f;
  float bending = 0.5f;
  float elasticity = 0.01f;
  float influence = 1.0f;
  float gravity = 1.0f;
  bool allow_stretch = false;
  bool chain_mode = true;
  bool dynamic_parent = true;
  bool debug = false;
};

class BL_JiggleBones {
 public:
  /** Returns nullptr when no pose channel of the armature has jiggle enabled. */
  static BL_JiggleBones *Create(blender::Object *armature);

  void Step(BL_ArmatureObject *owner,
            double curtime,
            const std::vector<BL_JiggleCollider> &colliders);

  /** Snap all particles back onto the animated pose (e.g. after teleporting). */
  void Reset();

 private:
  struct RawBasis {
    float quat[4];
    float eul[3];
    float axis[3];
    float angle;
    float size[3];
    void Read(const blender::bPoseChannel *pchan);
    void Write(blender::bPoseChannel *pchan) const;
    bool Equals(const blender::bPoseChannel *pchan) const;
  };

  struct Bone {
    blender::bPoseChannel *pchan = nullptr;
    /** Index of nearest ancestor that is also a jiggle bone, -1 if none. */
    int parent = -1;
    int depth = 0;
    float depthFactor = 0.0f;
    BL_JiggleSettings settings;

    float pos[3] = {0, 0, 0};
    float vel[3] = {0, 0, 0};
    float prevTarget[3] = {0, 0, 0};
    bool initialized = false;
    bool worldSpace = true;

    RawBasis pre;
    RawBasis written;
    bool hasWritten = false;
  };

  explicit BL_JiggleBones(blender::Object *armature);

  void ReadSettings();

  blender::Object *m_armature;
  std::vector<Bone> m_bones;
  double m_lastTime = 0.0;
  bool m_hasTime = false;
};
