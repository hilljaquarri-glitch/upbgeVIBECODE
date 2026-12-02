# SPDX-License-Identifier: GPL-2.0-or-later
"""
UPBGE Bone Dynamics (jiggle bones) - editor side.

Settings are stored per pose bone in ``PoseBone.upbge_jiggle``. The game engine
(source/gameengine/Converter/BL_JiggleBones.cpp) reads them and simulates the bones
in REAL TIME every frame while the game runs. Nothing needs to be baked for the game.

"Bake Animation" is optional: it runs the same solver in the editor and writes plain
keyframes, for rendering in Blender / exporting to other software.

Runtime tweaking from a game script:
    arm = scene.objects["Armature"]
    arm.blenderObject.pose.bones["hair.001"].upbge_jiggle.stiffness = 0.4
    arm.resetJiggle()        # snap back after teleporting
Collision: any game object with a game property ``jiggle_collider`` is a sphere
collider; the value is the radius in object units (0 = 1), scaled by the object.
"""

import math

import bpy
from bpy.props import BoolProperty, FloatProperty, PointerProperty, IntProperty
from bpy.types import Menu, Operator, Panel, PropertyGroup
from mathutils import Matrix, Vector

from bl_operators.presets import AddPresetBase


# ---------------------------------------------------------------------------
# Settings (defaults MUST match BL_JiggleSettings in BL_JiggleBones.h)
# ---------------------------------------------------------------------------

FLOAT_SETTINGS = (
    "mass", "friction", "damping", "strength", "stiffness",
    "speed", "bending", "elasticity", "influence", "gravity",
)
BOOL_SETTINGS = ("allow_stretch", "chain_mode", "dynamic_parent", "debug")


class UPBGE_JiggleSettings(PropertyGroup):
    enabled: BoolProperty(
        name="Bone Dynamics",
        description="Simulate this bone in real time in the game engine",
        default=False,
    )

    # Toggles
    allow_stretch: BoolProperty(
        name="Allow Stretching",
        description="allow the bones to stretch.",
        default=False,
    )
    chain_mode: BoolProperty(
        name="Chain mode",
        description="Bones follow the swing of their dynamic parent like a rope. "
                    "Off: each bone springs towards its own animated direction",
        default=True,
    )
    dynamic_parent: BoolProperty(
        name="Dynamic Parent",
        description="React to the motion of the parent/object (inertia, lag when the "
                    "character moves). Off: only gravity and animation drive the bones",
        default=True,
    )
    debug: BoolProperty(
        name="Debug",
        description="Draw target (red) and simulated (green) bone directions in game",
        default=False,
    )

    # Displacement
    mass: FloatProperty(
        name="Mass", default=0.3, min=0.001, soft_max=5.0,
        description="Inertia of the bone tip. Heavier bones react slower and swing longer",
    )
    friction: FloatProperty(
        name="Friction", default=12.0, min=0.0, soft_max=50.0,
        description="Air drag. Higher values make the bones trail behind motion",
    )
    damping: FloatProperty(
        name="Damping", default=10.0, min=0.0, soft_max=50.0,
        description="Damps oscillation around the animated pose",
    )
    strength: FloatProperty(
        name="Strength", default=0.7, min=0.0, max=1.0,
        description="How strongly bones return to the animated pose (0 = fully floppy)",
    )
    stiffness: FloatProperty(
        name="Stiffness", default=0.9, min=0.0, max=1.0,
        description="Stiffness of the spring at the root of the chain",
    )
    speed: FloatProperty(
        name="Speed", default=1.0, min=0.0, soft_max=4.0,
        description="Simulation time scale",
    )
    bending: FloatProperty(
        name="Bending", default=0.5, min=0.0, max=1.0,
        description="How much stiffness fades towards the tip of the chain (tips bend more)",
    )
    elasticity: FloatProperty(
        name="Elasticity", default=0.01, min=0.0, max=1.0,
        description="Maximum stretch/squash ratio when Allow Stretching is enabled",
    )
    influence: FloatProperty(
        name="Influence", default=1.0, min=0.0, max=1.0, subtype='FACTOR',
        description="Blend between the animated pose (0) and the simulation (1)",
    )
    gravity: FloatProperty(
        name="Gravity", default=1.0, soft_min=-2.0, soft_max=5.0,
        description="Gravity multiplier",
    )


def _settings_defaults():
    rna = UPBGE_JiggleSettings.bl_rna.properties
    return {name: rna[name].default for name in FLOAT_SETTINGS + BOOL_SETTINGS}


def _write_all(settings, values):
    # Assign every value explicitly so they are stored in the .blend and seen by the engine.
    for name, value in values.items():
        setattr(settings, name, value)


def _read_all(settings):
    return {name: getattr(settings, name) for name in FLOAT_SETTINGS + BOOL_SETTINGS}


def _target_bones(context):
    bones = list(context.selected_pose_bones or [])
    active = context.active_pose_bone
    if active and active not in bones:
        bones.append(active)
    return bones


# ---------------------------------------------------------------------------
# Presets
# ---------------------------------------------------------------------------

class _PresetTarget:
    """Reads from the active pose bone, writes to all selected pose bones.

    Used by preset files: ``jiggle.mass = 0.3``.
    """

    def __getattr__(self, name):
        bone = bpy.context.active_pose_bone
        return getattr(bone.upbge_jiggle, name)

    def __setattr__(self, name, value):
        for bone in _target_bones(bpy.context):
            setattr(bone.upbge_jiggle, name, value)


def preset_target():
    return _PresetTarget()


class UPBGE_MT_jiggle_presets(Menu):
    bl_label = "Presets"
    preset_subdir = "upbge_jiggle"
    preset_operator = "script.execute_preset"
    draw = Menu.draw_preset


class UPBGE_OT_jiggle_preset_add(AddPresetBase, Operator):
    """Add or remove a Bone Dynamics preset"""
    bl_idname = "upbge.jiggle_preset_add"
    bl_label = "Add Bone Dynamics Preset"
    preset_menu = "UPBGE_MT_jiggle_presets"

    preset_defines = [
        "jiggle = __import__('bge_jiggle_bones').preset_target()",
    ]
    preset_values = ["jiggle." + name for name in FLOAT_SETTINGS + BOOL_SETTINGS]
    preset_subdir = "upbge_jiggle"

    @classmethod
    def poll(cls, context):
        return context.active_pose_bone is not None


# ---------------------------------------------------------------------------
# Operators
# ---------------------------------------------------------------------------

class _PoseBoneOp:
    bl_options = {'REGISTER', 'UNDO'}

    @classmethod
    def poll(cls, context):
        return context.mode == 'POSE' and context.active_pose_bone is not None


class UPBGE_OT_jiggle_add(_PoseBoneOp, Operator):
    """Enable Bone Dynamics on the selected bones (copies the active bone settings)"""
    bl_idname = "upbge.jiggle_add"
    bl_label = "Add Bone Dynamics"

    def execute(self, context):
        active = context.active_pose_bone
        values = _read_all(active.upbge_jiggle)
        bones = _target_bones(context)
        for bone in bones:
            bone.upbge_jiggle.enabled = True
            _write_all(bone.upbge_jiggle, values)
        self.report({'INFO'}, "Bone Dynamics added to %d bone(s)" % len(bones))
        return {'FINISHED'}


class UPBGE_OT_jiggle_remove(_PoseBoneOp, Operator):
    """Disable Bone Dynamics on the selected bones"""
    bl_idname = "upbge.jiggle_remove"
    bl_label = "Remove Bone Dynamics"

    def execute(self, context):
        for bone in _target_bones(context):
            bone.upbge_jiggle.enabled = False
        return {'FINISHED'}


class UPBGE_OT_jiggle_reset(_PoseBoneOp, Operator):
    """Reset the Bone Dynamics parameters of the selected bones to their defaults"""
    bl_idname = "upbge.jiggle_reset"
    bl_label = "Reset Parameters"

    def execute(self, context):
        defaults = _settings_defaults()
        for bone in _target_bones(context):
            _write_all(bone.upbge_jiggle, defaults)
        return {'FINISHED'}


# --- Editor-side solver (mirror of BL_JiggleBones.cpp, used only for baking) ---

def _rotation_between(a, b):
    return a.rotation_difference(b).to_matrix()


def _slerp_dir(a, b, t):
    q = a.rotation_difference(b)
    axis, angle = q.to_axis_angle()
    from mathutils import Quaternion
    return Quaternion(axis, angle * t) @ a


class _BakeState:
    __slots__ = ("pos", "vel", "prev_goal", "init", "parent", "depth_factor", "base")


def _bake_solver_setup(ob, pbones):
    names = {pb.name for pb in pbones}
    states = {}
    depth = {}
    for pb in pbones:
        d = 0
        p = pb.parent
        while p:
            if p.name in names:
                d += 1
            p = p.parent
        depth[pb.name] = d
    max_depth = max(list(depth.values()) + [1])
    order = sorted(pbones, key=lambda pb: depth[pb.name])
    for pb in order:
        st = _BakeState()
        st.pos = Vector()
        st.vel = Vector()
        st.prev_goal = Vector()
        st.init = False
        st.parent = None
        p = pb.parent
        while p:
            if p.name in names:
                st.parent = p.name
                break
            p = p.parent
        st.depth_factor = depth[pb.name] / max_depth
        st.base = pb.matrix_basis.copy()
        states[pb.name] = st
    return order, states


def _bake_solver_step(ob, order, states, dt):
    W = ob.matrix_world
    W3 = W.to_3x3().normalized()
    W3t = W3.transposed()
    corr = {}  # name -> (rot Matrix3, t Vector) rigid correction in armature space

    for pb in order:
        st = states[pb.name]
        s = pb.upbge_jiggle
        crot, ct = corr.get(st.parent, (Matrix.Identity(3), Vector()))

        anim_head = pb.head.copy()
        anim_tail = pb.tail.copy()
        headA = crot @ anim_head + ct
        cur_tailA = crot @ anim_tail + ct
        goal_tailA = cur_tailA if s.chain_mode else headA + (anim_tail - anim_head)

        ws = s.dynamic_parent
        head = W @ headA if ws else headA
        goal = W @ goal_tailA if ws else goal_tailA
        cur_tail = W @ cur_tailA if ws else cur_tailA
        rest_len = (goal - head).length
        if rest_len < 1e-6 or s.influence <= 0.0 or not s.enabled:
            corr[pb.name] = (crot, ct)
            continue

        if not st.init:
            st.pos = goal.copy()
            st.vel = Vector()
            st.prev_goal = goal.copy()
            st.init = True

        stiff = min(max(s.stiffness * (1.0 - s.bending * st.depth_factor), 0.0), 1.0)
        k = max(0.0, s.strength) * stiff * 200.0
        c = max(0.0, s.damping)
        f = max(0.0, s.friction) * 0.1
        m = max(0.001, s.mass)
        g = Vector((0.0, 0.0, -9.81 * s.gravity))
        if not ws:
            sc = W.to_scale()
            g = W3t @ g
            g = Vector((g.x / sc.x, g.y / sc.y, g.z / sc.z))

        p, v = st.pos, st.vel
        sim_time = dt * max(0.0, s.speed)
        if sim_time > 0.0:
            omega = math.sqrt((k + c) / m) + 1e-3
            h_max = min(1.0 / 120.0, 0.3 / omega)
            sub = min(max(int(math.ceil(sim_time / h_max)), 1), 64)
            h = sim_time / sub
            goal_vel = (goal - st.prev_goal) / sim_time
            for i in range(sub):
                t = (i + 1) / sub
                g_t = st.prev_goal.lerp(goal, t)
                acc = ((g_t - p) * k - (v - goal_vel) * c - v * f) / m + g
                v = v + acc * h
                p = p + v * h
                d = p - head
                L = d.length
                if L > 1e-7:
                    n = d / L
                    want = rest_len
                    if s.allow_stretch:
                        e = min(max(s.elasticity, 0.0), 1.0)
                        want = min(max(L, rest_len * (1 - e)), rest_len * (1 + e))
                    p = head + n * want
                    if not s.allow_stretch or want != L:
                        v = v - n * v.dot(n)
        st.pos, st.vel, st.prev_goal = p, v, goal.copy()

        goal_dir = (goal - head).normalized()
        sim_dir = (p - head).normalized()
        final_dir = _slerp_dir(goal_dir, sim_dir, min(max(s.influence, 0.0), 1.0))
        cur_dir = (cur_tail - head).normalized()
        R = _rotation_between(cur_dir, final_dir)
        R_arm = (W3t @ R @ W3) if ws else R

        Mc = crot @ pb.matrix.to_3x3().normalized()
        D = Mc.transposed() @ R_arm @ Mc

        loc, rot, scale = pb.matrix_basis.decompose()
        new_rot = rot.to_matrix() @ D
        if s.allow_stretch:
            scale = scale.copy()
            scale.y *= (p - head).length / rest_len
        pb.matrix_basis = Matrix.LocRotScale(loc, new_rot, scale)

        corr[pb.name] = (R_arm @ crot, R_arm @ (ct - headA) + headA)


def _rot_paths(pb):
    if pb.rotation_mode == 'QUATERNION':
        return "rotation_quaternion"
    if pb.rotation_mode == 'AXIS_ANGLE':
        return "rotation_axis_angle"
    return "rotation_euler"


class UPBGE_OT_jiggle_bake(Operator):
    """Optional: bake the Bone Dynamics of this armature to keyframes over the scene frame
    range (the game does NOT need this, it simulates in real time)"""
    bl_idname = "upbge.jiggle_bake"
    bl_label = "Bake Animation"
    bl_options = {'REGISTER', 'UNDO'}

    frame_start: IntProperty(name="Start")
    frame_end: IntProperty(name="End")

    @classmethod
    def poll(cls, context):
        ob = context.object
        return ob is not None and ob.type == 'ARMATURE' and ob.pose is not None and any(
            pb.upbge_jiggle.enabled for pb in ob.pose.bones)

    def invoke(self, context, event):
        self.frame_start = context.scene.frame_start
        self.frame_end = context.scene.frame_end
        return context.window_manager.invoke_props_dialog(self)

    def execute(self, context):
        scene = context.scene
        ob = context.object
        pbones = [pb for pb in ob.pose.bones if pb.upbge_jiggle.enabled]
        order, states = _bake_solver_setup(ob, pbones)

        # Bones already animated by the current action keep their own curves as base.
        src_action = ob.animation_data.action if ob.animation_data else None
        animated = set()
        if src_action:
            for fc in getattr(src_action, "fcurves", []) or []:
                if fc.data_path.startswith('pose.bones["'):
                    animated.add(fc.data_path.split('"')[1])

        fps = scene.render.fps / scene.render.fps_base
        dt = 1.0 / fps
        frame_orig = scene.frame_current
        results = []  # (frame, {name: matrix_basis})

        for frame in range(self.frame_start, self.frame_end + 1):
            for pb in pbones:
                if pb.name not in animated:
                    pb.matrix_basis = states[pb.name].base
            scene.frame_set(frame)
            context.view_layer.update()
            _bake_solver_step(ob, order, states, dt)
            results.append((frame, {pb.name: pb.matrix_basis.copy() for pb in pbones}))

        # Write into a new action so the original animation stays untouched.
        if ob.animation_data is None:
            ob.animation_data_create()
        new_action = src_action.copy() if src_action else bpy.data.actions.new(ob.name + "_Action")
        new_action.name = ob.name + "_jiggle_bake"
        ob.animation_data.action = new_action

        for frame, mats in results:
            for pb in pbones:
                pb.matrix_basis = mats[pb.name]
                pb.keyframe_insert(_rot_paths(pb), frame=frame, group=pb.name)
                if pb.upbge_jiggle.allow_stretch:
                    pb.keyframe_insert("scale", frame=frame, group=pb.name)

        # Baked bones must not be simulated twice.
        for pb in pbones:
            pb.upbge_jiggle.enabled = False

        scene.frame_set(frame_orig)
        self.report({'INFO'}, "Baked %d bone(s) into '%s' (Bone Dynamics disabled on them)"
                    % (len(pbones), new_action.name))
        return {'FINISHED'}


class UPBGE_OT_jiggle_transfer(Operator):
    """Copy the baked Bone Dynamics action of the active armature to the other selected armatures"""
    bl_idname = "upbge.jiggle_transfer"
    bl_label = "Transfer Animation"
    bl_options = {'REGISTER', 'UNDO'}

    @classmethod
    def poll(cls, context):
        ob = context.object
        if ob is None or ob.type != 'ARMATURE' or ob.animation_data is None:
            return False
        act = ob.animation_data.action
        if act is None or not act.name.endswith("_jiggle_bake"):
            return False
        return any(o is not ob and o.type == 'ARMATURE' for o in context.selected_objects)

    def execute(self, context):
        src = context.object
        act = src.animation_data.action
        count = 0
        for o in context.selected_objects:
            if o is src or o.type != 'ARMATURE':
                continue
            if o.animation_data is None:
                o.animation_data_create()
            o.animation_data.action = act
            count += 1
        self.report({'INFO'}, "Transferred '%s' to %d armature(s)" % (act.name, count))
        return {'FINISHED'}


# ---------------------------------------------------------------------------
# UI
# ---------------------------------------------------------------------------

def draw_bone_dynamics(layout, context):
    bone = context.active_pose_bone
    if bone is None:
        layout.label(text="Select a bone in Pose Mode", icon='INFO')
        return
    s = bone.upbge_jiggle

    row = layout.row(align=True)
    row.menu("UPBGE_MT_jiggle_presets", text=UPBGE_MT_jiggle_presets.bl_label)
    row.operator("upbge.jiggle_preset_add", text="", icon='ADD')
    row.operator("upbge.jiggle_preset_add", text="", icon='REMOVE').remove_active = True

    col = layout.column(align=True)
    col.operator("upbge.jiggle_add")
    col.operator("upbge.jiggle_remove")
    col.operator("upbge.jiggle_reset")
    col.operator("upbge.jiggle_bake")
    col.operator("upbge.jiggle_transfer")
    if hasattr(bpy.types, "UPBGE_OT_add_capsule_colliders"):
        col.operator("upbge.add_capsule_colliders", icon='MESH_CYLINDER')

    col = layout.column(align=True)
    col.active = s.enabled
    col.prop(s, "allow_stretch", toggle=True)
    col.prop(s, "chain_mode", toggle=True)
    col.prop(s, "dynamic_parent", toggle=True)
    col.prop(s, "debug", toggle=True)

    box = layout.column(align=True)
    box.active = s.enabled
    header = box.box()
    header.alignment = 'CENTER'
    header.label(text="Displacement")
    for name in FLOAT_SETTINGS:
        box.prop(s, name)

    if not s.enabled:
        layout.label(text="Bone Dynamics off for this bone", icon='INFO')


class UPBGE_PT_bone_dynamics_view3d(Panel):
    bl_label = "Bone Dynamics"
    bl_idname = "UPBGE_PT_bone_dynamics_view3d"
    bl_space_type = 'VIEW_3D'
    bl_region_type = 'UI'
    bl_category = "Bone Dynamics"
    bl_context = "posemode"

    def draw(self, context):
        draw_bone_dynamics(self.layout, context)


class UPBGE_PT_bone_dynamics_bone(Panel):
    bl_label = "Bone Dynamics (UPBGE)"
    bl_idname = "UPBGE_PT_bone_dynamics_bone"
    bl_space_type = 'PROPERTIES'
    bl_region_type = 'WINDOW'
    bl_context = "bone"
    bl_options = {'DEFAULT_CLOSED'}

    @classmethod
    def poll(cls, context):
        return context.active_pose_bone is not None

    def draw_header(self, context):
        self.layout.prop(context.active_pose_bone.upbge_jiggle, "enabled", text="")

    def draw(self, context):
        draw_bone_dynamics(self.layout, context)


classes = (
    UPBGE_JiggleSettings,
    UPBGE_MT_jiggle_presets,
    UPBGE_OT_jiggle_preset_add,
    UPBGE_OT_jiggle_add,
    UPBGE_OT_jiggle_remove,
    UPBGE_OT_jiggle_reset,
    UPBGE_OT_jiggle_bake,
    UPBGE_OT_jiggle_transfer,
    UPBGE_PT_bone_dynamics_view3d,
    UPBGE_PT_bone_dynamics_bone,
)


def register():
    for cls in classes:
        bpy.utils.register_class(cls)
    bpy.types.PoseBone.upbge_jiggle = PointerProperty(type=UPBGE_JiggleSettings)


def unregister():
    del bpy.types.PoseBone.upbge_jiggle
    for cls in reversed(classes):
        bpy.utils.unregister_class(cls)


if __name__ == "__main__":
    register()
