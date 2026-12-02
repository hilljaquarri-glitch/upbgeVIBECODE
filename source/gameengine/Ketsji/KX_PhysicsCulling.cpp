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

/** \file gameengine/Ketsji/KX_PhysicsCulling.cpp
 *  \ingroup ketsji
 */

#include "KX_PhysicsCulling.h"

#include <algorithm>
#include <cfloat>
#include <cmath>

#include "BKE_idprop.hh"
#include "DNA_ID.h"
#include "DNA_action_types.h"
#include "DNA_object_types.h"
#include "DNA_scene_types.h"

#include "BL_ArmatureObject.h"
#include "KX_Camera.h"
#include "KX_GameObject.h"
#include "KX_Scene.h"

using namespace blender;

double KX_ScenePerformanceSetting(blender::Scene *scene, const char *name, double def)
{
  if (!scene || !scene->id.system_properties) {
    return def;
  }
  const IDProperty *grp = IDP_GetPropertyFromGroup_null(scene->id.system_properties,
                                                        "upbge_performance");
  if (!grp || grp->type != IDP_GROUP) {
    return def;
  }
  const IDProperty *p = IDP_GetPropertyFromGroup_null(grp, name);
  if (!p) {
    return def;
  }
  switch (p->type) {
    case IDP_FLOAT:
      return IDP_float_get(p);
    case IDP_DOUBLE:
      return IDP_double_get(p);
    case IDP_INT:
      return IDP_int_get(p);
    case IDP_BOOLEAN:
      return IDP_bool_get(p) ? 1.0 : 0.0;
    default:
      return def;
  }
}

void KX_PhysicsCulling::BeginFrame(KX_Scene *scene, double frameTime)
{
  if (frameTime == m_lastFrameTime) {
    return; /* already done this frame */
  }
  m_lastFrameTime = frameTime;
  m_frameCounter++;

  blender::Scene *sce = scene->GetBlenderScene();
  KX_PhysicsCullingSettings s;
  s.cull_hidden = KX_ScenePerformanceSetting(sce, "cull_hidden", s.cull_hidden) != 0.0;
  s.cull_offscreen = KX_ScenePerformanceSetting(sce, "cull_offscreen", s.cull_offscreen) != 0.0;
  s.cull_offscreen_animation = KX_ScenePerformanceSetting(
                                   sce, "cull_offscreen_animation", s.cull_offscreen_animation) !=
                               0.0;
  s.physics_lod = KX_ScenePerformanceSetting(sce, "physics_lod", s.physics_lod) != 0.0;
  s.lod_near = float(KX_ScenePerformanceSetting(sce, "lod_near", s.lod_near));
  s.lod_far = std::max(s.lod_near, float(KX_ScenePerformanceSetting(sce, "lod_far", s.lod_far)));
  s.free_after = float(KX_ScenePerformanceSetting(sce, "free_after", s.free_after));
  m_settings = s;

  KX_Camera *cam = scene->GetActiveCamera();
  m_hasCamera = cam != nullptr;
  if (cam) {
    m_frustum = cam->GetFrustum();
    m_cameraPos = cam->NodeGetWorldPosition();
  }
}

KX_SimLevel KX_PhysicsCulling::Classify(bool visible,
                                        const MT_Vector3 &center,
                                        float radius) const
{
  if (!visible && m_settings.cull_hidden) {
    return KX_SimLevel::CULLED;
  }
  if (!m_hasCamera) {
    return KX_SimLevel::FULL;
  }
  /* Generous margin: things just outside the view (or casting shadows into it) keep going. */
  const float r = radius * 1.25f + 0.5f;
  if (m_settings.cull_offscreen &&
      m_frustum.SphereInsideFrustum(center, r) == SG_Frustum::OUTSIDE)
  {
    return KX_SimLevel::CULLED;
  }
  if (!m_settings.physics_lod) {
    return KX_SimLevel::FULL;
  }
  const float dist = std::max(0.0f, float((center - m_cameraPos).length()) - radius);
  if (dist <= m_settings.lod_near) {
    return KX_SimLevel::FULL;
  }
  if (dist <= m_settings.lod_far) {
    return KX_SimLevel::HALF;
  }
  return KX_SimLevel::QUARTER;
}

bool KX_PhysicsCulling::ShouldSimulate(KX_SimLevel level, uint32_t phase) const
{
  switch (level) {
    case KX_SimLevel::FULL:
      return true;
    case KX_SimLevel::HALF:
      return ((m_frameCounter + phase) & 1u) == 0;
    case KX_SimLevel::QUARTER:
      return ((m_frameCounter + phase) & 3u) == 0;
    case KX_SimLevel::CULLED:
    default:
      return false;
  }
}

bool KX_PhysicsCulling::ArmatureVisible(BL_ArmatureObject *arm)
{
  bool hasMesh = false;
  for (KX_GameObject *child : arm->GetChildren()) {
    blender::Object *ob = child->GetBlenderObject();
    if (!ob || ob->type != OB_MESH) {
      continue;
    }
    hasMesh = true;
    if (child->GetVisible()) {
      return true;
    }
  }
  /* An armature driving no mesh is probably used by logic: treat it as visible. */
  return !hasMesh;
}

void KX_PhysicsCulling::ArmatureBounds(BL_ArmatureObject *arm,
                                       MT_Vector3 &r_center,
                                       float &r_radius)
{
  const MT_Matrix3x3 &ori = arm->NodeGetWorldOrientation();
  const MT_Vector3 &pos = arm->NodeGetWorldPosition();
  const MT_Vector3 &scale = arm->NodeGetWorldScaling();
  blender::Object *ob = arm->GetArmatureObject();
  if (!ob || !ob->pose) {
    r_center = pos;
    r_radius = 2.0f;
    return;
  }
  MT_Vector3 mn(FLT_MAX, FLT_MAX, FLT_MAX), mx(-FLT_MAX, -FLT_MAX, -FLT_MAX);
  bool any = false;
  for (bPoseChannel *pchan = ob->pose->chanbase.first(); pchan; pchan = pchan->next) {
    for (const float *p : {pchan->pose_head, pchan->pose_tail}) {
      const MT_Vector3 w = ori * (MT_Vector3(p[0], p[1], p[2]) * scale) + pos;
      for (int i = 0; i < 3; i++) {
        mn[i] = std::min(mn[i], w[i]);
        mx[i] = std::max(mx[i], w[i]);
      }
      any = true;
    }
  }
  if (!any) {
    r_center = pos;
    r_radius = 2.0f;
    return;
  }
  r_center = (mn + mx) * 0.5;
  /* Meshes extend past the bones a bit. */
  r_radius = float((mx - mn).length()) * 0.5f + 0.5f;
}

bool KX_PhysicsCulling::CullArmatureAnimation(BL_ArmatureObject *arm) const
{
  const bool visible = ArmatureVisible(arm);
  if (!visible) {
    return m_settings.cull_hidden;
  }
  if (!m_settings.cull_offscreen_animation || !m_hasCamera) {
    return false;
  }
  MT_Vector3 center;
  float radius;
  ArmatureBounds(arm, center, radius);
  return m_frustum.SphereInsideFrustum(center, radius * 1.25f + 0.5f) == SG_Frustum::OUTSIDE;
}
