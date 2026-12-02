# SPDX-License-Identifier: GPL-2.0-or-later
"""
UPBGE Game Cloth - real-time cloth for skinned clothing (shirts, jackets, skirts, capes).

Simulated by the game engine every frame (source/gameengine/Ketsji/KX_GameCloth.cpp).
Nothing is baked.

Workflow:
  1. Skin the clothing mesh to the armature as usual (Armature modifier).
  2. Physics tab > Game Cloth (UPBGE) > enable, then "Create Weight Group".
  3. Paint the "cloth_weight" group: black = sticks to the body, white = moves freely.
     (Shirt: black on shoulders/collar/chest, grey on the torso, white at hem/sleeve ends.)
  4. Pose Mode on the armature, select limb/spine bones > "Add Capsule Colliders".
  5. Press P.

Colliders (shared with jiggle bones), as game properties on any object:
  - jiggle_collider  (float): sphere, radius = value * max scale (0 = 1).
  - capsule_collider (float): capsule along local Z from -Z scale to +Z scale,
                              radius = value (0 = object X scale).
GPU skinning must be off for cloth meshes (the cloth needs the CPU skinned positions).
"""

import math

import bmesh
import bpy
from bpy.props import (
    BoolProperty,
    FloatProperty,
    FloatVectorProperty,
    IntProperty,
    PointerProperty,
    StringProperty,
)
from bpy.types import Menu, Operator, Panel, PropertyGroup
from mathutils import Matrix

from bl_operators.presets import AddPresetBase


# Defaults MUST match KX_GameClothSettings in KX_GameCloth.h
FLOAT_SETTINGS = (
    "stiffness", "bending", "damping", "air_drag", "gravity", "max_distance",
    "shape_retention", "thickness", "speed", "influence", "turbulence",
)
OTHER_SETTINGS = ("iterations", "wind")


class UPBGE_GameClothSettings(PropertyGroup):
    enabled: BoolProperty(
        name="Game Cloth",
        description="Simulate this mesh as cloth in real time in the game engine",
        default=False,
    )
    weight_group: StringProperty(
        name="Weight Group",
        description="Vertex group controlling the cloth: 0 (black) sticks to the body, "
                    "1 (white) is fully simulated. Unpainted vertices stick to the body",
        default="cloth_weight",
    )

    # Fabric
    stiffness: FloatProperty(
        name="Stiffness", default=0.9, min=0.0, max=1.0,
        description="Resistance to stretching. Lower = stretchy fabric",
    )
    bending: FloatProperty(
        name="Bending", default=0.3, min=0.0, max=1.0,
        description="Resistance to folding. Low = soft shirt, high = stiff jacket",
    )
    damping: FloatProperty(
        name="Damping", default=0.03, min=0.0, max=1.0,
        description="Velocity loss per step. Higher = calmer, less bouncy cloth",
    )
    air_drag: FloatProperty(
        name="Air Drag", default=1.0, min=0.0, soft_max=10.0,
        description="Air resistance. Higher = cloth trails behind motion and catches wind more",
    )
    gravity: FloatProperty(
        name="Gravity", default=1.0, soft_min=-1.0, soft_max=3.0,
        description="Gravity multiplier",
    )
    shape_retention: FloatProperty(
        name="Shape Retention", default=0.05, min=0.0, max=1.0,
        description="Pull back towards the skinned shape every step. Keeps shirts looking "
                    "like shirts instead of draping like a sheet",
    )

    # Limits / quality
    max_distance: FloatProperty(
        name="Max Distance", default=0.15, min=0.0, soft_max=1.0, subtype='DISTANCE',
        description="How far (in meters) a fully white vertex may move away from the body. "
                    "Scaled by the painted weight. This is what keeps game cloth stable",
    )
    thickness: FloatProperty(
        name="Thickness", default=0.01, min=0.0, soft_max=0.1, subtype='DISTANCE',
        description="Extra distance kept from colliders",
    )
    iterations: IntProperty(
        name="Iterations", default=6, min=1, max=32,
        description="Solver quality. More = stiffer, more accurate, slower",
    )
    speed: FloatProperty(
        name="Speed", default=1.0, min=0.0, soft_max=4.0,
        description="Simulation time scale",
    )
    influence: FloatProperty(
        name="Influence", default=1.0, min=0.0, max=1.0, subtype='FACTOR',
        description="Blend between the skinned mesh (0) and the simulation (1)",
    )

    # Wind
    wind: FloatVectorProperty(
        name="Wind", size=3, default=(0.0, 0.0, 0.0), subtype='VELOCITY',
        description="Wind velocity in world space (m/s)",
    )
    turbulence: FloatProperty(
        name="Turbulence", default=0.3, min=0.0, max=2.0,
        description="Gustiness of the wind",
    )


def _defaults():
    rna = UPBGE_GameClothSettings.bl_rna.properties
    vals = {name: rna[name].default for name in FLOAT_SETTINGS + ("iterations",)}
    vals["wind"] = tuple(rna["wind"].default_array)
    return vals


def _cloth_objects(context):
    obs = [o for o in context.selected_objects if o.type == 'MESH']
    if context.object and context.object.type == 'MESH' and context.object not in obs:
        obs.append(context.object)
    return obs


# ---------------------------------------------------------------------------
# Presets
# ---------------------------------------------------------------------------

class _PresetTarget:
    """Reads from the active object, writes to all selected mesh objects."""

    def __getattr__(self, name):
        return getattr(bpy.context.object.upbge_cloth, name)

    def __setattr__(self, name, value):
        for ob in _cloth_objects(bpy.context):
            setattr(ob.upbge_cloth, name, value)


def preset_target():
    return _PresetTarget()


class UPBGE_MT_cloth_presets(Menu):
    bl_label = "Presets"
    preset_subdir = "upbge_cloth"
    preset_operator = "script.execute_preset"
    draw = Menu.draw_preset


class UPBGE_OT_cloth_preset_add(AddPresetBase, Operator):
    """Add or remove a Game Cloth preset"""
    bl_idname = "upbge.cloth_preset_add"
    bl_label = "Add Game Cloth Preset"
    preset_menu = "UPBGE_MT_cloth_presets"
    preset_defines = ["cloth = __import__('bge_game_cloth').preset_target()"]
    preset_values = ["cloth." + name for name in FLOAT_SETTINGS + OTHER_SETTINGS]
    preset_subdir = "upbge_cloth"

    @classmethod
    def poll(cls, context):
        return context.object is not None and context.object.type == 'MESH'


# ---------------------------------------------------------------------------
# Operators
# ---------------------------------------------------------------------------

class _MeshOp:
    bl_options = {'REGISTER', 'UNDO'}

    @classmethod
    def poll(cls, context):
        return context.object is not None and context.object.type == 'MESH'


class UPBGE_OT_cloth_add(_MeshOp, Operator):
    """Enable Game Cloth on the selected meshes (copies the active object's settings)"""
    bl_idname = "upbge.cloth_add"
    bl_label = "Add Game Cloth"

    def execute(self, context):
        src = context.object.upbge_cloth
        values = {n: getattr(src, n) for n in FLOAT_SETTINGS + OTHER_SETTINGS + ("weight_group",)}
        for ob in _cloth_objects(context):
            ob.upbge_cloth.enabled = True
            for n, v in values.items():
                setattr(ob.upbge_cloth, n, v)
            if ob.upbge_cloth.weight_group not in ob.vertex_groups:
                self.report({'WARNING'}, "%s: create and paint the '%s' vertex group"
                            % (ob.name, ob.upbge_cloth.weight_group))
        return {'FINISHED'}


class UPBGE_OT_cloth_remove(_MeshOp, Operator):
    """Disable Game Cloth on the selected meshes"""
    bl_idname = "upbge.cloth_remove"
    bl_label = "Remove Game Cloth"

    def execute(self, context):
        for ob in _cloth_objects(context):
            ob.upbge_cloth.enabled = False
        return {'FINISHED'}


class UPBGE_OT_cloth_reset(_MeshOp, Operator):
    """Reset Game Cloth parameters of the selected meshes to their defaults"""
    bl_idname = "upbge.cloth_reset"
    bl_label = "Reset Parameters"

    def execute(self, context):
        d = _defaults()
        for ob in _cloth_objects(context):
            for n, v in d.items():
                setattr(ob.upbge_cloth, n, v)
        return {'FINISHED'}


class UPBGE_OT_cloth_weight_group(_MeshOp, Operator):
    """Create the cloth weight vertex group if needed and start Weight Painting it.
    Black = sticks to the body, white = moves freely"""
    bl_idname = "upbge.cloth_weight_group"
    bl_label = "Paint Cloth Weights"

    def execute(self, context):
        ob = context.object
        name = ob.upbge_cloth.weight_group or "cloth_weight"
        ob.upbge_cloth.weight_group = name
        vg = ob.vertex_groups.get(name)
        if vg is None:
            vg = ob.vertex_groups.new(name=name)
            # Start fully black (stuck to the body) so nothing moves until painted.
            vg.add(range(len(ob.data.vertices)), 0.0, 'REPLACE')
        ob.vertex_groups.active_index = vg.index
        if context.mode != 'PAINT_WEIGHT':
            bpy.ops.object.mode_set(mode='WEIGHT_PAINT')
        return {'FINISHED'}


def _make_capsule_mesh(name):
    me = bpy.data.meshes.new(name)
    bm = bmesh.new()
    # Unit cylinder: radius 1, depth 2 -> object scale maps directly to capsule size.
    bmesh.ops.create_cone(bm, cap_ends=True, cap_tris=False, segments=12,
                          radius1=1.0, radius2=1.0, depth=2.0)
    bm.to_mesh(me)
    bm.free()
    return me


def _add_float_game_property(context, ob, name, value):
    try:
        with context.temp_override(object=ob, active_object=ob):
            bpy.ops.object.game_property_new(type='FLOAT', name=name)
        ob.game.properties[name].value = value
        return True
    except Exception as ex:  # keep the collider even if the property could not be added
        print("Game Cloth: could not add game property", name, "to", ob.name, ex)
        return False


class UPBGE_OT_add_capsule_colliders(Operator):
    """Add a capsule collider on each selected bone (used by Game Cloth and Bone Dynamics)"""
    bl_idname = "upbge.add_capsule_colliders"
    bl_label = "Add Capsule Colliders"
    bl_options = {'REGISTER', 'UNDO'}

    radius_factor: FloatProperty(
        name="Radius", default=0.25, min=0.01, max=2.0,
        description="Capsule radius relative to the bone length",
    )

    @classmethod
    def poll(cls, context):
        return context.mode == 'POSE' and bool(context.selected_pose_bones)

    def execute(self, context):
        arm = context.object
        coll = arm.users_collection[0] if arm.users_collection else context.scene.collection
        rot = Matrix.Rotation(math.radians(-90.0), 4, 'X')  # object Z along bone Y
        failed = 0
        for pb in context.selected_pose_bones:
            length = pb.length
            if length <= 1e-6:
                continue
            radius = length * self.radius_factor
            name = "COL_" + pb.name
            ob = bpy.data.objects.new(name, _make_capsule_mesh(name))
            coll.objects.link(ob)
            ob.display_type = 'WIRE'
            ob.hide_render = True  # "Invisible" in game
            ob.parent = arm
            ob.parent_type = 'BONE'
            ob.parent_bone = pb.name
            ob.matrix_world = (
                arm.matrix_world @ pb.matrix @ Matrix.Translation((0.0, length * 0.5, 0.0)) @ rot
                @ Matrix.Diagonal((radius, radius, length * 0.5, 1.0))
            )
            if not _add_float_game_property(context, ob, "capsule_collider", 0.0):
                failed += 1
        if failed:
            self.report({'WARNING'}, "Add a float game property 'capsule_collider' to %d "
                        "collider(s) manually" % failed)
        return {'FINISHED'}


# ---------------------------------------------------------------------------
# UI
# ---------------------------------------------------------------------------

def draw_game_cloth(layout, context):
    ob = context.object
    if ob is None or ob.type != 'MESH':
        if context.mode == 'POSE':
            layout.operator("upbge.add_capsule_colliders", icon='MESH_CYLINDER')
        else:
            layout.label(text="Select a clothing mesh", icon='INFO')
        return
    s = ob.upbge_cloth

    row = layout.row(align=True)
    row.menu("UPBGE_MT_cloth_presets", text=UPBGE_MT_cloth_presets.bl_label)
    row.operator("upbge.cloth_preset_add", text="", icon='ADD')
    row.operator("upbge.cloth_preset_add", text="", icon='REMOVE').remove_active = True

    col = layout.column(align=True)
    col.operator("upbge.cloth_add")
    col.operator("upbge.cloth_remove")
    col.operator("upbge.cloth_reset")
    col.operator("upbge.cloth_weight_group", icon='BRUSH_DATA')

    col = layout.column()
    col.active = s.enabled
    col.prop_search(s, "weight_group", ob, "vertex_groups", text="Weights")
    if s.enabled and s.weight_group not in ob.vertex_groups:
        col.label(text="Weight group missing: nothing will move", icon='ERROR')

    box = layout.column(align=True)
    box.active = s.enabled
    box.box().label(text="Fabric")
    for name in ("stiffness", "bending", "damping", "air_drag", "gravity", "shape_retention"):
        box.prop(s, name)

    box = layout.column(align=True)
    box.active = s.enabled
    box.box().label(text="Limits")
    for name in ("max_distance", "thickness", "iterations", "speed", "influence"):
        box.prop(s, name)

    box = layout.column(align=True)
    box.active = s.enabled
    box.box().label(text="Wind")
    box.prop(s, "wind", text="")
    box.prop(s, "turbulence")

    layout.label(text="Colliders: Pose Mode > select bones > Add Capsule Colliders",
                 icon='MESH_CYLINDER')


class UPBGE_PT_game_cloth_view3d(Panel):
    bl_label = "Game Cloth"
    bl_idname = "UPBGE_PT_game_cloth_view3d"
    bl_space_type = 'VIEW_3D'
    bl_region_type = 'UI'
    bl_category = "Game Cloth"

    def draw(self, context):
        draw_game_cloth(self.layout, context)


class UPBGE_PT_game_cloth_physics(Panel):
    bl_label = "Game Cloth (UPBGE)"
    bl_idname = "UPBGE_PT_game_cloth_physics"
    bl_space_type = 'PROPERTIES'
    bl_region_type = 'WINDOW'
    bl_context = "physics"

    @classmethod
    def poll(cls, context):
        return context.object is not None and context.object.type == 'MESH'

    def draw_header(self, context):
        self.layout.prop(context.object.upbge_cloth, "enabled", text="")

    def draw(self, context):
        draw_game_cloth(self.layout, context)


classes = (
    UPBGE_GameClothSettings,
    UPBGE_MT_cloth_presets,
    UPBGE_OT_cloth_preset_add,
    UPBGE_OT_cloth_add,
    UPBGE_OT_cloth_remove,
    UPBGE_OT_cloth_reset,
    UPBGE_OT_cloth_weight_group,
    UPBGE_OT_add_capsule_colliders,
    UPBGE_PT_game_cloth_view3d,
    UPBGE_PT_game_cloth_physics,
)


def register():
    for cls in classes:
        bpy.utils.register_class(cls)
    bpy.types.Object.upbge_cloth = PointerProperty(type=UPBGE_GameClothSettings)


def unregister():
    del bpy.types.Object.upbge_cloth
    for cls in reversed(classes):
        bpy.utils.unregister_class(cls)


if __name__ == "__main__":
    register()
