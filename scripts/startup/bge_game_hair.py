# SPDX-License-Identifier: GPL-2.0-or-later
"""
UPBGE Game Hair - real-time strand hair physics for Blender hair (Curves objects).

Simulated by the game engine every frame (source/gameengine/Ketsji/KX_GameHair.cpp).
Nothing is baked.

Workflow:
  1. Make hair the modern way: select the head mesh > Add > Curves > Empty Hair (or
     convert old particle hair with "Convert Particle Hair" below), groom it.
     Keep the "Surface Deform" modifier so the roots follow the animated/skinned head.
  2. Select the hair object > Physics tab > Game Hair (UPBGE) > enable, pick a preset.
  3. Add colliders (head sphere, neck/shoulder capsules): Pose Mode > select bones >
     "Add Capsule Colliders", or any object with a `jiggle_collider` / `capsule_collider`
     game property.
  4. Press P.

Performance: every evaluated strand is simulated, including children created by
"Interpolate Hair Curves" (multithreaded, CPU). Keep the total strand count game friendly
(roughly 5k-20k strands with 8-16 points each) and use thicker strands / textures for volume.
"""

import bpy
from bpy.props import BoolProperty, FloatProperty, FloatVectorProperty, PointerProperty
from bpy.types import Menu, Operator, Panel, PropertyGroup

from bl_operators.presets import AddPresetBase


# Defaults MUST match KX_GameHairSettings in KX_GameHair.h
FLOAT_SETTINGS = (
    "stiffness", "tip_softness", "damping", "air_drag", "gravity", "follow_damping",
    "thickness", "speed", "influence", "turbulence",
)


class UPBGE_GameHairSettings(PropertyGroup):
    enabled: BoolProperty(
        name="Game Hair",
        description="Simulate this hair in real time in the game engine",
        default=False,
    )
    stiffness: FloatProperty(
        name="Stiffness", default=0.3, min=0.0, max=1.0,
        description="How strongly the strands keep their groomed shape. 0 = hangs freely, "
                    "1 = holds the style",
    )
    tip_softness: FloatProperty(
        name="Tip Softness", default=0.8, min=0.0, max=1.0,
        description="How much the stiffness fades from root to tip. Higher = floppier tips",
    )
    damping: FloatProperty(
        name="Damping", default=0.05, min=0.0, max=1.0,
        description="Velocity loss per step. Higher = calmer hair",
    )
    air_drag: FloatProperty(
        name="Air Drag", default=1.0, min=0.0, soft_max=10.0,
        description="Air resistance. Higher = hair trails behind motion and catches wind",
    )
    gravity: FloatProperty(
        name="Gravity", default=1.0, soft_min=-1.0, soft_max=3.0,
        description="Gravity multiplier",
    )
    follow_damping: FloatProperty(
        name="Follow Damping", default=0.9, min=0.0, max=1.0,
        description="Removes the artificial energy of the length constraint. "
                    "Lower = more lively but can jitter",
    )
    thickness: FloatProperty(
        name="Thickness", default=0.005, min=0.0, soft_max=0.05, subtype='DISTANCE',
        description="Collision radius of the strands",
    )
    speed: FloatProperty(
        name="Speed", default=1.0, min=0.0, soft_max=4.0,
        description="Simulation time scale",
    )
    influence: FloatProperty(
        name="Influence", default=1.0, min=0.0, max=1.0, subtype='FACTOR',
        description="Blend between the groomed hair (0) and the simulation (1)",
    )
    wind: FloatVectorProperty(
        name="Wind", size=3, default=(0.0, 0.0, 0.0), subtype='VELOCITY',
        description="Wind velocity in world space (m/s)",
    )
    turbulence: FloatProperty(
        name="Turbulence", default=0.3, min=0.0, max=2.0,
        description="Gustiness of the wind, varies per strand",
    )


def _hair_objects(context):
    obs = [o for o in context.selected_objects if o.type == 'CURVES']
    if context.object and context.object.type == 'CURVES' and context.object not in obs:
        obs.append(context.object)
    return obs


def _defaults():
    rna = UPBGE_GameHairSettings.bl_rna.properties
    vals = {n: rna[n].default for n in FLOAT_SETTINGS}
    vals["wind"] = tuple(rna["wind"].default_array)
    return vals


# ---------------------------------------------------------------------------
# Presets
# ---------------------------------------------------------------------------

class _PresetTarget:
    def __getattr__(self, name):
        return getattr(bpy.context.object.upbge_hair, name)

    def __setattr__(self, name, value):
        for ob in _hair_objects(bpy.context):
            setattr(ob.upbge_hair, name, value)


def preset_target():
    return _PresetTarget()


class UPBGE_MT_hair_presets(Menu):
    bl_label = "Presets"
    preset_subdir = "upbge_hair"
    preset_operator = "script.execute_preset"
    draw = Menu.draw_preset


class UPBGE_OT_hair_preset_add(AddPresetBase, Operator):
    """Add or remove a Game Hair preset"""
    bl_idname = "upbge.hair_preset_add"
    bl_label = "Add Game Hair Preset"
    preset_menu = "UPBGE_MT_hair_presets"
    preset_defines = ["hair = __import__('bge_game_hair').preset_target()"]
    preset_values = ["hair." + n for n in FLOAT_SETTINGS + ("wind",)]
    preset_subdir = "upbge_hair"

    @classmethod
    def poll(cls, context):
        return context.object is not None and context.object.type == 'CURVES'


# ---------------------------------------------------------------------------
# Operators
# ---------------------------------------------------------------------------

class _HairOp:
    bl_options = {'REGISTER', 'UNDO'}

    @classmethod
    def poll(cls, context):
        return context.object is not None and context.object.type == 'CURVES'


class UPBGE_OT_hair_add(_HairOp, Operator):
    """Enable Game Hair on the selected hair objects (copies the active object's settings)"""
    bl_idname = "upbge.hair_add"
    bl_label = "Add Game Hair"

    def execute(self, context):
        src = context.object.upbge_hair
        values = {n: getattr(src, n) for n in FLOAT_SETTINGS + ("wind",)}
        for ob in _hair_objects(context):
            ob.upbge_hair.enabled = True
            for n, v in values.items():
                setattr(ob.upbge_hair, n, v)
        return {'FINISHED'}


class UPBGE_OT_hair_remove(_HairOp, Operator):
    """Disable Game Hair on the selected hair objects"""
    bl_idname = "upbge.hair_remove"
    bl_label = "Remove Game Hair"

    def execute(self, context):
        for ob in _hair_objects(context):
            ob.upbge_hair.enabled = False
        return {'FINISHED'}


class UPBGE_OT_hair_reset(_HairOp, Operator):
    """Reset Game Hair parameters of the selected hair objects to their defaults"""
    bl_idname = "upbge.hair_reset"
    bl_label = "Reset Parameters"

    def execute(self, context):
        d = _defaults()
        for ob in _hair_objects(context):
            for n, v in d.items():
                setattr(ob.upbge_hair, n, v)
        return {'FINISHED'}


# ---------------------------------------------------------------------------
# UI
# ---------------------------------------------------------------------------

def draw_game_hair(layout, context):
    ob = context.object

    # Old particle hair on a mesh: offer the conversion to modern hair.
    if ob is not None and ob.type == 'MESH':
        has_hair_psys = any(ps.settings.type == 'HAIR' for ps in ob.particle_systems)
        if has_hair_psys:
            layout.label(text="Particle hair must be converted to Curves", icon='INFO')
            layout.operator("curves.convert_from_particle_system", text="Convert Particle Hair",
                            icon='CURVES')
        else:
            layout.label(text="Select a hair (Curves) object", icon='INFO')
        return
    if ob is None or ob.type != 'CURVES':
        if context.mode == 'POSE' and hasattr(bpy.types, "UPBGE_OT_add_capsule_colliders"):
            layout.operator("upbge.add_capsule_colliders", icon='MESH_CYLINDER')
        else:
            layout.label(text="Select a hair (Curves) object", icon='INFO')
        return

    s = ob.upbge_hair

    row = layout.row(align=True)
    row.menu("UPBGE_MT_hair_presets", text=UPBGE_MT_hair_presets.bl_label)
    row.operator("upbge.hair_preset_add", text="", icon='ADD')
    row.operator("upbge.hair_preset_add", text="", icon='REMOVE').remove_active = True

    col = layout.column(align=True)
    col.operator("upbge.hair_add")
    col.operator("upbge.hair_remove")
    col.operator("upbge.hair_reset")

    if s.enabled and not any(m.type == 'NODES' for m in ob.modifiers):
        layout.label(text="No Surface Deform modifier: roots won't follow the head",
                     icon='ERROR')

    box = layout.column(align=True)
    box.active = s.enabled
    box.box().label(text="Strands")
    for name in ("stiffness", "tip_softness", "damping", "air_drag", "gravity",
                 "follow_damping"):
        box.prop(s, name)

    box = layout.column(align=True)
    box.active = s.enabled
    box.box().label(text="Simulation")
    for name in ("thickness", "speed", "influence"):
        box.prop(s, name)

    box = layout.column(align=True)
    box.active = s.enabled
    box.box().label(text="Wind")
    box.prop(s, "wind", text="")
    box.prop(s, "turbulence")


class UPBGE_PT_game_hair_view3d(Panel):
    bl_label = "Game Hair"
    bl_idname = "UPBGE_PT_game_hair_view3d"
    bl_space_type = 'VIEW_3D'
    bl_region_type = 'UI'
    bl_category = "Game Hair"

    def draw(self, context):
        draw_game_hair(self.layout, context)


class UPBGE_PT_game_hair_physics(Panel):
    bl_label = "Game Hair (UPBGE)"
    bl_idname = "UPBGE_PT_game_hair_physics"
    bl_space_type = 'PROPERTIES'
    bl_region_type = 'WINDOW'
    bl_context = "physics"

    @classmethod
    def poll(cls, context):
        ob = context.object
        if ob is None:
            return False
        if ob.type == 'CURVES':
            return True
        return ob.type == 'MESH' and any(ps.settings.type == 'HAIR' for ps in ob.particle_systems)

    def draw_header(self, context):
        if context.object.type == 'CURVES':
            self.layout.prop(context.object.upbge_hair, "enabled", text="")

    def draw(self, context):
        draw_game_hair(self.layout, context)


classes = (
    UPBGE_GameHairSettings,
    UPBGE_MT_hair_presets,
    UPBGE_OT_hair_preset_add,
    UPBGE_OT_hair_add,
    UPBGE_OT_hair_remove,
    UPBGE_OT_hair_reset,
    UPBGE_PT_game_hair_view3d,
    UPBGE_PT_game_hair_physics,
)


def register():
    for cls in classes:
        bpy.utils.register_class(cls)
    bpy.types.Object.upbge_hair = PointerProperty(type=UPBGE_GameHairSettings)


def unregister():
    del bpy.types.Object.upbge_hair
    for cls in reversed(classes):
        bpy.utils.unregister_class(cls)


if __name__ == "__main__":
    register()
