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

/** \file gameengine/Ketsji/KX_GameCloth.cpp
 *  \ingroup ketsji
 *
 * Real-time game cloth solver. See KX_GameCloth.h.
 */

#include "KX_GameCloth.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <unordered_set>

#include "BKE_deform.hh"
#include "BKE_idprop.hh"
#include "BKE_object.hh"
#include "BLI_task.hh"
#include "DEG_depsgraph_query.hh"
#include "DNA_ID.h"
#include "DNA_mesh_types.h"
#include "DNA_meshdata_types.h"
#include "DNA_object_types.h"

#include "MT_Matrix3x3.h"

#include "KX_GameObject.h"

using namespace blender;

namespace {

/* ------------------------------------------------------------------ */
/* IDProperty helpers                                                  */

const IDProperty *cloth_group(const Object *ob)
{
  if (!ob || !ob->id.system_properties) {
    return nullptr;
  }
  const IDProperty *grp = IDP_GetPropertyFromGroup_null(ob->id.system_properties, "upbge_cloth");
  return (grp && grp->type == IDP_GROUP) ? grp : nullptr;
}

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

std::string idp_string(const IDProperty *group, const char *name, const std::string &def)
{
  const IDProperty *p = IDP_GetPropertyFromGroup_null(group, name);
  if (!p || p->type != IDP_STRING) {
    return def;
  }
  return std::string(IDP_string_get(p));
}

void idp_float3(const IDProperty *group, const char *name, float r[3])
{
  const IDProperty *p = IDP_GetPropertyFromGroup_null(group, name);
  if (p && p->type == IDP_ARRAY && p->subtype == IDP_FLOAT && p->len >= 3) {
    const float *v = IDP_array_float_get(p);
    r[0] = v[0];
    r[1] = v[1];
    r[2] = v[2];
  }
}

/* ------------------------------------------------------------------ */
/* Tiny vector helpers on interleaved xyz arrays                       */

inline float *at(std::vector<float> &v, int i)
{
  return &v[size_t(i) * 3];
}
inline const float *at(const std::vector<float> &v, int i)
{
  return &v[size_t(i) * 3];
}
inline float len3(const float d[3])
{
  return std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
}

}  // namespace

/* ------------------------------------------------------------------ */

bool KX_GameCloth::IsEnabled(Object *ob)
{
  if (!ob || ob->type != OB_MESH) {
    return false;
  }
  const IDProperty *g = cloth_group(ob);
  return g && idp_bool(g, "enabled", false);
}

void KX_GameCloth::Reset()
{
  m_initialized = false;
  m_hasTime = false;
}

bool KX_GameCloth::ReadSettings(Object *ob)
{
  const IDProperty *g = cloth_group(ob);
  if (!g || !idp_bool(g, "enabled", false)) {
    return false;
  }
  KX_GameClothSettings s;
  s.weight_group = idp_string(g, "weight_group", s.weight_group);
  s.stiffness = idp_float(g, "stiffness", s.stiffness);
  s.bending = idp_float(g, "bending", s.bending);
  s.damping = idp_float(g, "damping", s.damping);
  s.air_drag = idp_float(g, "air_drag", s.air_drag);
  s.gravity = idp_float(g, "gravity", s.gravity);
  s.max_distance = idp_float(g, "max_distance", s.max_distance);
  s.shape_retention = idp_float(g, "shape_retention", s.shape_retention);
  s.thickness = idp_float(g, "thickness", s.thickness);
  s.speed = idp_float(g, "speed", s.speed);
  s.influence = idp_float(g, "influence", s.influence);
  idp_float3(g, "wind", s.wind);
  s.turbulence = idp_float(g, "turbulence", s.turbulence);
  s.iterations = std::clamp(int(idp_float(g, "iterations", float(s.iterations))), 1, 32);
  m_settings = s;
  return true;
}

void KX_GameCloth::Build(Object *ob, Mesh *me, const float scale[3])
{
  Mesh *me_orig = id_cast<Mesh *>(ob->data);
  const int n = me->verts_num;
  m_numVerts = n;
  m_numEdges = int(me->edges().size());
  m_builtGroup = m_settings.weight_group;
  m_constraints.clear();
  m_initialized = false;

  /* --- Weights from the vertex group (0 = skinned, 1 = simulated). --- */
  m_weight.assign(size_t(n), 0.0f);
  const Span<MDeformVert> dverts = me->deform_verts();
  const int group = BKE_defgroup_name_index(&me_orig->vertex_group_names,
                                            m_settings.weight_group);
  if (group >= 0 && dverts.size() == size_t(n)) {
    for (int i = 0; i < n; i++) {
      m_weight[i] = std::clamp(BKE_defvert_find_weight(&dverts[i], group), 0.0f, 1.0f);
    }
    m_warnedGroup = false;
  }
  else if (!m_warnedGroup) {
    m_warnedGroup = true;
    std::cout << "Game Cloth: object \"" << (ob->id.name + 2) << "\" has no vertex group \""
              << m_settings.weight_group
              << "\", nothing will move. Paint the loose parts white in that group."
              << std::endl;
  }
  m_simVerts.clear();
  for (int i = 0; i < n; i++) {
    if (m_weight[i] > 1e-4f) {
      m_simVerts.push_back(i);
    }
  }

  /* --- Rest positions: undeformed mesh when topology matches, scaled to world size. --- */
  std::vector<float> rest(static_cast<size_t>(n) * 3);
  const bool useOrig = me_orig && me_orig->verts_num == n;
  const Span<float3> restPos = useOrig ? me_orig->vert_positions() : me->vert_positions();
  for (int i = 0; i < n; i++) {
    rest[size_t(i) * 3 + 0] = restPos[i].x * scale[0];
    rest[size_t(i) * 3 + 1] = restPos[i].y * scale[1];
    rest[size_t(i) * 3 + 2] = restPos[i].z * scale[2];
  }

  /* Only constraints touching at least one simulated vertex matter. */
  auto add = [&](int a, int b, bool bend) {
    if (a == b || (m_weight[a] <= 1e-4f && m_weight[b] <= 1e-4f)) {
      return;
    }
    const float *pa = at(rest, a), *pb = at(rest, b);
    const float d[3] = {pb[0] - pa[0], pb[1] - pa[1], pb[2] - pa[2]};
    const float l = len3(d);
    if (l > 1e-6f) {
      m_constraints.push_back({a, b, l, bend});
    }
  };
  auto key = [](int a, int b) -> uint64_t {
    if (a > b) {
      std::swap(a, b);
    }
    return (uint64_t(uint32_t(a)) << 32) | uint32_t(b);
  };

  std::unordered_set<uint64_t> used;
  std::vector<std::vector<int>> neighbors(static_cast<size_t>(n));

  /* Stretch: mesh edges. */
  for (const int2 &e : me->edges()) {
    const int a = e[0], b = e[1];
    if (used.insert(key(a, b)).second) {
      add(a, b, false);
      neighbors[a].push_back(b);
      neighbors[b].push_back(a);
    }
  }

  /* Shear: quad diagonals. */
  const OffsetIndices<int> faces = me->faces();
  const Span<int> corner_verts = me->corner_verts();
  for (const int f : faces.index_range()) {
    const IndexRange face = faces[f];
    if (face.size() == 4) {
      const int v0 = corner_verts[face[0]], v1 = corner_verts[face[1]];
      const int v2 = corner_verts[face[2]], v3 = corner_verts[face[3]];
      if (used.insert(key(v0, v2)).second) {
        add(v0, v2, false);
      }
      if (used.insert(key(v1, v3)).second) {
        add(v1, v3, false);
      }
    }
  }

  /* Bending: pairs of neighbors on opposite sides of a vertex (skip one vertex). */
  for (int v = 0; v < n; v++) {
    const std::vector<int> &nb = neighbors[v];
    const float *pv = at(rest, v);
    for (size_t i = 0; i < nb.size(); i++) {
      const float *pa = at(rest, nb[i]);
      float da[3] = {pa[0] - pv[0], pa[1] - pv[1], pa[2] - pv[2]};
      const float la = len3(da);
      if (la < 1e-6f) {
        continue;
      }
      for (size_t j = i + 1; j < nb.size(); j++) {
        const float *pb = at(rest, nb[j]);
        float db[3] = {pb[0] - pv[0], pb[1] - pv[1], pb[2] - pv[2]};
        const float lb = len3(db);
        if (lb < 1e-6f) {
          continue;
        }
        const float c = (da[0] * db[0] + da[1] * db[1] + da[2] * db[2]) / (la * lb);
        if (c < -0.7f && used.insert(key(nb[i], nb[j])).second) {
          add(nb[i], nb[j], true);
        }
      }
    }
  }

  m_pos.assign(size_t(n) * 3, 0.0f);
  m_prev.assign(size_t(n) * 3, 0.0f);
  m_skin.assign(size_t(n) * 3, 0.0f);
  m_prevSkin.assign(size_t(n) * 3, 0.0f);
}

void KX_GameCloth::Step(KX_GameObject *owner,
                        Depsgraph *depsgraph,
                        double curtime,
                        const std::vector<BL_JiggleCollider> &colliders)
{
  Object *ob = owner->GetBlenderObject();
  if (!ob || !ReadSettings(ob)) {
    return;
  }
  Mesh *me_orig = id_cast<Mesh *>(ob->data);
  if (me_orig && me_orig->is_running_gpu_animation_playback) {
    if (!m_warnedGpu) {
      m_warnedGpu = true;
      std::cout << "Game Cloth: object \"" << (ob->id.name + 2)
                << "\" uses GPU skinning, game cloth needs CPU skinning (disabled for this mesh)."
                << std::endl;
    }
    return;
  }
  Object *ob_eval = DEG_get_evaluated(depsgraph, ob);
  if (!ob_eval) {
    return;
  }
  Mesh *me = BKE_object_get_evaluated_mesh(ob_eval);
  if (!me || me->verts_num == 0) {
    return;
  }

  /* World transform (same convention as the rest of the BGE: world = R * (S * local) + T). */
  const MT_Matrix3x3 &mtOri = owner->NodeGetWorldOrientation();
  const MT_Vector3 &mtPos = owner->NodeGetWorldPosition();
  const MT_Vector3 &mtScale = owner->NodeGetWorldScaling();
  float R[3][3], T[3], S[3];
  for (int i = 0; i < 3; i++) {
    for (int j = 0; j < 3; j++) {
      R[i][j] = float(mtOri[i][j]);
    }
    T[i] = float(mtPos[i]);
    S[i] = float(mtScale[i]);
    if (std::fabs(S[i]) < 1e-6f) {
      S[i] = 1e-6f;
    }
  }

  if (me->verts_num != m_numVerts || int(me->edges().size()) != m_numEdges ||
      m_builtGroup != m_settings.weight_group)
  {
    Build(ob, me, S);
  }
  if (m_simVerts.empty()) {
    return;
  }

  const KX_GameClothSettings &s = m_settings;
  const int n = m_numVerts;

  /* Time step. */
  if (!m_hasTime) {
    m_lastTime = curtime;
    m_hasTime = true;
  }
  float dt = float(curtime - m_lastTime);
  m_lastTime = curtime;
  dt = std::min(dt, 1.0f / 15.0f) * std::max(0.0f, s.speed);

  /* Skinned positions (this frame's depsgraph result) to world space. */
  const Span<float3> skinLocal = me->vert_positions();
  m_prevSkin.swap(m_skin);
  threading::parallel_for(IndexRange(n), 2048, [&](const IndexRange range) {
    for (const int64_t i : range) {
      const float l[3] = {skinLocal[i].x * S[0], skinLocal[i].y * S[1], skinLocal[i].z * S[2]};
      float *w = at(m_skin, int(i));
      for (int r = 0; r < 3; r++) {
        w[r] = R[r][0] * l[0] + R[r][1] * l[1] + R[r][2] * l[2] + T[r];
      }
    }
  });

  /* (Re)initialize on first frame or after a teleport. */
  const float objMove[3] = {T[0] - m_lastObjectPos[0], T[1] - m_lastObjectPos[1],
                            T[2] - m_lastObjectPos[2]};
  const bool teleported = m_initialized && len3(objMove) > 2.0f;
  memcpy(m_lastObjectPos, T, sizeof(T));
  if (!m_initialized || teleported) {
    m_pos = m_skin;
    m_prev = m_skin;
    m_prevSkin = m_skin;
    m_initialized = true;
  }

  if (dt > 0.0f) {
    const int substeps = std::clamp(int(std::ceil(dt / (1.0f / 90.0f))), 1, 4);
    const float h = dt / float(substeps);
    const float gz = -9.81f * s.gravity;
    const float damp = 1.0f - std::clamp(s.damping, 0.0f, 1.0f);
    const float kStretch = 1.0f - std::pow(1.0f - std::clamp(s.stiffness, 0.0f, 0.999f),
                                           1.0f / float(s.iterations));
    const float kBend = 1.0f - std::pow(1.0f - std::clamp(s.bending, 0.0f, 0.999f),
                                        1.0f / float(s.iterations));
    const float retention = std::clamp(s.shape_retention, 0.0f, 1.0f);
    const float drag = std::max(0.0f, s.air_drag);

    for (int st = 0; st < substeps; st++) {
      const float t = float(st + 1) / float(substeps);
      const float time = float(curtime) + h * float(st);

      /* 1) Predict (verlet) with gravity, wind and air drag. */
      threading::parallel_for(IndexRange(int64_t(m_simVerts.size())), 1024, [&](const IndexRange r) {
        for (const int64_t k : r) {
          const int i = m_simVerts[k];
          float *x = at(m_pos, i);
          float *p = at(m_prev, i);
          float wind[3] = {s.wind[0], s.wind[1], s.wind[2]};
          if (s.turbulence > 0.0f) {
            const float g = 1.0f + s.turbulence * std::sin(time * 3.1f + float(i) * 0.37f) *
                                       std::cos(time * 1.7f + float(i) * 0.11f);
            wind[0] *= g;
            wind[1] *= g;
            wind[2] *= g;
          }
          for (int c = 0; c < 3; c++) {
            const float v = (x[c] - p[c]) / h;
            float a = drag * (wind[c] - v);
            if (c == 2) {
              a += gz;
            }
            const float nx = x[c] + (x[c] - p[c]) * damp + a * h * h;
            p[c] = x[c];
            x[c] = nx;
          }
        }
      });

      /* Skinned (fixed) vertices follow the skin, interpolated across substeps. */
      for (int i = 0; i < n; i++) {
        if (m_weight[i] <= 1e-4f) {
          const float *a = at(m_prevSkin, i), *b = at(m_skin, i);
          float *x = at(m_pos, i), *p = at(m_prev, i);
          for (int c = 0; c < 3; c++) {
            p[c] = x[c];
            x[c] = a[c] + (b[c] - a[c]) * t;
          }
        }
      }

      /* 2) Distance constraints (Gauss-Seidel). */
      for (int it = 0; it < s.iterations; it++) {
        for (const Constraint &cn : m_constraints) {
          const float wa = (m_weight[cn.a] > 1e-4f) ? 1.0f : 0.0f;
          const float wb = (m_weight[cn.b] > 1e-4f) ? 1.0f : 0.0f;
          const float wsum = wa + wb;
          if (wsum <= 0.0f) {
            continue;
          }
          float *xa = at(m_pos, cn.a), *xb = at(m_pos, cn.b);
          const float d[3] = {xb[0] - xa[0], xb[1] - xa[1], xb[2] - xa[2]};
          const float l = len3(d);
          if (l < 1e-9f) {
            continue;
          }
          const float k = cn.bend ? kBend : kStretch;
          const float corr = k * (l - cn.rest) / (l * wsum);
          for (int c = 0; c < 3; c++) {
            xa[c] += wa * corr * d[c];
            xb[c] -= wb * corr * d[c];
          }
        }
      }

      /* 3) Shape retention, collisions and max distance (independent per vertex). */
      threading::parallel_for(IndexRange(int64_t(m_simVerts.size())), 1024, [&](const IndexRange r) {
        for (const int64_t k : r) {
          const int i = m_simVerts[k];
          float *x = at(m_pos, i);
          const float *a = at(m_prevSkin, i), *b = at(m_skin, i);
          const float skin[3] = {a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t,
                                 a[2] + (b[2] - a[2]) * t};
          for (int c = 0; c < 3; c++) {
            x[c] += (skin[c] - x[c]) * retention;
          }

          for (const BL_JiggleCollider &col : colliders) {
            const float ca[3] = {float(col.start[0]), float(col.start[1]), float(col.start[2])};
            const float cb[3] = {float(col.end[0]), float(col.end[1]), float(col.end[2])};
            const float ab[3] = {cb[0] - ca[0], cb[1] - ca[1], cb[2] - ca[2]};
            const float ab2 = ab[0] * ab[0] + ab[1] * ab[1] + ab[2] * ab[2];
            float tt = 0.0f;
            if (ab2 > 1e-12f) {
              tt = ((x[0] - ca[0]) * ab[0] + (x[1] - ca[1]) * ab[1] + (x[2] - ca[2]) * ab[2]) /
                   ab2;
              tt = std::clamp(tt, 0.0f, 1.0f);
            }
            const float cp[3] = {ca[0] + ab[0] * tt, ca[1] + ab[1] * tt, ca[2] + ab[2] * tt};
            const float d[3] = {x[0] - cp[0], x[1] - cp[1], x[2] - cp[2]};
            const float dl = len3(d);
            const float rad = col.radius + s.thickness;
            if (dl < rad && dl > 1e-7f) {
              for (int c = 0; c < 3; c++) {
                x[c] = cp[c] + d[c] / dl * rad;
              }
            }
          }

          /* Max distance: the tether that keeps game cloth stable. */
          const float maxd = s.max_distance * m_weight[i];
          const float d[3] = {x[0] - skin[0], x[1] - skin[1], x[2] - skin[2]};
          const float dl = len3(d);
          if (dl > maxd) {
            const float f = (dl > 1e-9f) ? maxd / dl : 0.0f;
            for (int c = 0; c < 3; c++) {
              x[c] = skin[c] + d[c] * f;
            }
          }
          if (!std::isfinite(x[0]) || !std::isfinite(x[1]) || !std::isfinite(x[2])) {
            memcpy(x, skin, sizeof(skin));
            memcpy(at(m_prev, i), skin, sizeof(skin));
          }
        }
      });
    }
  }

  /* 4) Write back into the evaluated mesh (object space), before drawing. */
  float Rt[3][3];
  for (int i = 0; i < 3; i++) {
    for (int j = 0; j < 3; j++) {
      Rt[i][j] = R[j][i];
    }
  }
  const float influence = std::clamp(s.influence, 0.0f, 1.0f);
  MutableSpan<float3> out = me->vert_positions_for_write();
  threading::parallel_for(IndexRange(int64_t(m_simVerts.size())), 2048, [&](const IndexRange r) {
    for (const int64_t k : r) {
      const int i = m_simVerts[k];
      const float *x = at(m_pos, i), *sk = at(m_skin, i);
      float w[3];
      for (int c = 0; c < 3; c++) {
        w[c] = sk[c] + (x[c] - sk[c]) * influence - T[c];
      }
      float l[3];
      for (int c = 0; c < 3; c++) {
        l[c] = (Rt[c][0] * w[0] + Rt[c][1] * w[1] + Rt[c][2] * w[2]) / S[c];
      }
      out[i] = float3(l[0], l[1], l[2]);
    }
  });
  me->tag_positions_changed();
}
