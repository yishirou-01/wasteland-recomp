import bpy
import math
from pathlib import Path

# Clear all
bpy.ops.wm.read_factory_settings(use_empty=True)

# Create scene
scene = bpy.context.scene
scene.render.engine = 'BLENDER_EEVEE'
scene.render.resolution_x = 1200
scene.render.resolution_y = 1200
scene.render.resolution_percentage = 100
scene.render.film_transparent = False

# World background
world = bpy.data.worlds.new("StudioWorld")
scene.world = world
world.use_nodes = True
bg = world.node_tree.nodes.get("Background")
if bg:
    bg.inputs[0].default_value = (0.12, 0.13, 0.15, 1.0)
    bg.inputs[1].default_value = 1.0

# Import GLB
glb_path = "/mnt/Almacenamiento/juegos/THAW/tools/out/preview_mindy.glb"
bpy.ops.import_scene.gltf(filepath=glb_path)

mesh_obj = next(o for o in bpy.data.objects if o.type == 'MESH')
mesh_obj.select_set(True)
bpy.context.view_layer.objects.active = mesh_obj

# Create Camera
cam_data = bpy.data.cameras.new("StudioCamera")
cam_obj = bpy.data.objects.new("StudioCamera", cam_data)
scene.collection.objects.link(cam_obj)
scene.camera = cam_obj

# Create Key, Fill, Back lights
def create_light(name, ltype, energy, color, loc):
    ldata = bpy.data.lights.new(name, ltype)
    ldata.energy = energy
    ldata.color = color
    lobj = bpy.data.objects.new(name, ldata)
    lobj.location = loc
    scene.collection.objects.link(lobj)
    return lobj

create_light("KeyLight", 'AREA', 350.0, (1.0, 0.95, 0.9), (1.2, -2.5, 2.0))
create_light("FillLight", 'AREA', 180.0, (0.85, 0.9, 1.0), (-1.8, -2.0, 1.4))
create_light("RimLight", 'SUN', 3.0, (1.0, 1.0, 1.0), (0.0, 2.5, 2.5))
create_light("GroundBounce", 'POINT', 50.0, (0.9, 0.9, 0.9), (0.0, -1.0, 0.2))

out_dir = Path("/home/cristian/.gemini/antigravity/brain/b3746bf5-be11-4ede-bd9a-cf0729bd59ac")

# 1. Front Full Body
cam_obj.location = (0.0, -3.2, 0.95)
cam_obj.rotation_euler = (math.radians(90), 0, 0)
cam_data.lens = 65
scene.render.filepath = str(out_dir / "preview_mindy_render_front.png")
bpy.ops.render.render(write_still=True)
print("Rendered front")

# 2. 3/4 Perspective
cam_obj.location = (1.5, -2.8, 1.1)
cam_obj.rotation_euler = (math.radians(85), 0, math.radians(28))
cam_data.lens = 60
scene.render.filepath = str(out_dir / "preview_mindy_render_persp.png")
bpy.ops.render.render(write_still=True)
print("Rendered persp")

# 3. Head & Bust Closeup
cam_obj.location = (0.2, -1.0, 1.58)
cam_obj.rotation_euler = (math.radians(88), 0, math.radians(10))
cam_data.lens = 85
scene.render.filepath = str(out_dir / "preview_mindy_render_head.png")
bpy.ops.render.render(write_still=True)
print("Rendered head")
