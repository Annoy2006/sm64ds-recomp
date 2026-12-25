#!/usr/bin/env python3
"""The exported model (made-up files from build/assets_test's export_everything) in Blender's own OBJ importer.

Needs Blender as a Python module (pip install bpy; it wants the Python version its wheel was built for, e.g.
python3.11 -m venv v && v/bin/pip install bpy). Run it with that Python, or point BPY_PYTHON at it:

    BPY_PYTHON=v/bin/python python3 tests/assets/blender_import_test.py [build/assets_test]

Checks: the importer reads the file without errors, the model's part is there with its three corners and
one face, the material has the exported texture as an image Blender could load, and texture coordinates.
"""

import os
import pathlib
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[2]


def run_in_blender(folder: pathlib.Path) -> None:
    import bpy  # noqa: PLC0415

    objs = sorted(folder.rglob("*.obj"))
    if not objs:
        sys.exit("no OBJ exported")
    for obj in objs:
        bpy.ops.wm.read_factory_settings(use_empty=True)
        result = bpy.ops.wm.obj_import(filepath=str(obj))
        if "FINISHED" not in result:
            sys.exit(f"{obj.name}: Blender's importer answered {result}")
        meshes = [o for o in bpy.context.scene.objects if o.type == "MESH"]
        if not meshes:
            sys.exit(f"{obj.name}: nothing imported")
        names = sorted(o.name for o in meshes)
        verts = sum(len(o.data.vertices) for o in meshes)
        faces = sum(len(o.data.polygons) for o in meshes)
        print(f"blender: {obj.relative_to(folder)}: objects {names}, {verts} corners, {faces} faces")
        if "root" not in names:
            sys.exit(f"{obj.name}: the part 'root' is missing")
        if verts != 3 or faces != 1:
            sys.exit(f"{obj.name}: expected 3 corners and 1 face")
        mesh = next(o for o in meshes if o.name == "root").data
        if not mesh.uv_layers:
            sys.exit(f"{obj.name}: no texture coordinates")
        mats = [m for m in mesh.materials if m]
        if not mats or mats[0].name != "skin":
            sys.exit(f"{obj.name}: material 'skin' missing ({[m.name for m in mats]})")
        images = [n.image for n in mats[0].node_tree.nodes if n.type == "TEX_IMAGE" and n.image]
        if not images:
            sys.exit(f"{obj.name}: the material has no texture")
        img = images[0]
        if tuple(img.size) != (8, 8) or not img.has_data and img.pixels is None:
            sys.exit(f"{obj.name}: texture {img.filepath} not loaded (size {tuple(img.size)})")
        print(f"blender: material skin with texture {pathlib.Path(img.filepath).name} ({img.size[0]} x {img.size[1]})")
    print("blender import: ok")


def main() -> None:
    if len(sys.argv) > 2 and sys.argv[1] == "--inside":
        run_in_blender(pathlib.Path(sys.argv[2]))
        return
    test = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "build" / "assets_test"
    try:
        import bpy  # noqa: F401, PLC0415
        python = sys.executable
    except ImportError:
        python = os.environ.get("BPY_PYTHON")
        if not python:
            print("blender import: skipped (no bpy; set BPY_PYTHON to a Python with pip install bpy)")
            return
    with tempfile.TemporaryDirectory() as tmp:
        keep = pathlib.Path(tmp) / "export"
        env = dict(os.environ, ASSETS_EXPORT_KEEP=str(keep))
        r = subprocess.run([str(test), "export_everything"], env=env, capture_output=True, text=True)
        if r.returncode != 0 or not keep.exists():
            print(r.stdout, r.stderr)
            sys.exit("the export test failed")
        r = subprocess.run([python, "-I", str(pathlib.Path(__file__).resolve()), "--inside", str(keep)],
                           capture_output=True, text=True)
        for line in r.stdout.splitlines():
            if line.startswith("blender"):
                print(line)
        if r.returncode != 0:
            print(r.stdout[-3000:], r.stderr[-3000:])
            sys.exit("Blender's import failed")


if __name__ == "__main__":
    main()
