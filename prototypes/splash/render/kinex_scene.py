"""KINEX splash renders (Blender 5.3 / Cycles), headless.

Usage:
  blender -b --factory-startup -P kinex_scene.py -- --variant prism|glass|mirror
          [--frame N | --anim] [--start 1 --end 300] [--samples 32]
          [--device OPTIX|CUDA] [--out DIR] [--pct 100]

Variants
  prism  : white light sheet through haze -> dispersive glass prism -> spectrum fan
           sweeps across brushed-steel letters.
  glass  : glass letters, moving spot light, real refractive caustics (MNEE) on a
           dark cyclorama.
  mirror : collimated beam in dust haze -> flat mirror -> convex mirror -> widening
           cone onto chrome letters.

Light transport that a GPU path tracer cannot sample at 16-64 spp (a collimated
beam seen *after* a prism or a mirror, inside haze) is traced analytically here
(Snell + Cauchy dispersion + Fresnel for the prism, image-source method for the
mirrors) and re-emitted as physically placed lights at the exit faces.  Everything
else (refraction of the scene through the glass, dispersion in the glass itself,
reflections, volume scattering, caustics of the glass letters) is Cycles.
"""
import bpy, bmesh, math, sys, os, argparse
from mathutils import Vector, Matrix

FPS = 120
NFRAMES = 300
WORD_W = 6.0           # metres, word width (camera framing gives ~58% of frame)
FONT = "C:/Windows/Fonts/seguibl.ttf"   # Segoe UI Black


def args():
    a = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else []
    p = argparse.ArgumentParser()
    p.add_argument("--variant", default="prism")
    p.add_argument("--frame", type=int, default=240)
    p.add_argument("--anim", action="store_true")
    p.add_argument("--start", type=int, default=1)
    p.add_argument("--end", type=int, default=NFRAMES)
    p.add_argument("--samples", type=int, default=16)
    p.add_argument("--device", default="OPTIX")
    p.add_argument("--out", default="")
    p.add_argument("--pct", type=int, default=100)
    p.add_argument("--font", default=FONT)
    p.add_argument("--thresh", type=float, default=0.03)
    p.add_argument("--nohaze", action="store_true")
    p.add_argument("--nomnee", action="store_true")
    p.add_argument("--denoiser", default="OPTIX")   # OIDN re-inits per frame (+2 s)
    p.add_argument("--dngpu", type=int, default=1)
    return p.parse_args(a)


A = args()
HERE = os.path.dirname(os.path.abspath(__file__))
OUT = A.out or os.path.join(HERE, "_frames", A.variant)


# ---------------------------------------------------------------- helpers
def link(name, data):
    o = bpy.data.objects.new(name, data)
    bpy.context.scene.collection.objects.link(o)
    return o


def smooth(x):
    x = max(0.0, min(1.0, x))
    return x * x * (3 - 2 * x)


def ramp(f, f0, f1):
    return smooth((f - f0) / (f1 - f0))


def T(sec):
    return 1 + sec * FPS


def new_mat(name):
    m = bpy.data.materials.new(name)
    try:
        m.use_nodes = True
    except Exception:
        pass
    return m, m.node_tree.nodes, m.node_tree.links


def principled(name, **kw):
    m, n, l = new_mat(name)
    b = n["Principled BSDF"]
    for k, v in kw.items():
        b.inputs[k].default_value = v
    return m, b


def key_input(sock, frames_vals):
    for f, v in frames_vals:
        sock.default_value = v
        sock.keyframe_insert("default_value", frame=f)


def key_prop(obj, prop, frames_vals):
    for f, v in frames_vals:
        setattr(obj, prop, v)
        obj.keyframe_insert(prop, frame=f)


def orient(obj, direction, up=Vector((0, 0, 1))):
    """Point local -Z along `direction`, local X along `up` (projected)."""
    z = -direction.normalized()
    x = (up - up.dot(z) * z)
    if x.length < 1e-6:
        x = Vector((1, 0, 0))
    x.normalize()
    y = z.cross(x)
    m = Matrix((x, y, z)).transposed()
    obj.rotation_mode = "QUATERNION"
    obj.rotation_quaternion = m.to_quaternion()


def area_light(name, size, size_y, energy, color, spread_deg, shape="RECTANGLE"):
    L = bpy.data.lights.new(name, "AREA")
    L.shape = shape
    L.size = size
    L.size_y = size_y
    L.energy = energy
    L.color = color
    L.spread = math.radians(spread_deg)
    return link(name, L)


def kelvin(k):
    # Tanner Helland approximation, returned roughly linear
    t = k / 100.0
    r = 255 if t <= 66 else 329.7 * (t - 60) ** -0.1332
    g = 99.47 * math.log(t) - 161.1 if t <= 66 else 288.1 * (t - 60) ** -0.0755
    b = 255 if t >= 66 else (0 if t <= 19 else 138.5 * math.log(t - 10) - 305.0)
    c = [max(0, min(255, v)) / 255 for v in (r, g, b)]
    return tuple(v ** 2.2 for v in c)


# ---------------------------------------------------------------- scene base
def setup_scene():
    for o in list(bpy.data.objects):
        bpy.data.objects.remove(o, do_unlink=True)
    sc = bpy.context.scene
    sc.render.engine = "CYCLES"
    sc.render.resolution_x, sc.render.resolution_y = 1280, 720
    sc.render.resolution_percentage = A.pct
    sc.render.fps = FPS
    sc.frame_start, sc.frame_end = 1, NFRAMES
    sc.render.use_persistent_data = True
    sc.render.image_settings.file_format = "PNG"
    sc.render.image_settings.color_mode = "RGB"
    sc.render.image_settings.color_depth = "8"
    sc.render.image_settings.compression = 30
    sc.render.use_overwrite = False
    sc.render.use_placeholder = True
    cy = sc.cycles
    cy.samples = A.samples
    cy.use_adaptive_sampling = True
    cy.adaptive_threshold = A.thresh
    cy.use_denoising = True
    cy.denoiser = A.denoiser if A.denoiser != "NONE" else "OPENIMAGEDENOISE"
    cy.use_denoising = A.denoiser != "NONE"
    try:
        cy.denoising_use_gpu = bool(A.dngpu)
    except Exception:
        pass
    cy.use_animated_seed = False          # stable noise -> less denoiser flicker
    cy.max_bounces = 8
    cy.diffuse_bounces = 1
    cy.glossy_bounces = 3
    cy.transmission_bounces = 8
    cy.volume_bounces = 0
    cy.transparent_max_bounces = 4
    cy.caustics_reflective = False
    cy.caustics_refractive = True
    cy.sample_clamp_direct = 0.0
    cy.sample_clamp_indirect = 6.0
    cy.tile_size = 2048
    cy.blur_glossy = 1.0
    prefs = bpy.context.preferences.addons["cycles"].preferences
    used = []
    for dev_type in [A.device] + [t for t in ("OPTIX", "CUDA") if t != A.device]:
        try:
            prefs.compute_device_type = dev_type
            prefs.get_devices()
        except Exception as e:
            print("device type", dev_type, "failed:", e)
            continue
        used = []
        for d in prefs.devices:
            d.use = (d.type == dev_type and "NVIDIA" in d.name)   # GPU only, never CPU
            if d.use:
                used.append(d.name)
        if used:
            break
    if not used:
        raise SystemExit("NO GPU DEVICE (OPTIX/CUDA) AVAILABLE - refusing CPU render")
    cy.device = "GPU"
    print("GPU_DEVICE", prefs.compute_device_type, used)
    vs = sc.view_settings
    try:
        vs.view_transform = "AgX"
        vs.look = "AgX - Medium High Contrast"
    except Exception as e:
        print("view transform:", e)
    vs.exposure = 0.0
    print("view:", vs.view_transform, vs.look)
    w = bpy.data.worlds.new("W")
    sc.world = w
    try:
        w.use_nodes = True
    except Exception:
        pass
    w.node_tree.nodes["Background"].inputs["Color"].default_value = (0, 0, 0, 1)
    return sc


def camera(sc, loc=(0, -14, 1.25), target=(0, 0, -0.2), lens=50, fstop=5.6):
    cd = bpy.data.cameras.new("Cam")
    cd.lens = lens
    cd.sensor_fit = "HORIZONTAL"
    cd.sensor_width = 36
    cam = link("Cam", cd)
    cam.location = loc
    d = Vector(target) - Vector(loc)
    cam.rotation_mode = "QUATERNION"
    cam.rotation_quaternion = d.to_track_quat("-Z", "Y")
    cd.dof.use_dof = True
    cd.dof.focus_distance = d.length
    cd.dof.aperture_fstop = fstop
    sc.camera = cam
    return cam


def make_word(extrude=0.17, bevel=0.035, res=3):
    cu = bpy.data.curves.new("KINEXtxt", "FONT")
    cu.body = "KINEX"
    cu.font = bpy.data.fonts.load(A.font)
    cu.align_x = "CENTER"
    cu.space_character = 1.06
    cu.resolution_u = 10
    tmp = link("tmp", cu)
    dg = bpy.context.evaluated_depsgraph_get()
    xs = [v[0] for v in tmp.bound_box]
    cu.size = WORD_W / (max(xs) - min(xs))
    cu.extrude = extrude
    cu.bevel_depth = bevel
    cu.bevel_resolution = res
    dg = bpy.context.evaluated_depsgraph_get()
    me = bpy.data.meshes.new_from_object(tmp.evaluated_get(dg))
    bpy.data.objects.remove(tmp, do_unlink=True)
    bm = bmesh.new()
    bm.from_mesh(me)
    bmesh.ops.remove_doubles(bm, verts=bm.verts, dist=1e-5)
    bmesh.ops.triangulate(bm, faces=[f for f in bm.faces if len(f.verts) > 4])
    # stand the word up: text XY -> world XZ, extrude along -Y (front face to camera)
    bmesh.ops.rotate(bm, verts=bm.verts, cent=(0, 0, 0),
                     matrix=Matrix.Rotation(math.radians(90), 3, "X"))
    mn = Vector([min(v.co[i] for v in bm.verts) for i in range(3)])
    mx = Vector([max(v.co[i] for v in bm.verts) for i in range(3)])
    c = (mn + mx) / 2
    bmesh.ops.translate(bm, verts=bm.verts, vec=-c)
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    bm.to_mesh(me)
    bm.free()
    for p in me.polygons:
        p.use_smooth = True
    try:
        me.set_sharp_from_angle(angle=math.radians(40))
    except Exception as e:
        print("sharp:", e)
    ob = link("KINEX", me)
    size = mx - mn
    print("WORD size", tuple(round(s, 3) for s in size))
    return ob, size


def haze_box(density, color=(1, 1, 1), aniso=0.55, size=(30, 40, 14), center=(0, -6, 3),
             noise=0.0):
    if A.nohaze:
        return None, None
    me = bpy.data.meshes.new("haze")
    bm = bmesh.new()
    bmesh.ops.create_cube(bm, size=1.0)
    bm.to_mesh(me)
    bm.free()
    ob = link("Haze", me)
    ob.scale = size
    ob.location = center
    m, n, l = new_mat("haze")
    out = n["Material Output"]
    n.remove(n["Principled BSDF"])
    v = n.new("ShaderNodeVolumeScatter")
    v.inputs["Color"].default_value = (*color, 1)
    v.inputs["Anisotropy"].default_value = aniso
    v.inputs["Density"].default_value = density
    if noise > 0:
        tx = n.new("ShaderNodeTexNoise")
        tx.inputs["Scale"].default_value = 0.35
        tx.inputs["Detail"].default_value = 3
        mr = n.new("ShaderNodeMapRange")
        mr.inputs["From Min"].default_value = 0.35
        mr.inputs["From Max"].default_value = 0.75
        mr.inputs["To Min"].default_value = density * (1 - noise)
        mr.inputs["To Max"].default_value = density * (1 + noise)
        l.new(tx.outputs["Fac"], mr.inputs["Value"])
        l.new(mr.outputs["Result"], v.inputs["Density"])
    l.new(v.outputs[0], out.inputs["Volume"])
    ob.data.materials.append(m)
    ob.visible_shadow = False
    HAZE.append(ob)
    return ob, v


def floor(z, mat, size=60):
    me = bpy.data.meshes.new("floor")
    bm = bmesh.new()
    bmesh.ops.create_grid(bm, x_segments=1, y_segments=1, size=size / 2)
    bm.to_mesh(me)
    bm.free()
    ob = link("Floor", me)
    ob.location = (0, 0, z)
    ob.data.materials.append(mat)
    return ob


def cyclorama(zf, mat, wall_y=7.0, radius=3.0, height=10, front=-20, width=50):
    """Floor that sweeps up into a back wall (seamless studio backdrop)."""
    prof = [(front, zf), (wall_y - radius, zf)]
    for i in range(1, 13):
        a = (math.pi / 2) * i / 12
        prof.append((wall_y - radius + radius * math.sin(a), zf + radius - radius * math.cos(a)))
    prof.append((wall_y, zf + height))
    bm = bmesh.new()
    rows = []
    for x in (-width / 2, width / 2):
        rows.append([bm.verts.new((x, y, z)) for y, z in prof])
    for i in range(len(prof) - 1):
        bm.faces.new((rows[0][i], rows[1][i], rows[1][i + 1], rows[0][i + 1]))
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    for f in bm.faces:            # normals up / toward camera
        if f.normal.z < -0.01 or f.normal.y > 0.01:
            f.normal_flip()
    me = bpy.data.meshes.new("cyc")
    bm.to_mesh(me)
    bm.free()
    for p in me.polygons:
        p.use_smooth = True
    ob = link("Cyc", me)
    ob.data.materials.append(mat)
    return ob


def env_reflection_world(sc, strength_keys, tint=(0.82, 0.86, 0.92)):
    """World seen only by glossy rays: a studio 'chrome' gradient behind the
    camera (bright top / dark horizon / bright bottom), like the CSS metal style."""
    w = sc.world
    n, l = w.node_tree.nodes, w.node_tree.links
    bg = n["Background"]
    tc = n.new("ShaderNodeTexCoord")
    sep = n.new("ShaderNodeSeparateXYZ")
    l.new(tc.outputs["Generated"], sep.inputs[0])
    cr = n.new("ShaderNodeValToRGB")         # elevation -> chrome ramp
    mz = n.new("ShaderNodeMapRange")
    mz.inputs["From Min"].default_value = -0.35
    mz.inputs["From Max"].default_value = 0.35
    l.new(sep.outputs["Z"], mz.inputs["Value"])
    l.new(mz.outputs["Result"], cr.inputs["Fac"])
    e = cr.color_ramp.elements
    e[0].position, e[0].color = 0.0, (0.02, 0.02, 0.025, 1)
    e[1].position, e[1].color = 1.0, (1.0, 1.0, 1.0, 1)
    for pos, c in [(0.30, 0.55), (0.46, 0.75), (0.5, 0.05), (0.535, 0.18), (0.62, 0.9), (0.8, 0.35)]:
        el = cr.color_ramp.elements.new(pos)
        el.color = (c, c, c, 1)
    my = n.new("ShaderNodeMapRange")         # only behind camera (y<0)
    my.inputs["From Min"].default_value = 0.1
    my.inputs["From Max"].default_value = -0.5
    l.new(sep.outputs["Y"], my.inputs["Value"])
    mul = n.new("ShaderNodeMix")
    mul.data_type = "RGBA"
    mul.blend_type = "MULTIPLY"
    mul.inputs["Factor"].default_value = 1.0
    l.new(cr.outputs["Color"], mul.inputs["A"])
    l.new(my.outputs["Result"], mul.inputs["B"])
    tintn = n.new("ShaderNodeMix")
    tintn.data_type = "RGBA"
    tintn.blend_type = "MULTIPLY"
    tintn.inputs["Factor"].default_value = 1.0
    tintn.inputs["B"].default_value = (*tint, 1)
    l.new(mul.outputs["Result"], tintn.inputs["A"])
    lp = n.new("ShaderNodeLightPath")
    gate = n.new("ShaderNodeMath")
    gate.operation = "MULTIPLY"
    l.new(lp.outputs["Is Glossy Ray"], gate.inputs[0])
    gate.inputs[1].default_value = 1.0
    l.new(gate.outputs[0], bg.inputs["Strength"])
    l.new(tintn.outputs["Result"], bg.inputs["Color"])
    key_input(gate.inputs[1], strength_keys)
    w.cycles_visibility.camera = False if hasattr(w, "cycles_visibility") else None
    return gate


HAZE = []


def no_haze(light_obj):
    """Light linking: this light does not illuminate the haze volume."""
    if not HAZE:
        return
    c = bpy.data.collections.get("NoHaze")
    if c is None:
        c = bpy.data.collections.new("NoHaze")
        for h in HAZE:
            c.objects.link(h)
        for co in c.collection_objects:
            co.light_linking.link_state = "EXCLUDE"
    light_obj.light_linking.receiver_collection = c


def softbox(name, loc, target, size, size_y, energy_keys, color=(1, 1, 1), spread=180, glossy=True):
    o = area_light(name, size, size_y, 0, color, spread)
    no_haze(o)
    o.location = loc
    orient(o, Vector(target) - Vector(loc), Vector((1, 0, 0)))
    o.visible_glossy = glossy
    key_prop(o.data, "energy", energy_keys)
    return o


# ---------------------------------------------------------------- optics
SPECTRUM = [  # (wavelength um, approx linear sRGB)
    (0.445, (0.30, 0.00, 1.00)),
    (0.475, (0.00, 0.30, 1.00)),
    (0.500, (0.00, 0.85, 0.75)),
    (0.525, (0.05, 1.00, 0.10)),
    (0.555, (0.55, 1.00, 0.00)),
    (0.580, (1.00, 0.80, 0.00)),
    (0.605, (1.00, 0.35, 0.00)),
    (0.640, (1.00, 0.02, 0.00)),
]


def spectrum_colors():
    s = [sum(c[i] for _, c in SPECTRUM) for i in range(3)]
    return [(w, tuple(c[i] / s[i] * len(SPECTRUM) / 3 for i in range(3))) for w, c in SPECTRUM]


def cauchy(nd, abbe):
    B = (nd - 1) / (abbe * (1 / 0.4861 ** 2 - 1 / 0.6563 ** 2))
    Acoef = nd - B / 0.5876 ** 2
    return lambda lam: Acoef + B / lam ** 2


def refract2(d, nrm, eta):
    cosi = -d.dot(nrm)
    k = 1 - eta * eta * (1 - cosi * cosi)
    if k < 0:
        return None
    return (eta * d + (eta * cosi - math.sqrt(k)) * nrm).normalized()


def fresnel(cosi, n1, n2):
    s = n1 / n2 * math.sqrt(max(0, 1 - cosi * cosi))
    if s >= 1:
        return 1.0
    cost = math.sqrt(1 - s * s)
    rs = ((n1 * cosi - n2 * cost) / (n1 * cosi + n2 * cost)) ** 2
    rp = ((n1 * cost - n2 * cosi) / (n1 * cost + n2 * cosi)) ** 2
    return 0.5 * (rs + rp)


def hit_edges(o, d, tri, skip=None):
    best = None
    for i in range(3):
        if i == skip:
            continue
        a, b = tri[i], tri[(i + 1) % 3]
        e = b - a
        den = d.x * (-e.y) - d.y * (-e.x)
        if abs(den) < 1e-12:
            continue
        r = a - o
        t = (r.x * (-e.y) - r.y * (-e.x)) / den
        u = (d.x * r.y - d.y * r.x) / den
        if t > 1e-6 and 0 <= u <= 1 and (best is None or t < best[0]):
            nrm = Vector((e.y, -e.x)).normalized()
            best = (t, i, nrm)
    return best


def trace_prism(o, d, tri, n):
    """2D: returns (entry point, R1, exit point, exit dir, T) or None."""
    h = hit_edges(o, d, tri)
    if not h:
        return None
    t, i, nr = h
    if nr.dot(d) > 0:
        nr = -nr
    p1 = o + d * t
    R1 = fresnel(-d.dot(nr), 1.0, n)
    d1 = refract2(d, nr, 1 / n)
    h2 = hit_edges(p1, d1, tri, skip=i)
    if not h2:
        return None
    t2, j, n2 = h2
    if n2.dot(d1) < 0:
        n2 = -n2
    p2 = p1 + d1 * t2
    d2 = refract2(d1, -n2, n)
    if d2 is None:
        return None
    R2 = fresnel(d1.dot(n2), n, 1.0)
    return p1, R1, p2, d2, (1 - R1) * (1 - R2), d - 2 * d.dot(nr) * nr


def rot2(v, a):
    c, s = math.cos(a), math.sin(a)
    return Vector((c * v.x - s * v.y, s * v.x + c * v.y))


# ================================================================ variant: PRISM
def variant_prism(sc):
    word, ws = make_word()
    zf = -ws.z / 2
    steel, b = principled("brushed_steel", **{
        "Base Color": (0.80, 0.82, 0.85, 1), "Metallic": 1.0, "Roughness": 0.2,
        "Anisotropic": 0.8})
    n, l = steel.node_tree.nodes, steel.node_tree.links
    tg = n.new("ShaderNodeTangent")
    tg.direction_type = "RADIAL"
    tg.axis = "Z"
    l.new(tg.outputs[0], b.inputs["Tangent"])
    nz = n.new("ShaderNodeTexNoise")          # brushed streaks
    tc = n.new("ShaderNodeTexCoord")
    mp = n.new("ShaderNodeMapping")
    mp.inputs["Scale"].default_value = (0.4, 60, 60)
    l.new(tc.outputs["Object"], mp.inputs[0])
    l.new(mp.outputs[0], nz.inputs["Vector"])
    nz.inputs["Scale"].default_value = 6
    bump = n.new("ShaderNodeBump")
    bump.inputs["Strength"].default_value = 0.025
    bump.inputs["Distance"].default_value = 0.002
    l.new(nz.outputs["Fac"], bump.inputs["Height"])
    l.new(bump.outputs["Normal"], b.inputs["Normal"])
    word.data.materials.append(steel)

    fl, _ = principled("floor", **{"Base Color": (0.018, 0.019, 0.021, 1), "Roughness": 0.22,
                                   "Specular IOR Level": 0.5})
    cyclorama(zf, fl, wall_y=6.0)
    haze_box(0.018, aniso=0.6)

    # --- prism (equilateral, vertical axis) ---
    ND, ABBE = 1.62, 11.0
    nfun = cauchy(ND, ABBE)
    side, H = 0.6, 1.8
    C = Vector((-3.35, -3.1))
    base = [Vector((-side / 2, -side * math.sqrt(3) / 6)), Vector((side / 2, -side * math.sqrt(3) / 6)),
            Vector((0, side * math.sqrt(3) / 3))]
    base = [Vector((v.x, -v.y)) for v in base]           # apex at -v: CCW deviation
    nc = nfun(0.555)
    i_min = math.asin(nc * math.sin(math.radians(30)))
    beta = -(i_min - math.radians(30))                   # min-deviation orientation for d=(1,0)
    tri0 = [rot2(v, -beta) for v in base]
    pr_me = bpy.data.meshes.new("prism")
    bm = bmesh.new()
    vb = [bm.verts.new((v.x, v.y, 0)) for v in tri0]
    vt = [bm.verts.new((v.x, v.y, H)) for v in tri0]
    bm.faces.new(vb[::-1])
    bm.faces.new(vt)
    for i in range(3):
        j = (i + 1) % 3
        bm.faces.new((vb[i], vb[j], vt[j], vt[i]))
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    bmesh.ops.bevel(bm, geom=list(bm.edges), offset=0.006, segments=2, affect="EDGES")
    bm.to_mesh(pr_me)
    bm.free()
    prism = link("Prism", pr_me)
    prism.location = (C.x, C.y, zf)
    gm, gb = principled("flint", **{"Base Color": (1, 1, 1, 1), "Roughness": 0.0,
                                    "Transmission Weight": 1.0, "IOR": ND,
                                    "Transmission Dispersion Abbe Number": ABBE,
                                    "Transmission Dispersion Scale": 1.0})
    prism.data.materials.append(gm)

    # trace once at phi=0 to get the central fan direction
    d0 = Vector((1, 0))
    src_d = 2.4
    res = trace_prism(C - d0 * src_d, d0, [C + v for v in tri0], nc)
    fan0 = math.atan2(res[3].y, res[3].x)
    print("PRISM deviation deg", math.degrees(fan0))

    beam_h = ws.z * 1.12
    zc = 0.0
    E_IN = 700.0
    src = area_light("BeamIn", beam_h, 0.07, E_IN, kelvin(6200), 0.35)
    refl = area_light("BeamRefl", beam_h, 0.07, 0, kelvin(6200), 0.6)
    bands = []
    cols = spectrum_colors()
    for k, (lam, col) in enumerate(cols):
        bands.append((lam, area_light("Band%d" % k, beam_h, 0.08, 0, col, 1.35)))

    # target sweep on the letters' front plane (y = -ws.y/2)
    yfront = -ws.y / 2
    def target_x(f):
        s = (f - T(0.15)) / (T(1.75) - T(0.15))
        s = smooth(max(0, min(1, s)))
        x = -4.2 + s * 6.9                              # K-left -> past E/X
        x += 0.35 * smooth((f - T(1.75)) / (T(2.5) - T(1.75)))  # slow drift at the end
        return x

    for f in range(1, NFRAMES + 1):
        exitp = C
        phi = 0.0
        for _ in range(2):
            tx = Vector((target_x(f), yfront))
            want = math.atan2(tx.y - exitp.y, tx.x - exitp.x)
            phi = want - fan0
            d = rot2(d0, phi)
            tri = [C + rot2(v, phi) for v in tri0]
            r = trace_prism(C - d * src_d, d, tri, nc)
            exitp = r[2]
        prism.rotation_euler = (0, 0, phi)
        prism.keyframe_insert("rotation_euler", frame=f)
        p_src = C - d * src_d
        src.location = (p_src.x, p_src.y, zc)
        orient(src, Vector((d.x, d.y, 0)))
        src.keyframe_insert("location", frame=f)
        src.keyframe_insert("rotation_quaternion", frame=f)
        on = ramp(f, T(0.0), T(0.22))
        key_prop(src.data, "energy", [(f, E_IN * on)])
        p1, R1, _, _, _, dr = r
        refl.location = (p1.x + dr.x * 0.02, p1.y + dr.y * 0.02, zc)
        orient(refl, Vector((dr.x, dr.y, 0)))
        refl.keyframe_insert("location", frame=f)
        refl.keyframe_insert("rotation_quaternion", frame=f)
        key_prop(refl.data, "energy", [(f, E_IN * R1 * on * 0.12)])
        for lam, bo in bands:
            rr = trace_prism(C - d * src_d, d, tri, nfun(lam))
            if rr is None:
                key_prop(bo.data, "energy", [(f, 0.0)])
                continue
            _, _, p2, d2, Tt, _ = rr
            bo.location = (p2.x + d2.x * 0.03, p2.y + d2.y * 0.03, zc)
            orient(bo, Vector((d2.x, d2.y, 0)))
            bo.keyframe_insert("location", frame=f)
            bo.keyframe_insert("rotation_quaternion", frame=f)
            key_prop(bo.data, "energy", [(f, E_IN * Tt * on / len(bands) * 1.6)])
        if f in (1, 60, 120, 192, 240, 300):
            print("f", f, "phi", round(math.degrees(phi), 1), "exit", tuple(round(v, 2) for v in exitp))

    # readability: chrome-style reflections + soft key, fully in by 1.6 s
    env_reflection_world(sc, [(1, 0.0), (T(0.7), 0.0), (T(1.6), 0.9), (NFRAMES, 1.0)])
    softbox("Key", (1.5, -7, 6), (0, 0, 0), 6, 2, [(1, 0), (T(0.7), 0), (T(1.6), 90), (NFRAMES, 100)],
            color=kelvin(7000), glossy=False)
    softbox("Rim", (0, 5, 4), (0, 0, 0.3), 8, 1, [(1, 0), (T(0.8), 0), (T(1.6), 120), (NFRAMES, 120)],
            color=(0.55, 0.72, 1.0))


# ================================================================ variant: GLASS
def variant_glass(sc):
    word, ws = make_word(extrude=0.30, bevel=0.05, res=4)
    zf = -ws.z / 2
    gm, gb = principled("glass", **{"Base Color": (0.97, 0.99, 1.0, 1), "Roughness": 0.0,
                                    "Transmission Weight": 1.0, "IOR": 1.52,
                                    "Transmission Dispersion Abbe Number": 50.0,
                                    "Transmission Dispersion Scale": 1.0})
    word.data.materials.append(gm)
    word.cycles.is_caustics_caster = not A.nomnee
    fl, fb = principled("cyc", **{"Base Color": (0.07, 0.072, 0.078, 1), "Roughness": 0.35,
                                  "Specular IOR Level": 0.35})
    cyc = cyclorama(zf, fl, wall_y=5.0, radius=3.5)
    cyc.cycles.is_caustics_receiver = True
    # glow band on the backdrop for the glass to refract
    band = bpy.data.meshes.new("band")
    bm = bmesh.new()
    bmesh.ops.create_grid(bm, x_segments=1, y_segments=1, size=1)
    bm.to_mesh(band)
    bm.free()
    bo = link("GlowBand", band)
    bo.location = (0, 3.0, zf + 0.62)
    bo.rotation_euler = (math.radians(90), 0, 0)
    bo.scale = (5.2, 0.035, 1)
    em, en, el = new_mat("glow")
    en.remove(en["Principled BSDF"])
    e = en.new("ShaderNodeEmission")
    e.inputs["Color"].default_value = (0.47, 0.70, 1.0, 1)
    grad = en.new("ShaderNodeTexGradient")
    grad.gradient_type = "SPHERICAL"
    tc = en.new("ShaderNodeTexCoord")
    mp = en.new("ShaderNodeMapping")
    mp.inputs["Scale"].default_value = (0.5, 0.5, 1)
    el.new(tc.outputs["Generated"], mp.inputs[0])
    mp.inputs["Location"].default_value = (0.5, 0.5, 0)
    l = el
    sub = en.new("ShaderNodeVectorMath")
    sub.operation = "SUBTRACT"
    sub.inputs[1].default_value = (0.5, 0.5, 0)
    l.new(tc.outputs["Generated"], sub.inputs[0])
    mul = en.new("ShaderNodeVectorMath")
    mul.operation = "MULTIPLY"
    mul.inputs[1].default_value = (2.0, 2.0, 0)
    l.new(sub.outputs[0], mul.inputs[0])
    l.new(mul.outputs[0], grad.inputs["Vector"])
    pw = en.new("ShaderNodeMath")
    pw.operation = "POWER"
    pw.inputs[1].default_value = 3.0
    l.new(grad.outputs["Fac"], pw.inputs[0])
    st = en.new("ShaderNodeMath")
    st.operation = "MULTIPLY"
    l.new(pw.outputs[0], st.inputs[0])
    l.new(st.outputs[0], e.inputs["Strength"])
    tr = en.new("ShaderNodeBsdfTransparent")
    add = en.new("ShaderNodeAddShader")
    l.new(e.outputs[0], add.inputs[0])
    l.new(tr.outputs[0], add.inputs[1])
    l.new(add.outputs[0], en["Material Output"].inputs["Surface"])
    key_input(st.inputs[1], [(1, 0.0), (T(0.5), 2.0), (T(1.5), 22.0), (NFRAMES, 25.0)])
    bo.data.materials.append(em)
    bo.visible_shadow = False

    # moving caustic light: small warm spot behind/above the word, sweeping L->R
    sp = bpy.data.lights.new("Sweep", "SPOT")
    sp.shadow_soft_size = 0.02
    sp.spot_size = math.radians(58)
    sp.spot_blend = 0.4
    sp.color = kelvin(5200)
    try:
        sp.cycles.is_caustics_light = True
    except Exception as ex:
        print("caustics light flag:", ex)
    so = link("Sweep", sp)
    for f in range(1, NFRAMES + 1, 2):
        s = smooth((f - 1) / (NFRAMES - 1) * 1.15)
        x = -5.5 + 8.0 * s
        so.location = (x, 2.6, zf + 2.5)
        orient(so, Vector((0.35 * x, -0.6, zf + 0.75)) - Vector((x, 2.6, zf + 2.5)))
        so.keyframe_insert("location", frame=f)
        so.keyframe_insert("rotation_quaternion", frame=f)
    key_prop(sp, "energy", [(1, 0), (T(0.25), 320), (NFRAMES, 320)])

    # edge definition: strips seen in the bevels, in by 1.6 s
    softbox("TopStrip", (0, -3.5, zf + 5.5), (0, 0, zf + ws.z), 10, 0.5,
            [(1, 0), (T(0.6), 0), (T(1.6), 90), (NFRAMES, 100)], color=(0.85, 0.92, 1.0))
    softbox("SideL", (-9, -2, zf + 1.5), (0, 0, 0), 0.6, 3,
            [(1, 0), (T(0.8), 0), (T(1.6), 120), (NFRAMES, 120)], color=(0.6, 0.78, 1.0))
    env_reflection_world(sc, [(1, 0.0), (T(0.7), 0.0), (T(1.6), 0.25), (NFRAMES, 0.25)])
    # soft wash on the backdrop: gives the glass a gradient to refract
    softbox("WallWash", (0, 0.5, zf + 6.0), (0, 5.5, zf + 1.2), 6, 3,
            [(1, 0), (T(0.4), 0), (T(1.5), 260), (NFRAMES, 280)], color=(0.55, 0.7, 1.0), glossy=False)


# ================================================================ variant: MIRROR
def variant_mirror(sc):
    word, ws = make_word()
    zf = -ws.z / 2
    chrome, cb = principled("chrome", **{"Base Color": (0.93, 0.94, 0.96, 1), "Metallic": 1.0,
                                         "Roughness": 0.14})
    word.data.materials.append(chrome)
    fl, _ = principled("floor", **{"Base Color": (0.015, 0.015, 0.017, 1), "Roughness": 0.18})
    cyclorama(zf, fl, wall_y=6.5)
    haze_box(0.03, aniso=0.55, noise=0.0)

    def mirror_disc(name, r, rough=0.0):
        me = bpy.data.meshes.new(name)
        bm = bmesh.new()
        bmesh.ops.create_circle(bm, cap_ends=True, radius=r, segments=48)
        geom = bmesh.ops.extrude_face_region(bm, geom=list(bm.faces))
        bmesh.ops.translate(bm, verts=[g for g in geom["geom"] if isinstance(g, bmesh.types.BMVert)],
                            vec=(0, 0, -0.03))
        bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
        bm.to_mesh(me)
        bm.free()
        ob = link(name, me)
        mm, _ = principled(name + "_m", **{"Base Color": (0.95, 0.95, 0.96, 1), "Metallic": 1.0,
                                           "Roughness": rough})
        ob.data.materials.append(mm)
        return ob

    E = 24.0
    rb = 0.035
    d0 = Vector((-0.28, 0.12, -0.95)).normalized()          # beam from upper right/back
    P1 = Vector((3.05, -3.6, 1.55))                           # flat mirror (upper right)
    P2 = Vector((-2.55, -5.4, 1.05))                          # convex mirror (left front)
    src = area_light("BeamIn", rb * 2, rb * 2, E, kelvin(5600), 0.3, shape="DISK")
    src.location = P1 - d0 * 7.0
    orient(src, d0)
    d1 = (P2 - P1).normalized()
    n1 = (d1 - d0).normalized()
    m1 = mirror_disc("Mirror1", 0.22)
    m1.location = P1
    m1.rotation_mode = "QUATERNION"
    m1.rotation_quaternion = n1.to_track_quat("Z", "Y")
    b1 = area_light("Beam1", rb * 2, rb * 2, 0, kelvin(5600), 0.3, shape="DISK")
    b1.location = P1 + d1 * 0.03
    orient(b1, d1)
    m2 = mirror_disc("Mirror2", 0.26)
    m2.location = P2
    m2.rotation_mode = "QUATERNION"
    cone = bpy.data.lights.new("Cone", "SPOT")
    cone.shadow_soft_size = 0.004
    cone.color = kelvin(5600)
    cone.spot_blend = 0.35
    co = link("Cone", cone)
    half_end = math.radians(24)
    for f in range(1, NFRAMES + 1):
        s = ramp(f, T(0.35), T(1.55))
        # aim of the reflected axis: from floor in front of K, up onto the word centre
        tgt = Vector((-3.4 + 3.6 * s + 0.25 * ramp(f, T(1.55), T(2.5)), -ws.y / 2, zf + 0.05 + (0.05 - zf) * s))
        d2 = (tgt - P2).normalized()
        n2 = (d2 - d1).normalized()
        m2.rotation_quaternion = n2.to_track_quat("Z", "Y")
        m2.keyframe_insert("rotation_quaternion", frame=f)
        # convex mirror: the beam leaves as a cone from the virtual focus behind it
        half = math.radians(4) + (half_end - math.radians(4)) * s
        fdist = rb / math.tan(half)
        co.location = P2 + d2 * 0.06   # just in front of the mirror (apex offset ~f, negligible)
        orient(co, d2)
        co.keyframe_insert("location", frame=f)
        co.keyframe_insert("rotation_quaternion", frame=f)
        cone.spot_size = 2 * half
        cone.keyframe_insert("spot_size", frame=f)
        solid = 2 * math.pi * (1 - math.cos(half))
        on2 = ramp(f, T(0.3), T(0.42))
        cone.energy = E * 0.9 * 0.9 * 4 * math.pi / solid * 3.0 * on2
        cone.keyframe_insert("energy", frame=f)
    on = [(1, 0), (T(0.12), E)]
    key_prop(src.data, "energy", on)
    key_prop(b1.data, "energy", [(1, 0), (T(0.15), 0), (T(0.3), E * 0.9)])
    env_reflection_world(sc, [(1, 0.0), (T(0.7), 0.0), (T(1.6), 0.8), (NFRAMES, 0.85)],
                         tint=(0.9, 0.92, 0.96))
    softbox("Rim", (0, 5, 4), (0, 0, 0.3), 8, 1, [(1, 0), (T(0.8), 0), (T(1.6), 250), (NFRAMES, 250)],
            color=(1.0, 0.85, 0.7))


# ---------------------------------------------------------------- main
sc = setup_scene()
camera(sc)
{"prism": variant_prism, "glass": variant_glass, "mirror": variant_mirror}[A.variant](sc)
for o in bpy.data.objects:
    if o.animation_data and o.animation_data.action:
        pass
print("OBJECTS", len(bpy.data.objects), "LIGHTS", len([o for o in bpy.data.objects if o.type == "LIGHT"]))
os.makedirs(OUT, exist_ok=True)
if A.anim:
    sc.frame_start, sc.frame_end = A.start, A.end
    sc.render.filepath = os.path.join(OUT, "f_")
    bpy.ops.render.render(animation=True)
else:
    sc.frame_set(A.frame)
    sc.render.filepath = os.path.join(OUT, "test_%04d.png" % A.frame)
    sc.render.use_overwrite = True
    import time
    t0 = time.time()
    bpy.ops.render.render(write_still=True)
    print("RENDER_TIME %.2f s" % (time.time() - t0))
