"""Puts the Framework Control Board in assets/M0110.blend and writes Resources/M0110.usdz.

The board is Framework's own CAD, ControlBoard.stp from
FrameworkComputer/Framework-Wireless-Touchpad-Keyboard (CC BY 4.0). OpenCascade
meshes it, then Blender runs this same file to swap it in for the old board,
with its USB-C port where the nice!nano's was. Run tools/win-ui-models.sh
afterwards for the Windows copy.

    uv run --python 3.12 --with cadquery-ocp tools/make-control-board.py <ControlBoard.stp>
"""
import json
import math
import os
import subprocess
import sys
import tempfile

try:
    import bpy
    import bmesh
    from mathutils import Matrix, Vector
except ImportError:
    bpy = None

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
BLENDER = os.environ.get("BLENDER", "/Applications/Blender.app/Contents/MacOS/Blender")

# Blender world space, in meters. The port sits at the case's cable slot.
PORT = (-0.1, 0.0454)
FLOOR = 0.003
# Header pad radii. The holes in the CAD are 1 mm.
HOLE, PAD = 0.0005, 0.0008


def convert(step, glb):
    """Meshes the STEP into a glTF and returns the PCB's 1 mm holes as (x, y) in meters."""
    from OCP.BRepAdaptor import BRepAdaptor_Surface
    from OCP.BRepBndLib import BRepBndLib
    from OCP.BRepMesh import BRepMesh_IncrementalMesh
    from OCP.Bnd import Bnd_Box
    from OCP.GeomAbs import GeomAbs_Cylinder
    from OCP.Message import Message_ProgressRange
    from OCP.OCP.collections import (IndexedDataMap_TCollection_AsciiString_TCollection_AsciiString,
                                     Sequence_TDF_Label)
    from OCP.RWGltf import RWGltf_CafWriter
    from OCP.STEPCAFControl import STEPCAFControl_Reader
    from OCP.TCollection import TCollection_AsciiString, TCollection_ExtendedString
    from OCP.TDocStd import TDocStd_Document
    from OCP.TopAbs import TopAbs_FACE, TopAbs_SOLID
    from OCP.TopExp import TopExp_Explorer
    from OCP.TopoDS import TopoDS
    from OCP.XCAFDoc import XCAFDoc_DocumentTool

    doc = TDocStd_Document(TCollection_ExtendedString("board"))
    reader = STEPCAFControl_Reader()
    reader.SetNameMode(True)
    reader.ReadFile(step)
    reader.Transfer(doc)
    shapes = XCAFDoc_DocumentTool.ShapeTool_s(doc.Main())
    roots = Sequence_TDF_Label()
    shapes.GetFreeShapes(roots)
    shape = shapes.GetShape_s(roots.Value(1))
    # Millimeters. Coarse enough to keep the file small, fine enough for round parts.
    BRepMesh_IncrementalMesh(shape, 0.06, False, 0.6, True)
    writer = RWGltf_CafWriter(TCollection_AsciiString(glb), True)
    writer.SetMergeFaces(True)
    writer.Perform(doc, IndexedDataMap_TCollection_AsciiString_TCollection_AsciiString(),
                   Message_ProgressRange())

    solids = TopExp_Explorer(shape, TopAbs_SOLID)
    while solids.More():
        box = Bnd_Box()
        BRepBndLib.Add_s(solids.Current(), box)
        if box.CornerMax().X() - box.CornerMin().X() > 90:
            pcb = solids.Current()
        solids.Next()
    holes = set()
    faces = TopExp_Explorer(pcb, TopAbs_FACE)
    while faces.More():
        surface = BRepAdaptor_Surface(TopoDS.Face(faces.Current()))
        if surface.GetType() == GeomAbs_Cylinder:
            c = surface.Cylinder()
            if abs(c.Radius() - HOLE * 1000) < 0.01:
                # The STEP is Y up, and the glTF import turns its -Z into Blender's +y.
                holes.add((round(c.Location().X() / 1000, 5), round(-c.Location().Z() / 1000, 5)))
        faces.Next()
    return sorted(holes)


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    with tempfile.TemporaryDirectory() as tmp:
        glb = os.path.join(tmp, "ControlBoard.glb")
        holes = convert(sys.argv[1], glb)
        print(len(holes), "header holes")
        subprocess.run([BLENDER, "-b", os.path.join(ROOT, "assets", "M0110.blend"),
                        "--python", os.path.abspath(__file__), "--",
                        glb, json.dumps(holes)], check=True)


# Everything below runs inside Blender.

def material(name, colour, metallic=0.0, roughness=0.5):
    m = bpy.data.materials.get(name) or bpy.data.materials.new(name)
    if m.node_tree is None:
        m.use_nodes = True
    bsdf = next(n for n in m.node_tree.nodes if n.type == "BSDF_PRINCIPLED")
    bsdf.inputs["Base Color"].default_value = (*colour, 1)
    bsdf.inputs["Metallic"].default_value = metallic
    bsdf.inputs["Roughness"].default_value = roughness
    m.diffuse_color = (*colour, 1)
    return m


def bounds(objects):
    points = [o.matrix_world @ Vector(c) for o in objects for c in o.bound_box]
    return (Vector([min(p[i] for p in points) for i in range(3)]),
            Vector([max(p[i] for p in points) for i in range(3)]))


def pads(bm, holes, bottom, top, index, n=16):
    """Gold rings round the header holes, on the top face and down each barrel."""
    ring = [(math.cos(2 * math.pi * i / n), math.sin(2 * math.pi * i / n)) for i in range(n)]

    def strip(x, y, r0, z0, r1, z1, smooth):
        a = [bm.verts.new((x + r0 * c, y + r0 * s, z0)) for c, s in ring]
        b = [bm.verts.new((x + r1 * c, y + r1 * s, z1)) for c, s in ring]
        for i in range(n):
            j = (i + 1) % n
            face = bm.faces.new((a[i], b[i], b[j], a[j]))
            face.material_index = index
            face.smooth = smooth

    lift = top + 0.000035
    for x, y in holes:
        strip(x, y, HOLE, lift, PAD, lift, False)
        strip(x, y, PAD, top, PAD, lift, True)
        strip(x, y, HOLE, bottom, HOLE, lift, True)


def build(name, items, origin, collection, extra=None):
    """Joins the parts into one mesh object with its origin at `origin` (world space)."""
    depsgraph = bpy.context.evaluated_depsgraph_get()
    bm = bmesh.new()
    mats = []
    for obj, mat in items:
        if mat not in mats:
            mats.append(mat)
        mesh = bpy.data.meshes.new_from_object(obj.evaluated_get(depsgraph))
        mesh.transform(obj.matrix_world)
        for p in mesh.polygons:
            p.material_index = mats.index(mat)
        bm.from_mesh(mesh)
        bpy.data.meshes.remove(mesh)
    if extra:
        mats.append(extra[0])
        extra[1](bm, len(mats) - 1)
    bmesh.ops.translate(bm, vec=-origin, verts=bm.verts)
    mesh = bpy.data.meshes.new(name)
    bm.to_mesh(mesh)
    bm.free()
    for m in mats:
        mesh.materials.append(m)
    obj = bpy.data.objects.new(name, mesh)
    collection.objects.link(obj)
    obj.matrix_world = Matrix.Translation(origin)
    return obj


def place(obj, parent, world):
    obj.parent = parent
    obj.matrix_parent_inverse = Matrix.Identity(4)
    obj.matrix_world = world


def blender_main():
    glb, holes = sys.argv[sys.argv.index("--") + 1:]
    holes = json.loads(holes)
    m0110 = bpy.data.objects["M0110"]
    collection = m0110.users_collection[0]
    for name in ("NiceNano", "ControlBoard"):
        if old := bpy.data.objects.get(name):
            for o in [*old.children_recursive, old]:
                mesh = o.data
                bpy.data.objects.remove(o)
                if mesh and mesh.users == 0:
                    bpy.data.meshes.remove(mesh)

    objects = set(bpy.data.objects)
    bpy.ops.import_scene.gltf(filepath=glb)
    imported = [o for o in bpy.data.objects if o not in objects]
    meshes = [o for o in imported if o.type == "MESH"]

    mask = material("ControlBoard", (0.04, 0.045, 0.055), roughness=0.42)
    gold = material("Gold", (0.95, 0.74, 0.36), metallic=0.95, roughness=0.25)
    metal = material("Metal", (0.75, 0.75, 0.77), metallic=1, roughness=0.25)
    black = material("Chip", (0.02, 0.02, 0.02))
    plastic = material("Connector", (0.88, 0.86, 0.8), roughness=0.55)
    led = material("LED", (0.96, 0.96, 0.94), roughness=0.3)

    def part(o):
        n = o.name
        if n.startswith("DAISY_KB_PCBA"): return "board", mask
        if n.startswith("DAISY_KB_METAL_CASE"): return "shield", metal
        if n.startswith(("UB227", "MSBR-1")): return "parts", metal
        if n.startswith(("MSBR", "SKRPAK")): return "parts", black
        if n.startswith("FP243A"): return "parts", plastic if n.endswith("_1") else black
        if n.startswith("GWF"): return "parts", plastic
        return "parts", led

    groups = {"board": [], "shield": [], "parts": []}
    for o in meshes:
        group, mat = part(o)
        groups[group].append((o, mat))
        # Parts under the board never face the camera, and the USB-C is busy.
        _, hi = bounds([o])
        ratio = 0.15 if hi.z < 0.0005 else 0.5 if o.name.startswith("UB227") else 1
        if ratio < 1:
            o.modifiers.new("Decimate", "DECIMATE").ratio = ratio

    # Rest the lowest part on the floor with the port at PORT, level in world space.
    port_lo, port_hi = bounds([o for o, _ in groups["parts"] if o.name.startswith("UB227")])
    lo, _ = bounds(meshes)
    shift = Vector((PORT[0] - (port_lo.x + port_hi.x) / 2, PORT[1] - port_hi.y, FLOOR - lo.z))
    for o in imported:
        if o.parent is None:
            o.matrix_world = Matrix.Translation(shift) @ o.matrix_world
    bpy.context.view_layer.update()

    board_lo, board_hi = bounds([o for o, _ in groups["board"]])
    centre = (board_lo + board_hi) / 2
    holes = [(x + shift.x, y + shift.y) for x, y in holes]
    board = build("ControlBoard", groups["board"], centre, collection,
                  extra=(gold, lambda bm, i: pads(bm, holes, board_lo.z, board_hi.z, i)))
    # The radio sits under the shield can, so the waves start from its top.
    can_lo, can_hi = bounds([o for o, _ in groups["shield"]])
    can_top = Vector(((can_lo.x + can_hi.x) / 2, (can_lo.y + can_hi.y) / 2, can_hi.z))
    shield = build("ControlBoard_Shield", groups["shield"], can_top, collection)
    parts = build("ControlBoard_Parts", groups["parts"], centre, collection)

    place(board, m0110, Matrix.Translation(centre))
    bpy.context.view_layer.update()
    place(shield, board, Matrix.Translation(can_top))
    place(parts, board, Matrix.Translation(centre))

    for o in imported:
        bpy.data.objects.remove(o)
    for data in (bpy.data.meshes, bpy.data.materials):
        for block in [b for b in data if b.users == 0]:
            data.remove(block)

    # The charger and level shifter boards go in front of the control board.
    for name in ("LevelShifter", "Charger"):
        obj = bpy.data.objects[name]
        _, hi = bounds([obj])
        obj.matrix_world = Matrix.Translation((0, board_lo.y - 0.004 - hi.y, 0)) @ obj.matrix_world

    bpy.ops.wm.save_mainfile(compress=True)
    keep = {m0110, *m0110.children_recursive}
    for o in bpy.context.view_layer.objects:
        o.select_set(o in keep)
    out = os.path.join(ROOT, "Resources", "M0110.usdz")
    bpy.ops.wm.usd_export(filepath=out, selected_objects_only=True, export_uvmaps=False,
                          convert_orientation=True, export_global_forward_selection="NEGATIVE_Z",
                          export_global_up_selection="Y", convert_world_material=False)
    print("wrote", out)


if __name__ == "__main__":
    blender_main() if bpy else main()
