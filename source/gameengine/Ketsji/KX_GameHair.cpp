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

/** \file gameengine/Ketsji/KX_GameHair.cpp
 *  \ingroup ketsji
 *
 * Real-time strand hair solver. See KX_GameHair.h.
 */

#include "KX_GameHair.h"

#include <algorithm>
#include <cmath>
#include <cfloat>
#include <cstring>

#include "BKE_attribute.hh"
#include "BKE_curves.hh"
#include "BKE_idprop.hh"
#include "BLI_task.hh"
#include "DEG_depsgraph_query.hh"
#include "DNA_ID.h"
#include "DNA_curves_types.h"
#include "DNA_object_types.h"

#include "MT_Matrix3x3.h"

#include "KX_GameObject.h"

using namespace blender;

namespace {

const IDProperty *hair_group(const Object *ob)
{
  if (!ob || !ob->id.system_properties) {
    return nullptr;
  }
  const IDProperty *grp = IDP_GetPropertyFromGroup_null(ob->id.system_properties, "upbge_hair");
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

inline float *at(std::vector<float> &v, int64_t i)
{
  return &v[size_t(i) * 3];
}
inline const float *at(const std::vector<float> &v, int64_t i)
{
  return &v[size_t(i) * 3];
}
inline float len3(const float d[3])
{
  return std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
}

}  // namespace

bool KX_GameHair::IsEnabled(Object *ob)
{
  if (!ob || ob->type != OB_CURVES) {
    return false;
  }
  const IDProperty *g = hair_group(ob);
  return g && idp_float(g, "enabled", 0.0f) != 0.0f;
}

void KX_GameHair::Reset()
{
  m_initialized = false;
  m_hasTime = false;
}

void KX_GameHair::ReleaseMemory()
{
  std::vector<float>().swap(m_pos);
  std::vector<float>().swap(m_prev);
  std::vector<float>().swap(m_target);
  std::vector<float>().swap(m_prevTarget);
  std::vector<float>().swap(m_pointStiffness);
  std::vector<float>().swap(m_targetNow);
  std::vector<float>().swap(m_offset);
  m_numPoints = -1;
  m_numCurves = -1;
  Reset();
}

bool KX_GameHair::GetBounds(MT_Vector3 &r_center, float &r_radius) const
{
  if (!m_hasBounds) {
    return false;
  }
  r_center = MT_Vector3(m_boundsCenter[0], m_boundsCenter[1], m_boundsCenter[2]);
  r_radius = m_boundsRadius;
  return true;
}

bool KX_GameHair::ReadSettings(Object *ob)
{
  const IDProperty *g = hair_group(ob);
  if (!g || idp_float(g, "enabled", 0.0f) == 0.0f) {
    return false;
  }
  KX_GameHairSettings s;
  s.stiffness = idp_float(g, "stiffness", s.stiffness);
  s.tip_softness = idp_float(g, "tip_softness", s.tip_softness);
  s.damping = idp_float(g, "damping", s.damping);
  s.air_drag = idp_float(g, "air_drag", s.air_drag);
  s.gravity = idp_float(g, "gravity", s.gravity);
  s.follow_damping = idp_float(g, "follow_damping", s.follow_damping);
  s.thickness = idp_float(g, "thickness", s.thickness);
  s.speed = idp_float(g, "speed", s.speed);
  s.influence = idp_float(g, "influence", s.influence);
  idp_float3(g, "wind", s.wind);
  s.turbulence = idp_float(g, "turbulence", s.turbulence);
  m_settings = s;
  return true;
}

void KX_GameHair::Step(KX_GameObject *owner,
                       Depsgraph *depsgraph,
                       double curtime,
                       const std::vector<BL_JiggleCollider> &colliders,
                       bool simulate)
{
  Object *ob = owner->GetBlenderObject();
  if (!ob || !ReadSettings(ob)) {
    return;
  }
  Object *ob_eval = DEG_get_evaluated(depsgraph, ob);
  if (!ob_eval || ob_eval->type != OB_CURVES || !ob_eval->data) {
    return;
  }
  /* The evaluated Curves datablock is what the draw engine uses for this object. */
  Curves *curves_id = id_cast<Curves *>(ob_eval->data);
  bke::CurvesGeometry &curves = curves_id->geometry.wrap();
  const int numPoints = curves.points_num();
  const int numCurves = curves.curves_num();
  if (numPoints == 0 || numCurves == 0) {
    return;
  }

  /* World transform: world = R * (S * local) + T. */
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

  const bool topologyChanged = numPoints != m_numPoints || numCurves != m_numCurves;
  if (topologyChanged) {
    m_numPoints = numPoints;
    m_numCurves = numCurves;
    m_pos.assign(size_t(numPoints) * 3, 0.0f);
    m_prev.assign(size_t(numPoints) * 3, 0.0f);
    m_target.assign(size_t(numPoints) * 3, 0.0f);
    m_prevTarget.assign(size_t(numPoints) * 3, 0.0f);
    m_targetNow.assign(size_t(numPoints) * 3, 0.0f);
    m_offset.assign(size_t(numPoints) * 3, 0.0f);
    m_initialized = false;
  }

  const KX_GameHairSettings &s = m_settings;

  /* Skipped (LOD) frames don't consume time; long gaps (culled) restart from the groom. */
  if (m_hasTime && curtime - m_lastTime > 0.5) {
    m_initialized = false;
    m_hasTime = false;
  }
  if (!m_hasTime) {
    m_lastTime = curtime;
    m_hasTime = true;
  }
  float dt = 0.0f;
  if (simulate) {
    dt = float(curtime - m_lastTime);
    m_lastTime = curtime;
    dt = std::min(dt, 1.0f / 15.0f) * std::max(0.0f, s.speed);
  }

  /* Styled + surface-deformed positions of this frame, in world space (+ bounds). */
  const Span<float3> evalPos = curves.positions();
  threading::parallel_for(IndexRange(numPoints), 4096, [&](const IndexRange range) {
    for (const int64_t i : range) {
      const float l[3] = {evalPos[i].x * S[0], evalPos[i].y * S[1], evalPos[i].z * S[2]};
      float *w = at(m_targetNow, i);
      for (int r = 0; r < 3; r++) {
        w[r] = R[r][0] * l[0] + R[r][1] * l[1] + R[r][2] * l[2] + T[r];
      }
    }
  });
  {
    float mn[3] = {FLT_MAX, FLT_MAX, FLT_MAX}, mx[3] = {-FLT_MAX, -FLT_MAX, -FLT_MAX};
    for (int64_t i = 0; i < numPoints; i++) {
      const float *w = at(m_targetNow, i);
      for (int r = 0; r < 3; r++) {
        mn[r] = std::min(mn[r], w[r]);
        mx[r] = std::max(mx[r], w[r]);
      }
    }
    const float ext[3] = {mx[0] - mn[0], mx[1] - mn[1], mx[2] - mn[2]};
    for (int r = 0; r < 3; r++) {
      m_boundsCenter[r] = (mn[r] + mx[r]) * 0.5f;
    }
    m_boundsRadius = len3(ext) * 0.5f;
    m_hasBounds = true;
  }
  if (simulate) {
    m_prevTarget.swap(m_target);
    m_target.swap(m_targetNow);
  }

  const float objMove[3] = {T[0] - m_lastObjectPos[0], T[1] - m_lastObjectPos[1],
                            T[2] - m_lastObjectPos[2]};
  const bool teleported = m_initialized && len3(objMove) > 2.0f;
  memcpy(m_lastObjectPos, T, sizeof(T));
  if (!m_initialized || teleported) {
    if (!simulate) {
      m_target = m_targetNow;
    }
    m_pos = m_target;
    m_prev = m_target;
    m_prevTarget = m_target;
    std::fill(m_offset.begin(), m_offset.end(), 0.0f);
    m_initialized = true;
  }

  const OffsetIndices<int> points_by_curve = curves.points_by_curve();

  /* Optional per point stiffness multiplier set in Edit Mode (attribute "hair_stiffness",
   * 0..1, default 1). Interpolated children inherit it from their guides. */
  m_pointStiffness.resize(size_t(numPoints));
  {
    const bke::AttributeAccessor attributes = curves.attributes();
    const VArray<float> stiffAttr =
        attributes.lookup_or_default<float>("hair_stiffness", bke::AttrDomain::Point, 1.0f)
            .varray;
    threading::parallel_for(IndexRange(numPoints), 8192, [&](const IndexRange range) {
      for (const int64_t i : range) {
        m_pointStiffness[size_t(i)] = std::clamp(stiffAttr[i], 0.0f, 1.0f);
      }
    });
  }

  if (simulate && dt > 0.0f) {
    /* Fixed internal step (1/90 s) with a time accumulator, like game physics engines:
     * the result is the same at 30 or 144 FPS and at reduced LOD rates. Up to 8 steps per
     * call (a quarter rate frame at 60 FPS needs 6). */
    constexpr float kStep = 1.0f / 90.0f;
    m_accumulator = std::min(m_accumulator + dt, 8.0f * kStep);
    const int substeps = std::max(1, int(m_accumulator / kStep));
    m_accumulator = std::max(0.0f, m_accumulator - float(substeps) * kStep);
    const float h = kStep;
    const float gz = -9.81f * s.gravity;
    const float damp = 1.0f - std::clamp(s.damping, 0.0f, 1.0f);
    const float drag = std::max(0.0f, s.air_drag);
    const float stiff = std::clamp(s.stiffness, 0.0f, 1.0f);
    const float tipSoft = std::clamp(s.tip_softness, 0.0f, 1.0f);
    const float sDamp = std::clamp(s.follow_damping, 0.0f, 1.0f);
    const float thickness = std::max(0.0f, s.thickness);
    const float baseTime = float(curtime);

    threading::parallel_for(IndexRange(numCurves), 256, [&](const IndexRange curveRange) {
      std::vector<float> corr; /* DFTL corrections of one strand */
      for (const int64_t c : curveRange) {
        const IndexRange pts = points_by_curve[int(c)];
        const int n = int(pts.size());
        if (n < 2) {
          continue;
        }
        const int64_t first = pts.first();
        corr.assign(size_t(n) * 3, 0.0f);

        for (int st = 0; st < substeps; st++) {
          const float t = float(st + 1) / float(substeps);
          const float time = baseTime + h * float(st);

          auto target_at = [&](int64_t i, float out[3]) {
            const float *a = at(m_prevTarget, i), *b = at(m_target, i);
            for (int k = 0; k < 3; k++) {
              out[k] = a[k] + (b[k] - a[k]) * t;
            }
          };

          /* Root follows the scalp. */
          {
            float root[3];
            target_at(first, root);
            float *x = at(m_pos, first), *p = at(m_prev, first);
            memcpy(p, x, sizeof(float) * 3);
            memcpy(x, root, sizeof(root));
          }

          /* Predict. */
          float gust = 1.0f;
          if (s.turbulence > 0.0f) {
            gust += s.turbulence * std::sin(time * 2.7f + float(c) * 0.61f) *
                    std::cos(time * 1.3f + float(c) * 0.17f);
          }
          for (int j = 1; j < n; j++) {
            float *x = at(m_pos, first + j), *p = at(m_prev, first + j);
            for (int k = 0; k < 3; k++) {
              const float v = (x[k] - p[k]) / h;
              float a = drag * (s.wind[k] * gust - v);
              if (k == 2) {
                a += gz;
              }
              const float nx = x[k] + (x[k] - p[k]) * damp + a * h * h;
              p[k] = x[k];
              x[k] = nx;
            }
            /* Shape retention: strong at the root, fading to the tip. */
            const float u = float(j) / float(n - 1);
            /* Frame rate independent: `stiffness` is the fraction of the offset to the styled
             * shape recovered per 1/60 s at the root (scaled down so 1.0 = very stiff). */
            const float sj = stiff * m_pointStiffness[size_t(first + j)];
            const float kFrame = 0.25f * sj * sj * (1.0f - tipSoft * u);
            const float kj = 1.0f - std::pow(1.0f - std::min(kFrame, 0.99f), h * 60.0f);
            if (kj > 0.0f) {
              float tg[3];
              target_at(first + j, tg);
              for (int k = 0; k < 3; k++) {
                x[k] += (tg[k] - x[k]) * kj;
              }
            }
          }

          /* Collisions (before length so the strand slides around the collider). */
          for (int j = 1; j < n; j++) {
            float *x = at(m_pos, first + j);
            for (const BL_JiggleCollider &col : colliders) {
              const float ca[3] = {float(col.start[0]), float(col.start[1]), float(col.start[2])};
              const float cb[3] = {float(col.end[0]), float(col.end[1]), float(col.end[2])};
              const float ab[3] = {cb[0] - ca[0], cb[1] - ca[1], cb[2] - ca[2]};
              const float ab2 = ab[0] * ab[0] + ab[1] * ab[1] + ab[2] * ab[2];
              float tt = 0.0f;
              if (ab2 > 1e-12f) {
                tt = std::clamp(((x[0] - ca[0]) * ab[0] + (x[1] - ca[1]) * ab[1] +
                                 (x[2] - ca[2]) * ab[2]) /
                                    ab2,
                                0.0f,
                                1.0f);
              }
              const float cp[3] = {ca[0] + ab[0] * tt, ca[1] + ab[1] * tt, ca[2] + ab[2] * tt};
              const float d[3] = {x[0] - cp[0], x[1] - cp[1], x[2] - cp[2]};
              const float dl = len3(d);
              const float rad = col.radius + thickness;
              if (dl < rad && dl > 1e-7f) {
                for (int k = 0; k < 3; k++) {
                  x[k] = cp[k] + d[k] / dl * rad;
                }
              }
            }
          }

          /* Dynamic Follow The Leader: exact segment lengths from the styled shape. */
          for (int j = 1; j < n; j++) {
            const float *a = at(m_target, first + j - 1), *b = at(m_target, first + j);
            const float restD[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
            const float rest = len3(restD);
            const float *xp = at(m_pos, first + j - 1);
            float *x = at(m_pos, first + j);
            const float d[3] = {x[0] - xp[0], x[1] - xp[1], x[2] - xp[2]};
            const float l = len3(d);
            float nx[3];
            if (l > 1e-9f) {
              for (int k = 0; k < 3; k++) {
                nx[k] = xp[k] + d[k] / l * rest;
              }
            }
            else {
              for (int k = 0; k < 3; k++) {
                nx[k] = xp[k] + restD[k];
              }
            }
            float *cj = &corr[size_t(j) * 3];
            for (int k = 0; k < 3; k++) {
              cj[k] = nx[k] - x[k];
              x[k] = nx[k];
            }
          }
          /* DFTL velocity correction: v_j += -s * d_{j+1} / h  <=>  prev_j += s * d_{j+1}. */
          for (int j = 1; j < n - 1; j++) {
            float *p = at(m_prev, first + j);
            const float *cn = &corr[size_t(j + 1) * 3];
            for (int k = 0; k < 3; k++) {
              p[k] += sDamp * cn[k];
            }
          }

          for (int j = 1; j < n; j++) {
            float *x = at(m_pos, first + j);
            if (!std::isfinite(x[0]) || !std::isfinite(x[1]) || !std::isfinite(x[2])) {
              for (int jj = 0; jj < n; jj++) {
                memcpy(at(m_pos, first + jj), at(m_target, first + jj), sizeof(float) * 3);
                memcpy(at(m_prev, first + jj), at(m_target, first + jj), sizeof(float) * 3);
              }
              break;
            }
          }
        }
      }
    });
  }

  if (simulate) {
    threading::parallel_for(IndexRange(numPoints), 8192, [&](const IndexRange range) {
      for (const int64_t i : range) {
        const float *x = at(m_pos, i), *tg = at(m_target, i);
        float *o = at(m_offset, i);
        for (int k = 0; k < 3; k++) {
          o[k] = x[k] - tg[k];
        }
      }
    });
  }

  /* Write back (object space) into the evaluated curves, before drawing. */
  float Rt[3][3];
  for (int i = 0; i < 3; i++) {
    for (int j = 0; j < 3; j++) {
      Rt[i][j] = R[j][i];
    }
  }
  const float influence = std::clamp(s.influence, 0.0f, 1.0f);
  /* After the swap on simulated frames the current groom lives in m_target. */
  const std::vector<float> &targetCur = simulate ? m_target : m_targetNow;
  MutableSpan<float3> out = curves.positions_for_write();
  threading::parallel_for(IndexRange(numPoints), 4096, [&](const IndexRange range) {
    for (const int64_t i : range) {
      const float *tg = at(targetCur, i), *o = at(m_offset, i);
      float w[3];
      for (int k = 0; k < 3; k++) {
        w[k] = tg[k] + o[k] * influence - T[k];
      }
      out[i] = float3((Rt[0][0] * w[0] + Rt[0][1] * w[1] + Rt[0][2] * w[2]) / S[0],
                      (Rt[1][0] * w[0] + Rt[1][1] * w[1] + Rt[1][2] * w[2]) / S[1],
                      (Rt[2][0] * w[0] + Rt[2][1] * w[1] + Rt[2][2] * w[2]) / S[2]);
    }
  });
  curves.tag_positions_changed();
}
