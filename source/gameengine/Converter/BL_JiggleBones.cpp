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

/** \file gameengine/Converter/BL_JiggleBones.cpp
 *  \ingroup bgeconv
 *
 * Real-time jiggle bone solver. See BL_JiggleBones.h.
 */

#include "BL_JiggleBones.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "BKE_armature.hh"
#include "BKE_idprop.hh"
#include "DNA_ID.h"
#include "DNA_action_types.h"
#include "DNA_armature_types.h"
#include "DNA_object_types.h"

#include "MT_Matrix3x3.h"

#include "BL_ArmatureObject.h"
#include "KX_Globals.h"

using namespace blender;

/* -------------------------------------------------------------------- */
/** \name Small math helpers (row-major 3x3, M * v)
 * \{ */

namespace {

struct V3 {
  float x, y, z;
  V3() : x(0), y(0), z(0) {}
  V3(float a, float b, float c) : x(a), y(b), z(c) {}
  explicit V3(const float v[3]) : x(v[0]), y(v[1]), z(v[2]) {}
  V3 operator+(const V3 &o) const { return V3(x + o.x, y + o.y, z + o.z); }
  V3 operator-(const V3 &o) const { return V3(x - o.x, y - o.y, z - o.z); }
  V3 operator*(float s) const { return V3(x * s, y * s, z * s); }
  V3 operator/(float s) const { return V3(x / s, y / s, z / s); }
  V3 &operator+=(const V3 &o) { x += o.x; y += o.y; z += o.z; return *this; }
  V3 &operator-=(const V3 &o) { x -= o.x; y -= o.y; z -= o.z; return *this; }
  void store(float r[3]) const { r[0] = x; r[1] = y; r[2] = z; }
  bool finite() const { return std::isfinite(x) && std::isfinite(y) && std::isfinite(z); }
};

inline float dot(const V3 &a, const V3 &b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 cross(const V3 &a, const V3 &b)
{
  return V3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
}
inline float len(const V3 &a) { return std::sqrt(dot(a, a)); }
inline V3 normalized(const V3 &a)
{
  const float l = len(a);
  return (l > 1e-12f) ? a / l : V3(0, 1, 0);
}
inline V3 mulc(const V3 &a, const V3 &b) { return V3(a.x * b.x, a.y * b.y, a.z * b.z); }

struct M3 {
  float m[3][3]; /* m[row][col] */
  static M3 identity()
  {
    M3 r;
    for (int i = 0; i < 3; i++) {
      for (int j = 0; j < 3; j++) {
        r.m[i][j] = (i == j) ? 1.0f : 0.0f;
      }
    }
    return r;
  }
  V3 operator*(const V3 &v) const
  {
    return V3(m[0][0] * v.x + m[0][1] * v.y + m[0][2] * v.z,
              m[1][0] * v.x + m[1][1] * v.y + m[1][2] * v.z,
              m[2][0] * v.x + m[2][1] * v.y + m[2][2] * v.z);
  }
  M3 operator*(const M3 &o) const
  {
    M3 r;
    for (int i = 0; i < 3; i++) {
      for (int j = 0; j < 3; j++) {
        r.m[i][j] = m[i][0] * o.m[0][j] + m[i][1] * o.m[1][j] + m[i][2] * o.m[2][j];
      }
    }
    return r;
  }
  M3 transposed() const
  {
    M3 r;
    for (int i = 0; i < 3; i++) {
      for (int j = 0; j < 3; j++) {
        r.m[i][j] = m[j][i];
      }
    }
    return r;
  }
  /* Blender float[3][3] is column-major: b[col][row]. */
  static M3 fromBlender(const float b[3][3])
  {
    M3 r;
    for (int i = 0; i < 3; i++) {
      for (int j = 0; j < 3; j++) {
        r.m[i][j] = b[j][i];
      }
    }
    return r;
  }
  void toBlender(float b[3][3]) const
  {
    for (int i = 0; i < 3; i++) {
      for (int j = 0; j < 3; j++) {
        b[j][i] = m[i][j];
      }
    }
  }
};

/** Rotation of \a angle radians around unit \a axis (Rodrigues). */
M3 axis_angle(const V3 &axis, float angle)
{
  const float c = std::cos(angle), s = std::sin(angle), t = 1.0f - c;
  const float x = axis.x, y = axis.y, z = axis.z;
  M3 r;
  r.m[0][0] = t * x * x + c;
  r.m[0][1] = t * x * y - s * z;
  r.m[0][2] = t * x * z + s * y;
  r.m[1][0] = t * x * y + s * z;
  r.m[1][1] = t * y * y + c;
  r.m[1][2] = t * y * z - s * x;
  r.m[2][0] = t * x * z - s * y;
  r.m[2][1] = t * y * z + s * x;
  r.m[2][2] = t * z * z + c;
  return r;
}

/** Shortest rotation taking unit vector \a a onto unit vector \a b. */
M3 rotation_between(const V3 &a, const V3 &b)
{
  const V3 c = cross(a, b);
  const float s = len(c);
  const float d = std::clamp(dot(a, b), -1.0f, 1.0f);
  if (s < 1e-7f) {
    if (d > 0.0f) {
      return M3::identity();
    }
    /* 180 degrees: any perpendicular axis. */
    V3 perp = cross(a, V3(1, 0, 0));
    if (len(perp) < 1e-4f) {
      perp = cross(a, V3(0, 0, 1));
    }
    return axis_angle(normalized(perp), float(M_PI));
  }
  return axis_angle(c / s, std::atan2(s, d));
}

/** Spherical interpolation between two unit directions. */
V3 slerp_dir(const V3 &a, const V3 &b, float t)
{
  const V3 c = cross(a, b);
  const float s = len(c);
  if (s < 1e-7f) {
    return (t < 0.5f) ? a : b;
  }
  const float ang = std::atan2(s, std::clamp(dot(a, b), -1.0f, 1.0f));
  return axis_angle(c / s, ang * t) * a;
}

/** Rigid transform x' = rot * x + t, used to carry parent corrections down the chain. */
struct Rigid {
  M3 rot = M3::identity();
  V3 t;
  V3 apply(const V3 &p) const { return rot * p + t; }
};

/** Orthonormal rotation part (columns normalized) of a Blender 4x4 matrix. */
M3 rotation_of(const float mat[4][4])
{
  M3 r;
  for (int c = 0; c < 3; c++) {
    const V3 col = normalized(V3(mat[c][0], mat[c][1], mat[c][2]));
    r.m[0][c] = col.x;
    r.m[1][c] = col.y;
    r.m[2][c] = col.z;
  }
  return r;
}

/* IDProperty readers, tolerant to whatever type RNA stored. */
float idp_float(const IDProperty *group, const char *name, float def)
{
  const IDProperty *p = IDP_GetPropertyFromGroup_null(group, name);
  if (!p) {
    return def;
  }
  switch (p->type) {
    case IDP_FLOAT:
      return IDP_float_get(p);
    case IDP_DOUBLE:
      return float(IDP_double_get(p));
    case IDP_INT:
      return float(IDP_int_get(p));
    case IDP_BOOLEAN:
      return IDP_bool_get(p) ? 1.0f : 0.0f;
    default:
      return def;
  }
}

bool idp_bool(const IDProperty *group, const char *name, bool def)
{
  return idp_float(group, name, def ? 1.0f : 0.0f) != 0.0f;
}

const IDProperty *jiggle_group(const bPoseChannel *pchan)
{
  const IDProperty *props = pchan->system_properties;
  if (!props) {
    return nullptr;
  }
  const IDProperty *grp = IDP_GetPropertyFromGroup_null(props, "upbge_jiggle");
  return (grp && grp->type == IDP_GROUP) ? grp : nullptr;
}

}  // namespace

/** \} */

/* -------------------------------------------------------------------- */
/** \name RawBasis
 * \{ */

void BL_JiggleBones::RawBasis::Read(const bPoseChannel *pchan)
{
  memcpy(quat, pchan->quat, sizeof(quat));
  memcpy(eul, pchan->eul, sizeof(eul));
  memcpy(axis, pchan->rotAxis, sizeof(axis));
  angle = pchan->rotAngle;
  memcpy(size, pchan->scale, sizeof(size));
}

void BL_JiggleBones::RawBasis::Write(bPoseChannel *pchan) const
{
  memcpy(pchan->quat, quat, sizeof(quat));
  memcpy(pchan->eul, eul, sizeof(eul));
  memcpy(pchan->rotAxis, axis, sizeof(axis));
  pchan->rotAngle = angle;
  memcpy(pchan->scale, size, sizeof(size));
}

bool BL_JiggleBones::RawBasis::Equals(const bPoseChannel *pchan) const
{
  return memcmp(quat, pchan->quat, sizeof(quat)) == 0 &&
         memcmp(eul, pchan->eul, sizeof(eul)) == 0 &&
         memcmp(axis, pchan->rotAxis, sizeof(axis)) == 0 && angle == pchan->rotAngle &&
         memcmp(size, pchan->scale, sizeof(size)) == 0;
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Construction
 * \{ */

BL_JiggleBones::BL_JiggleBones(Object *armature) : m_armature(armature) {}

BL_JiggleBones *BL_JiggleBones::Create(Object *armature)
{
  if (!armature || !armature->pose) {
    return nullptr;
  }

  BL_JiggleBones *jb = new BL_JiggleBones(armature);

  for (bPoseChannel *pchan = armature->pose->chanbase.first(); pchan; pchan = pchan->next) {
    const IDProperty *grp = jiggle_group(pchan);
    if (grp && idp_bool(grp, "enabled", false)) {
      Bone b;
      b.pchan = pchan;
      jb->m_bones.push_back(b);
    }
  }

  if (jb->m_bones.empty()) {
    delete jb;
    return nullptr;
  }

  /* Nearest jiggle ancestor + depth. */
  auto index_of = [&](const bPoseChannel *p) -> int {
    for (size_t i = 0; i < jb->m_bones.size(); i++) {
      if (jb->m_bones[i].pchan == p) {
        return int(i);
      }
    }
    return -1;
  };
  for (Bone &b : jb->m_bones) {
    b.depth = 0;
    for (bPoseChannel *p = b.pchan->parent; p; p = p->parent) {
      if (index_of(p) >= 0) {
        b.depth++;
      }
    }
  }
  /* Parents first so corrections propagate down the chain in one pass. */
  std::stable_sort(jb->m_bones.begin(), jb->m_bones.end(), [](const Bone &a, const Bone &b) {
    return a.depth < b.depth;
  });
  int maxDepth = 1;
  for (Bone &b : jb->m_bones) {
    b.parent = -1;
    for (bPoseChannel *p = b.pchan->parent; p; p = p->parent) {
      const int idx = index_of(p);
      if (idx >= 0) {
        b.parent = idx;
        break;
      }
    }
    maxDepth = std::max(maxDepth, b.depth);
  }
  for (Bone &b : jb->m_bones) {
    b.depthFactor = float(b.depth) / float(maxDepth);
  }

  jb->ReadSettings();
  return jb;
}

void BL_JiggleBones::ReadSettings()
{
  for (Bone &b : m_bones) {
    const IDProperty *g = jiggle_group(b.pchan);
    BL_JiggleSettings s;
    if (g) {
      s.mass = idp_float(g, "mass", s.mass);
      s.friction = idp_float(g, "friction", s.friction);
      s.damping = idp_float(g, "damping", s.damping);
      s.strength = idp_float(g, "strength", s.strength);
      s.stiffness = idp_float(g, "stiffness", s.stiffness);
      s.speed = idp_float(g, "speed", s.speed);
      s.bending = idp_float(g, "bending", s.bending);
      s.elasticity = idp_float(g, "elasticity", s.elasticity);
      s.influence = idp_float(g, "influence", s.influence);
      s.gravity = idp_float(g, "gravity", s.gravity);
      s.allow_stretch = idp_bool(g, "allow_stretch", s.allow_stretch);
      s.chain_mode = idp_bool(g, "chain_mode", s.chain_mode);
      s.dynamic_parent = idp_bool(g, "dynamic_parent", s.dynamic_parent);
      s.debug = idp_bool(g, "debug", s.debug);
      /* Allow disabling at runtime: influence 0 = no effect. */
      if (!idp_bool(g, "enabled", true)) {
        s.influence = 0.0f;
      }
    }
    b.settings = s;
  }
}

void BL_JiggleBones::Reset()
{
  for (Bone &b : m_bones) {
    b.initialized = false;
  }
  m_hasTime = false;
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Simulation step
 * \{ */

void BL_JiggleBones::Step(BL_ArmatureObject *owner,
                          double curtime,
                          const std::vector<BL_JiggleCollider> &colliders)
{
  if (!m_armature->pose) {
    return;
  }

  if (!m_hasTime) {
    m_lastTime = curtime;
    m_hasTime = true;
  }
  float dt = float(curtime - m_lastTime);
  m_lastTime = curtime;
  if (dt <= 0.0f) {
    return;
  }
  /* Avoid explosions after hitches / breakpoints. */
  dt = std::min(dt, 1.0f / 15.0f);

  /* 1) Remove last frame's jiggle unless something else (an action, python...) wrote the
   *    channel since, in which case that new value is the new animated base. */
  for (Bone &b : m_bones) {
    if (b.hasWritten && b.written.Equals(b.pchan)) {
      b.pre.Write(b.pchan);
    }
    b.pre.Read(b.pchan);
  }

  /* Settings are re-read every frame so python can tweak them live through
   * `armature.blenderObject.pose.bones[name].upbge_jiggle`. */
  ReadSettings();

  /* 2) Animated pose. */
  owner->EvaluatePoseNow();

  /* Object world transform. */
  const MT_Matrix3x3 &mtOri = owner->NodeGetWorldOrientation();
  const MT_Vector3 &mtPos = owner->NodeGetWorldPosition();
  const MT_Vector3 &mtScale = owner->NodeGetWorldScaling();
  M3 O;
  for (int i = 0; i < 3; i++) {
    for (int j = 0; j < 3; j++) {
      O.m[i][j] = float(mtOri[i][j]);
    }
  }
  const M3 Ot = O.transposed();
  const V3 P{float(mtPos[0]), float(mtPos[1]), float(mtPos[2])};
  V3 S{float(mtScale[0]), float(mtScale[1]), float(mtScale[2])};
  if (std::fabs(S.x) < 1e-6f) S.x = 1e-6f;
  if (std::fabs(S.y) < 1e-6f) S.y = 1e-6f;
  if (std::fabs(S.z) < 1e-6f) S.z = 1e-6f;
  const float maxScale = std::max({std::fabs(S.x), std::fabs(S.y), std::fabs(S.z)});

  auto to_world = [&](const V3 &p) { return O * mulc(p, S) + P; };
  auto to_arm = [&](const V3 &w) {
    const V3 l = Ot * (w - P);
    return V3(l.x / S.x, l.y / S.y, l.z / S.z);
  };
  auto dir_to_arm = [&](const V3 &d) {
    const V3 l = Ot * d;
    return V3(l.x / S.x, l.y / S.y, l.z / S.z);
  };

  std::vector<Rigid> corr(m_bones.size());

  for (size_t i = 0; i < m_bones.size(); i++) {
    Bone &b = m_bones[i];
    bPoseChannel *pchan = b.pchan;
    const BL_JiggleSettings &s = b.settings;

    /* Correction inherited from the nearest jiggled ancestor. */
    const Rigid Cp = (b.parent >= 0) ? corr[b.parent] : Rigid();

    const V3 animHeadA(pchan->pose_head), animTailA(pchan->pose_tail);
    const V3 headA = Cp.apply(animHeadA);
    const V3 curTailA = Cp.apply(animTailA); /* where the bone points now (under parent) */
    /* Chain mode: the rest target follows the swinging parent (rope-like).
     * Off: each bone springs towards its own animated direction. */
    const V3 goalTailA = s.chain_mode ? curTailA : headA + (animTailA - animHeadA);

    const bool ws = s.dynamic_parent;
    const V3 head = ws ? to_world(headA) : headA;
    const V3 goal = ws ? to_world(goalTailA) : goalTailA;
    const V3 curTail = ws ? to_world(curTailA) : curTailA;
    const float restLen = len(goal - head);

    if (restLen < 1e-6f || s.influence <= 0.0f) {
      corr[i] = Cp;
      b.initialized = false;
      continue;
    }

    V3 p(b.pos), v(b.vel), prevGoal(b.prevTarget);
    if (!b.initialized || b.worldSpace != ws || len(p - head) > restLen * 10.0f || !p.finite())
    {
      p = goal;
      v = V3();
      prevGoal = goal;
      b.initialized = true;
      b.worldSpace = ws;
    }

    /* Force model:
     *   a = ( k (goal - p) - c (v - v_goal) - f v ) / m + g
     * strength*stiffness -> spring k, damping -> c (relative to goal motion),
     * friction -> f (air drag, makes the bone trail behind motion). */
    const float stiff = std::clamp(s.stiffness * (1.0f - s.bending * b.depthFactor), 0.0f, 1.0f);
    const float k = std::max(0.0f, s.strength) * stiff * 200.0f;
    const float c = std::max(0.0f, s.damping);
    const float f = std::max(0.0f, s.friction) * 0.1f;
    const float m = std::max(0.001f, s.mass);
    V3 g(0.0f, 0.0f, -9.81f * s.gravity);
    if (!ws) {
      g = dir_to_arm(g);
    }

    const float simTime = dt * std::max(0.0f, s.speed);
    if (simTime > 0.0f) {
      const float omega = std::sqrt((k + c) / m) + 1e-3f;
      const float hMax = std::min(1.0f / 120.0f, 0.3f / omega);
      const int substeps = std::clamp(int(std::ceil(simTime / hMax)), 1, 64);
      const float h = simTime / float(substeps);
      const V3 goalVel = (goal - prevGoal) / simTime;

      for (int st = 0; st < substeps; st++) {
        const float t = float(st + 1) / float(substeps);
        const V3 g_t = prevGoal + (goal - prevGoal) * t;

        const V3 acc = (((g_t - p) * k) - ((v - goalVel) * c) - (v * f)) / m + g;
        v += acc * h;
        p += v * h;

        /* Sphere colliders. */
        for (const BL_JiggleCollider &col : colliders) {
          V3 ca{float(col.start[0]), float(col.start[1]), float(col.start[2])};
          V3 cb{float(col.end[0]), float(col.end[1]), float(col.end[2])};
          float r = col.radius;
          if (!ws) {
            ca = to_arm(ca);
            cb = to_arm(cb);
            r /= maxScale;
          }
          /* Closest point on the capsule segment (a sphere has ca == cb). */
          const V3 ab = cb - ca;
          const float ab2 = dot(ab, ab);
          const float t = (ab2 > 1e-12f) ? std::clamp(dot(p - ca, ab) / ab2, 0.0f, 1.0f) : 0.0f;
          const V3 cc = ca + ab * t;
          const V3 d = p - cc;
          const float dl = len(d);
          if (dl < r && dl > 1e-7f) {
            const V3 n = d / dl;
            p = cc + n * r;
            const float vn = dot(v, n);
            if (vn < 0.0f) {
              v -= n * vn;
            }
          }
        }

        /* Length constraint (optionally elastic). */
        const V3 d = p - head;
        const float L = len(d);
        if (L > 1e-7f) {
          const V3 n = d / L;
          float want = restLen;
          if (s.allow_stretch) {
            const float e = std::clamp(s.elasticity, 0.0f, 1.0f);
            want = std::clamp(L, restLen * (1.0f - e), restLen * (1.0f + e));
          }
          p = head + n * want;
          if (!s.allow_stretch || want != L) {
            v -= n * dot(v, n);
          }
        }
      }
    }

    if (!p.finite() || !v.finite()) {
      p = goal;
      v = V3();
    }
    p.store(b.pos);
    v.store(b.vel);
    goal.store(b.prevTarget);

    /* Influence blends between goal direction and simulated direction. */
    const V3 goalDir = normalized(goal - head);
    const V3 simDir = normalized(p - head);
    const V3 finalDir = slerp_dir(goalDir, simDir, std::clamp(s.influence, 0.0f, 1.0f));
    const V3 curDir = normalized(curTail - head);

    const M3 Rsim = rotation_between(curDir, finalDir);
    const M3 Rarm = ws ? Ot * Rsim * O : Rsim;

    /* Express the armature-space swing in the bone's own frame and append to its basis:
     *   pose' = pose * D  with  D = Mc^T * Rarm * Mc. */
    const M3 Mc = Cp.rot * rotation_of(pchan->pose_mat);
    const M3 D = Mc.transposed() * Rarm * Mc;

    float basis3[3][3];
    BKE_pchan_rot_to_mat3(pchan, basis3);
    const M3 newBasis = M3::fromBlender(basis3) * D;
    newBasis.toBlender(basis3);
    BKE_pchan_mat3_to_rot(pchan, basis3, false);

    if (s.allow_stretch) {
      const float ratio = len(p - head) / restLen;
      pchan->scale[1] = b.pre.size[1] * ratio;
    }

    b.written.Read(pchan);
    b.hasWritten = true;

    /* Correction for descendants: rotate around this bone head. */
    corr[i].rot = Rarm * Cp.rot;
    corr[i].t = Rarm * (Cp.t - headA) + headA;

    if (s.debug) {
      const V3 hw = ws ? head : to_world(head);
      const V3 pw = ws ? p : to_world(p);
      const V3 gw = ws ? goal : to_world(goal);
      KX_RasterizerDrawDebugLine(MT_Vector3(hw.x, hw.y, hw.z),
                                 MT_Vector3(gw.x, gw.y, gw.z),
                                 MT_Vector4(1.0f, 0.2f, 0.2f, 1.0f));
      KX_RasterizerDrawDebugLine(MT_Vector3(hw.x, hw.y, hw.z),
                                 MT_Vector3(pw.x, pw.y, pw.z),
                                 MT_Vector4(0.2f, 1.0f, 0.3f, 1.0f));
    }
  }

  /* 3) Final pose with jiggle applied, and push it to the depsgraph for CPU skinning. */
  owner->EvaluatePoseNow();
  owner->TagPoseUpdate();
}

/** \} */
