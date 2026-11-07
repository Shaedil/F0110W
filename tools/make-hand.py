"""Builds the Gestures pane's hand and writes Resources/Hand.usdz.

The hand points its index finger down at the desk with the other fingers curled
and the thumb across them. It is modelled upright (fingers up, palm toward -x),
then turned so the finger points down with the palm toward -y and the origin at
the fingertip, which is the point the app moves around.

The model is z up, in meters, but the file says Y-up because SceneKit flips a
Z-up file on import.

    uv run --with scikit-image --with numpy tools/make-hand.py
"""
import os
import subprocess
import tempfile

import numpy as np
from skimage import filters, measure

STEP = 0.0008


def capsule(p, a, b, ra, rb):
    a, b = np.array(a), np.array(b)
    ab = b - a
    t = np.clip(((p - a) @ ab) / (ab @ ab), 0, 1)
    closest = a + t[..., None] * ab
    return np.linalg.norm(p - closest, axis=-1) - (ra + (rb - ra) * t)


def rounded_box(p, centre, half, r):
    q = np.abs(p - np.array(centre)) - (np.array(half) - r)
    return np.linalg.norm(np.maximum(q, 0), axis=-1) + np.minimum(q.max(axis=-1), 0) - r


def smin(a, b, k=0.006):
    h = np.clip(0.5 + 0.5 * (b - a) / k, 0, 1)
    return b + (a - b) * h - k * h * (1 - h)


# Index finger at -y, pinky at +y. Each curled finger is y, radius, length scale.
INDEX_RADIUS = 0.0093
CURLED = [
    (-0.0085, 0.0091, 1.05),
    (0.0085, 0.0086, 1.0),
    (0.0245, 0.0076, 0.88),
]
# The index finger, from the knuckle to the end of the last bone. It bends a little
# toward the palm, like a relaxed pointing finger.
INDEX_JOINTS = [(0.0, -0.026, 0.022), (-0.001, -0.026, 0.064),
                (-0.003, -0.026, 0.088), (-0.005, -0.026, 0.106)]
TIP = np.array(INDEX_JOINTS[-1]) + (0, 0, INDEX_RADIUS * 0.88)


def hand(p):
    d = rounded_box(p, (0.004, 0.0, -0.012), (0.014, 0.036, 0.034), 0.011)
    # The forearm leans toward the palm, since the wrist bends to point the finger down.
    d = smin(d, capsule(p, (0.004, 0, -0.05), (-0.045, 0, -0.15), 0.0235, 0.026), 0.012)
    # A plain union along the finger, since a smooth one bulges at each joint.
    r = INDEX_RADIUS
    radii = [r * 1.08, r, r * 0.95, r * 0.88]
    f = capsule(p, INDEX_JOINTS[0], INDEX_JOINTS[1], radii[0], radii[1])
    for a, b, ra, rb in zip(INDEX_JOINTS[1:], INDEX_JOINTS[2:], radii[1:], radii[2:]):
        f = np.minimum(f, capsule(p, a, b, ra, rb))
    d = smin(d, f, 0.009)
    for y, r, s in CURLED:
        mcp = (0.0, y, 0.022)
        pip = (-0.024 * s, y, 0.024)
        dip = (pip[0] - 0.002, y, 0.024 - 0.022 * s)
        tip = (dip[0] + 0.013 * s, y, dip[2] - 0.006)
        f = capsule(p, mcp, pip, r * 1.08, r)
        f = smin(f, capsule(p, pip, dip, r, r * 0.95), 0.003)
        f = smin(f, capsule(p, dip, tip, r * 0.95, r * 0.88), 0.003)
        d = smin(d, f, 0.009)
    # Fill the gap between the curled fingers and the palm, or the mesh shows a
    # jagged seam there.
    d = smin(d, rounded_box(p, (-0.016, 0.007, 0.006), (0.009, 0.0235, 0.013), 0.006), 0.006)
    # The thumb, from the heel of the palm across the curled middle finger.
    base = (-0.017, -0.039, -0.012)
    ip = (-0.038, -0.031, 0.001)
    tip = (-0.041, -0.012, 0.008)
    d = smin(d, capsule(p, (-0.002, -0.026, -0.034), base, 0.0135, 0.0118), 0.008)
    t = capsule(p, base, ip, 0.0115, 0.0103)
    t = smin(t, capsule(p, ip, tip, 0.0103, 0.0094), 0.003)
    return smin(d, t, 0.004)


def mesh(field, lo, hi):
    axes = [np.arange(l, h, STEP) for l, h in zip(lo, hi)]
    grid = np.stack(np.meshgrid(*axes, indexing="ij"), axis=-1)
    # A light blur smooths out the steps where the fingers meet.
    values = filters.gaussian(field(grid), sigma=1.5, preserve_range=True)
    verts, faces, normals, _ = measure.marching_cubes(values, 0, spacing=(STEP,) * 3)
    verts += np.array([a[0] for a in axes])
    # marching_cubes returns normals that point into the solid, so flip them.
    return verts, faces, -normals


def point_down(verts, normals):
    """Turns the upright hand so the finger points down: (x, y, z) to (y, x, -z),
    a proper rotation, with the fingertip at the origin."""
    turn = np.array([[0, 1, 0], [1, 0, 0], [0, 0, -1]])
    return (verts - TIP) @ turn.T, normals @ turn.T


def usda_mesh(name, verts, faces, normals):
    pts = ", ".join(f"({x:.5f}, {y:.5f}, {z:.5f})" for x, y, z in verts)
    nrm = ", ".join(f"({x:.4f}, {y:.4f}, {z:.4f})" for x, y, z in normals)
    idx = ", ".join(str(i) for i in faces.ravel())
    counts = ", ".join("3" for _ in range(len(faces)))
    return f"""    def Mesh "{name}"
    {{
        int[] faceVertexCounts = [{counts}]
        int[] faceVertexIndices = [{idx}]
        point3f[] points = [{pts}]
        normal3f[] normals = [{nrm}] (interpolation = "vertex")
        uniform token subdivisionScheme = "none"
    }}
"""


def main():
    root = os.path.join(os.path.dirname(__file__), "..")
    v, f, n = mesh(hand, (-0.08, -0.06, -0.17), (0.04, 0.05, 0.125))
    v, n = point_down(v, n)
    print("Hand", len(v), "vertices", len(f), "faces")
    body = usda_mesh("Hand", v, f, n)
    text = f'#usda 1.0\n(\n    defaultPrim = "HandModel"\n    metersPerUnit = 1\n    upAxis = "Y"\n)\n\ndef Xform "HandModel"\n{{\n{body}}}\n'
    with tempfile.TemporaryDirectory() as tmp:
        usda = os.path.join(tmp, "Hand.usda")
        usdc = os.path.join(tmp, "Hand.usdc")
        open(usda, "w").write(text)
        subprocess.run(["usdcat", usda, "-o", usdc], check=True)
        out = os.path.join(root, "Resources", "Hand.usdz")
        if os.path.exists(out):
            os.remove(out)
        subprocess.run(["usdzip", out, "Hand.usdc"], check=True, cwd=tmp)
    print("wrote", os.path.normpath(out))


main()
