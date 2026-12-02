# SPDX-License-Identifier: GPL-2.0-or-later
"""
UPBGE Game Performance - Unity style quality tiers and adaptive samples.

Render Properties > Game Performance (UPBGE):
  - Quality: Low / Medium / High / Ultra set EEVEE's expensive features (shadows, ray tracing,
    GI, volumetrics, motion blur...) to game friendly values in one click, like Unity's
    Quality Settings. Every value stays editable afterwards in the normal EEVEE panels.
  - Frame Rate: the cap now sleeps instead of busy waiting (fixes the constant CPU usage).
  - Adaptive Samples: the engine always renders 1 EEVEE pass per frame and adds passes only
    while the frame stays within the FPS budget (read by KX_Scene::GetSamplesPerFrame).
"""

import bpy
from bpy.props import BoolProperty, EnumProperty, FloatProperty, IntProperty, PointerProperty
from bpy.types import Operator, Panel, PropertyGroup


# Per tier values. Paths are relative to the scene. Missing properties are skipped.
TIERS = {
    'LOW': {
        "eevee.use_shadows": True,
        "eevee.shadow_resolution_scale": 0.25,
        "eevee.shadow_ray_count": 1,
        "eevee.shadow_step_count": 2,
        "eevee.shadow_pool_size": '256',
        "eevee.use_raytracing": False,
        "eevee.fast_gi_method": 'AMBIENT_OCCLUSION_ONLY',
        "eevee.volumetric_tile_size": '16',
        "eevee.volumetric_samples": 32,
        "eevee.use_volumetric_shadows": False,
        "eevee.use_motion_blur": False,
        "eevee.use_bokeh_jittered": False,
        "eevee.use_taa_reprojection": True,
        "game_settings.samp_per_frame": 1,
        "upbge_performance.max_samples": 1,
    },
    'MEDIUM': {
        "eevee.use_shadows": True,
        "eevee.shadow_resolution_scale": 0.5,
        "eevee.shadow_ray_count": 1,
        "eevee.shadow_step_count": 3,
        "eevee.shadow_pool_size": '512',
        "eevee.use_raytracing": False,
        "eevee.fast_gi_method": 'AMBIENT_OCCLUSION_ONLY',
        "eevee.volumetric_tile_size": '8',
        "eevee.volumetric_samples": 48,
        "eevee.use_volumetric_shadows": False,
        "eevee.use_motion_blur": False,
        "eevee.use_bokeh_jittered": False,
        "eevee.use_taa_reprojection": True,
        "game_settings.samp_per_frame": 1,
        "upbge_performance.max_samples": 2,
    },
    'HIGH': {
        "eevee.use_shadows": True,
        "eevee.shadow_resolution_scale": 0.75,
        "eevee.shadow_ray_count": 1,
        "eevee.shadow_step_count": 6,
        "eevee.shadow_pool_size": '1024',
        "eevee.use_raytracing": True,
        "eevee.ray_tracing_method": 'SCREEN',
        "eevee.ray_tracing_options.resolution_scale": '4',
        "eevee.fast_gi_method": 'GLOBAL_ILLUMINATION',
        "eevee.volumetric_tile_size": '8',
        "eevee.volumetric_samples": 64,
        "eevee.use_volumetric_shadows": True,
        "eevee.use_motion_blur": False,
        "eevee.use_taa_reprojection": True,
        "game_settings.samp_per_frame": 1,
        "upbge_performance.max_samples": 4,
    },
    'ULTRA': {
        "eevee.use_shadows": True,
        "eevee.shadow_resolution_scale": 1.0,
        "eevee.shadow_ray_count": 2,
        "eevee.shadow_step_count": 6,
        "eevee.shadow_pool_size": '2048',
        "eevee.use_raytracing": True,
        "eevee.ray_tracing_method": 'SCREEN',
        "eevee.ray_tracing_options.resolution_scale": '2',
        "eevee.fast_gi_method": 'GLOBAL_ILLUMINATION',
        "eevee.volumetric_tile_size": '4',
        "eevee.volumetric_samples": 64,
        "eevee.use_volumetric_shadows": True,
        "eevee.use_taa_reprojection": True,
        "game_settings.samp_per_frame": 1,
        "upbge_performance.max_samples": 8,
    },
}


def _set_path(scene, path, value):
    *parents, attr = path.split(".")
    obj = scene
    for p in parents:
        obj = getattr(obj, p, None)
        if obj is None:
            return False
    if not hasattr(obj, attr):
        return False
    try:
        setattr(obj, attr, value)
        return True
    except (TypeError, ValueError, AttributeError):
        return False


def apply_tier(scene, tier):
    skipped = [path for path, value in TIERS[tier].items() if not _set_path(scene, path, value)]
    if skipped:
        print("Game Performance: settings not available in this build, skipped:", skipped)
    return skipped


_applying = False


def _tier_update(self, context):
    global _applying
    if _applying or self.quality == 'CUSTOM':
        return
    _applying = True
    try:
        apply_tier(context.scene, self.quality)
    finally:
        _applying = False


class UPBGE_PerformanceSettings(PropertyGroup):
    quality: EnumProperty(
        name="Quality",
        description="Game quality tier (like Unity Quality Settings)",
        items=(
            ('LOW', "Low", "Fastest: low shadows, no ray tracing, AO only"),
            ('MEDIUM', "Medium", "Balanced for most PCs"),
            ('HIGH', "High", "Screen space ray tracing, GI, volumetric shadows"),
            ('ULTRA', "Ultra", "Full resolution shadows and ray tracing"),
            ('CUSTOM', "Custom", "Keep the current EEVEE settings"),
        ),
        default='CUSTOM',
        update=_tier_update,
    )
    adaptive_samples: BoolProperty(
        name="Adaptive Samples",
        description="Render 1 EEVEE pass per frame and add more only while the frame stays "
                    "within the FPS budget. Prevents high samples from tanking the framerate",
        default=False,
    )
    target_fps: FloatProperty(
        name="Target FPS",
        description="Frame budget for Adaptive Samples. 0 = use the game Frame Rate (FPS) "
                    "when Use Frame Rate is on, else 60",
        default=0.0, min=0.0, soft_max=240.0,
    )
    # Culling + physics LOD (read by KX_PhysicsCulling). Defaults match the C++ ones.
    cull_hidden: BoolProperty(
        name="Cull Hidden",
        description="Hidden objects (setVisible False) stop simulating cloth, hair and jiggle "
                    "bones, and armatures whose meshes are all hidden stop evaluating their "
                    "pose (animation time keeps running)",
        default=True,
    )
    cull_offscreen: BoolProperty(
        name="Cull Off-screen Physics",
        description="Cloth, hair and jiggle bones outside the camera view stop simulating",
        default=True,
    )
    cull_offscreen_animation: BoolProperty(
        name="Cull Off-screen Animation",
        description="Armatures outside the camera view skip pose evaluation. Off-screen "
                    "characters can still cast visible shadows, and scripts reading bone "
                    "positions get the last visible pose",
        default=False,
    )
    physics_lod: BoolProperty(
        name="Physics LOD",
        description="Simulate cloth and hair at half rate at medium distance and quarter "
                    "rate far away (fixed internal step, same look at every rate)",
        default=True,
    )
    lod_near: FloatProperty(
        name="Full Rate Within", default=8.0, min=0.0, soft_max=100.0, subtype='DISTANCE',
        description="Closer than this to the camera: simulated every frame",
    )
    lod_far: FloatProperty(
        name="Quarter Rate Beyond", default=25.0, min=0.0, soft_max=200.0, subtype='DISTANCE',
        description="Farther than this: simulated every 4th frame (half rate in between)",
    )
    free_after: FloatProperty(
        name="Free Memory After", default=10.0, min=0.0, soft_max=120.0, subtype='TIME_ABSOLUTE',
        description="Release the cloth/hair solver memory of objects culled this long "
                    "(seconds). They restart from the animated pose when visible again",
    )
    max_samples: IntProperty(
        name="Max Samples",
        description="Maximum EEVEE passes per frame when there is headroom "
                    "(also limited by the viewport samples)",
        default=8, min=1, max=64,
    )


class UPBGE_OT_apply_quality(Operator):
    """Apply a game quality tier to the scene's EEVEE settings"""
    bl_idname = "upbge.apply_quality"
    bl_label = "Apply Quality"
    bl_options = {'REGISTER', 'UNDO'}

    tier: EnumProperty(items=[(k, k.title(), "") for k in TIERS])

    def execute(self, context):
        global _applying
        _applying = True
        try:
            context.scene.upbge_performance.quality = self.tier
        finally:
            _applying = False
        skipped = apply_tier(context.scene, self.tier)
        msg = "Quality: %s" % self.tier.title()
        if skipped:
            msg += " (%d setting(s) not available, see console)" % len(skipped)
        self.report({'INFO'}, msg)
        return {'FINISHED'}


class UPBGE_PT_game_performance(Panel):
    bl_label = "Game Performance (UPBGE)"
    bl_idname = "UPBGE_PT_game_performance"
    bl_space_type = 'PROPERTIES'
    bl_region_type = 'WINDOW'
    bl_context = "render"

    def draw(self, context):
        layout = self.layout
        scene = context.scene
        perf = scene.upbge_performance
        gs = getattr(scene, "game_settings", None)

        layout.label(text="Quality")
        row = layout.row(align=True)
        for tier in TIERS:
            row.operator("upbge.apply_quality", text=tier.title(),
                         depress=(perf.quality == tier)).tier = tier
        if perf.quality == 'CUSTOM':
            layout.label(text="Custom: current EEVEE settings are used", icon='INFO')

        if gs is not None:
            box = layout.column(align=True)
            box.box().label(text="Frame Rate")
            if hasattr(gs, "use_frame_rate"):
                box.prop(gs, "use_frame_rate", text="Limit Frame Rate (sleeps, low CPU)")
            if hasattr(gs, "fps"):
                sub = box.row(align=True)
                sub.active = getattr(gs, "use_frame_rate", True)
                sub.prop(gs, "fps", text="FPS")
            if hasattr(gs, "vsync"):
                box.prop(gs, "vsync")

        box = layout.column(align=True)
        box.box().label(text="Samples")
        box.prop(perf, "adaptive_samples")
        sub = box.column(align=True)
        sub.active = perf.adaptive_samples
        sub.prop(perf, "target_fps")
        sub.prop(perf, "max_samples")
        if not perf.adaptive_samples and gs is not None and hasattr(gs, "samp_per_frame"):
            box.prop(gs, "samp_per_frame", text="Fixed Samples per Frame")
            if gs.samp_per_frame > 1:
                box.label(text="Each sample redraws the whole scene every frame", icon='ERROR')

        box = layout.column(align=True)
        box.box().label(text="Culling & Physics LOD")
        box.prop(perf, "cull_hidden")
        box.prop(perf, "cull_offscreen")
        box.prop(perf, "cull_offscreen_animation")
        box.prop(perf, "physics_lod")
        sub = box.column(align=True)
        sub.active = perf.physics_lod
        sub.prop(perf, "lod_near")
        sub.prop(perf, "lod_far")
        box.prop(perf, "free_after")

        if gs is not None and hasattr(gs, "show_framerate_profile"):
            layout.prop(gs, "show_framerate_profile", text="Show Framerate and Profile")


classes = (
    UPBGE_PerformanceSettings,
    UPBGE_OT_apply_quality,
    UPBGE_PT_game_performance,
)


def register():
    for cls in classes:
        bpy.utils.register_class(cls)
    bpy.types.Scene.upbge_performance = PointerProperty(type=UPBGE_PerformanceSettings)


def unregister():
    del bpy.types.Scene.upbge_performance
    for cls in reversed(classes):
        bpy.utils.unregister_class(cls)


if __name__ == "__main__":
    register()
