"""Output-resolution scene regressions; requires a desktop and Pillow.

flock /tmp/lwe-render-fix-build.lock python3 \
    src/WallpaperEngine/Testing/test_scene_resolution.py build/output/linux-wallpaperengine
Use --artifacts /tmp/name to retain scenes, captures, socket replies and logs.
"""
import argparse
import json
import os
from pathlib import Path
import re
import signal
import socket
import subprocess
import tempfile
import time

from PIL import Image


VERTEX = """
uniform mat4 g_ModelViewProjectionMatrix;
attribute vec3 a_Position;
attribute vec2 a_TexCoord;
varying vec2 v_TexCoord;
void main() {
    gl_Position = mul(vec4(a_Position, 1.0), g_ModelViewProjectionMatrix);
    v_TexCoord = a_TexCoord;
}
"""
FRAGMENT = """
uniform sampler2D g_Texture0;
uniform vec3 g_Color;
varying vec2 v_TexCoord;
void main() { gl_FragColor = texSample2D(g_Texture0, v_TexCoord) * vec4(g_Color, 1.0); }
"""
IDENTITY = """
uniform sampler2D g_Texture0;
uniform vec4 g_Texture0Resolution;
varying vec2 v_TexCoord;
void main() {
    bool sourceSize = all(equal(g_Texture0Resolution, vec4(8.0)));
    gl_FragColor = sourceSize ? texSample2D(g_Texture0, v_TexCoord) : vec4(1, 0, 1, 1);
}
"""
COMPOSITION_SOURCE = """
uniform sampler2D g_Texture0;
uniform vec4 g_Texture0Resolution;
varying vec2 v_TexCoord;
void main() {
    bool authoredSize = all(equal(g_Texture0Resolution.xy, vec2(640.0, 360.0)));
    vec3 source = texSample2D(g_Texture0, v_TexCoord).rgb;
    gl_FragColor = vec4(authoredSize ? source : vec3(1, 0, 1), 1.0);
}
"""
COMPOSITION_TERMINAL = """
uniform sampler2D g_Texture0;
uniform vec4 g_Texture0Resolution;
varying vec2 v_TexCoord;
void main() {
    bool authoredInput = all(equal(g_Texture0Resolution.xy, vec2(640.0, 360.0)));
    bool scenePixel = gl_FragCoord.x < 320.0;
    vec3 source = texSample2D(g_Texture0, v_TexCoord).rgb;
    gl_FragColor = vec4(authoredInput && scenePixel ? source.gbr : vec3(1, 1, 0), 1.0);
}
"""
RED, BLUE, GREEN, BLACK = (255, 0, 0), (0, 0, 255), (0, 255, 0), (0, 0, 0)


def write_json(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value))


def layer(identifier, origin, size, **extra):
    return dict(id=identifier, name=f"probe {identifier}", image=f"models/{identifier}.json",
                origin=origin, size=size, **extra)


def render(engine, root, mode, objects, textures, effect=False, check_source_size=True, direct_fullscreen=False,
           canvas=(64, 40), extra_args=(), depth_layers=(), effect_target=None, particle_child_depth=None):
    root.mkdir(parents=True)
    write_json(root / "project.json", {"title": "Scene resolution regression", "type": "scene",
                                       "file": "scene.json"})
    write_json(root / "scene.json", {
        "camera": {"eye": "0 0 1", "center": "0 0 0", "up": "0 1 0"},
        "general": {"orthogonalprojection": {"width": canvas[0], "height": canvas[1]},
                    "clearcolor": "0 0 0", "clearenabled": True, "bloom": False},
        "objects": objects,
    })
    (root / "shaders").mkdir()
    vertex, fragment = VERTEX, FRAGMENT
    if direct_fullscreen:
        vertex = VERTEX.replace("mul(vec4(a_Position, 1.0), g_ModelViewProjectionMatrix)", "vec4(a_Position, 1.0)")
        fragment = """
varying vec2 v_TexCoord;
void main() { gl_FragColor = vec4(v_TexCoord, 0.0, 1.0); }
"""
    (root / "shaders/probe.vert").write_text(vertex)
    (root / "shaders/probe.frag").write_text(fragment)
    (root / "materials").mkdir()
    for identifier, texture in textures.items():
        source_name = texture if isinstance(texture, str) else str(identifier)
        model = {"material": f"materials/{identifier}.json"}
        if not isinstance(texture, str):
            model.update(width=texture.width, height=texture.height)
            texture.save(root / f"materials/{identifier}.png")
            write_json(root / f"materials/{identifier}.tex-json", {
                "format": "rgba8888", "nointerpolation": True, "nomip": True, "clampuvs": True})
        if direct_fullscreen:
            model["fullscreen"] = True
        write_json(root / f"models/{identifier}.json", model)
        depth = "enabled" if identifier in depth_layers else "disabled"
        write_json(root / f"materials/{identifier}.json", {"passes": [{
            "shader": "probe", "textures": [source_name], "blending": "normal",
            "cullmode": "nocull", "depthtest": depth, "depthwrite": depth}]})
    if effect in ("precise_blur", "blur_tint", "custom_tint"):
        shader = "effects/blur_precise_gaussian"
        target = "_rt_FullCompoBuffer1"
        (root / "shaders/effects").mkdir()
        (root / f"shaders/{shader}.vert").write_text(
            '// [COMBO] {"combo":"VERTICAL","default":0}\n'
            'uniform vec2 g_Scale; // {"material":"scale","default":"1 1"}\n' +
            VERTEX.replace("v_TexCoord = a_TexCoord;", "v_TexCoord = a_TexCoord * g_Scale;"))
        (root / f"shaders/{shader}.frag").write_text("""
uniform sampler2D g_Texture0;
uniform sampler2D g_Texture1;
varying vec2 v_TexCoord;
void main() {
#if VERTICAL
    float band = step(0.5, frac(v_TexCoord.x * 12.0));
    // Probe both inputs away from the texture border.
    float previousGreen = texSample2D(g_Texture1, vec2(0.5)).g;
    float horizontalBlue = texSample2D(g_Texture0, vec2(0.5)).b;
    gl_FragColor = vec4(band, previousGreen, horizontalBlue, 1.0);
#else
    gl_FragColor = vec4(0, 0, 1, 1);
#endif
}
""")
        write_json(root / "effects/identity/effect.json", {
            "passes": [{"material": "materials/blur_x.json", "target": target},
                       {"material": "materials/blur_y.json",
                        "bind": [{"name": target, "index": 0}, {"name": "previous", "index": 1}]}],
            "fbos": [{"name": target, "format": "rgba_backbuffer"}],
        })
        for name, combos in (("blur_x", {}), ("blur_y", {"VERTICAL": 1})):
            write_json(root / f"materials/{name}.json", {"passes": [{
                "shader": shader, "combos": combos, "blending": "normal", "cullmode": "nocull",
                "depthtest": "disabled", "depthwrite": "disabled"}]})
        if effect in ("blur_tint", "custom_tint"):
            (root / "shaders/effects/tint.vert").write_text(VERTEX)
            tint = """
uniform sampler2D g_Texture0;
uniform float g_BlendAlpha; // {"material":"alpha","default":1}
uniform vec3 g_TintColor; // {"material":"color","default":"1 1 1"}
varying vec2 v_TexCoord;
void main() {
    float band = step(0.5, frac(v_TexCoord.x * 12.0));
    vec2 blur = texSample2D(g_Texture0, vec2(0.5)).gb;
    gl_FragColor = vec4(g_TintColor * vec3(band, blur), g_BlendAlpha);
}
"""
            if effect == "custom_tint":
                tint = tint.replace('"material":"alpha"', '"material":"custom"')
            (root / "shaders/effects/tint.frag").write_text(tint)
            write_json(root / "effects/tint/effect.json", {"passes": [{"material": "materials/tint.json"}]})
            write_json(root / "materials/tint.json", {"passes": [{
                "shader": "effects/tint", "blending": "normal", "cullmode": "nocull",
                "depthtest": "disabled", "depthwrite": "disabled"}]})
    elif effect:
        shader = "identity" if check_source_size else "passthrough"
        if effect in ("water_edges", "water_clock", "water_clock_override", "waves", "sway", "custom_waves",
                      "blended_waves", "clouds", "custom_clouds"):
            shader = "effects/waterripple"
            (root / "shaders/effects").mkdir()
            vertex = VERTEX
            fragment = """
varying vec2 v_TexCoord;
void main() {
    float band = step(0.5, frac(v_TexCoord.x * 12.0));
    gl_FragColor = vec4(band, band, band, 1.0);
}
"""
            if effect in ("water_clock", "water_clock_override"):
                vertex = VERTEX.replace(
                    "void main() {", """
uniform vec4 g_Texture0Resolution;
uniform float g_AnimationSpeed; // {"material":"speed","default":0.17}
void main() {""").replace("v_TexCoord = a_TexCoord;", """
    float g_Time = g_Texture0Resolution.x + 431983.5;
    vec2 coordsRotated = vec2(0.0, 0.0);
    vec2 coordsRotated2 = vec2(0.0, 0.0);
    vec4 v_TexCoordRipple;
    vec2 scroll = vec2(0.0);
    v_TexCoordRipple.xy = coordsRotated + g_Time * g_AnimationSpeed * g_AnimationSpeed + scroll;
    v_TexCoordRipple.zw = coordsRotated2 - g_Time * g_AnimationSpeed * g_AnimationSpeed + scroll;
    v_TexCoord = 2.0 * frac(v_TexCoordRipple.xz * 512.0);""")
                fragment = """
varying vec2 v_TexCoord;
void main() { gl_FragColor = vec4(v_TexCoord, 0.0, 1.0); }
"""
                if effect == "water_clock_override":
                    vertex = vertex.replace("vec4 v_TexCoordRipple;", "float g_AnimationSpeed2 = g_AnimationSpeed; vec4 v_TexCoordRipple;")
                    vertex = vertex.replace("g_AnimationSpeed + scroll;", "g_AnimationSpeed2 + scroll;")
                    fragment = fragment.replace("v_TexCoord, 0.0", "v_TexCoord, 1.0")
            if effect in ("waves", "custom_waves", "blended_waves"):
                shader = "effects/waterwaves"
                if effect != "custom_waves":
                    fragment = 'uniform float g_Perspective; // {"material":"perspective","default":0}\n' + fragment
            elif effect == "sway":
                shader = "effects/foliagesway"
                fragment = ('uniform vec2 g_Friction; // {"material":"friction","default":"1 1"}\n'
                            'uniform float g_Strength; // {"material":"strengthuv","default":1}\n' + fragment)
            elif effect in ("clouds", "custom_clouds"):
                shader = "effects/clouds"
                fragment = 'uniform float g_CloudThreshold; // {"material":"threshold","default":0}\n' + fragment
                if effect == "clouds":
                    fragment = 'uniform float g_CloudFeather; // {"material":"feather","default":0.5}\n' + fragment
            (root / f"shaders/{shader}.vert").write_text(vertex)
            (root / f"shaders/{shader}.frag").write_text(fragment)
        else:
            (root / "shaders/identity.vert").write_text(VERTEX)
            (root / "shaders/identity.frag").write_text(
                COMPOSITION_SOURCE if effect == "composition_chain" else IDENTITY)
        shaders = {"identity": shader}
        if effect == "composition_chain":
            (root / "shaders/composition_terminal.vert").write_text(VERTEX)
            (root / "shaders/composition_terminal.frag").write_text(COMPOSITION_TERMINAL)
            shaders["composition_terminal"] = "composition_terminal"
        for name, shader in shaders.items():
            effect_pass = {"material": f"materials/{name}.json"}
            if effect_target is not None:
                effect_pass["target"] = effect_target
            write_json(root / f"effects/{name}/effect.json", {"passes": [effect_pass]})
            write_json(root / f"materials/{name}.json", {"passes": [{
                "shader": shader, "combos": {"TRANSFORM": 1},
                "blending": "additive" if effect == "blended_waves" else "normal", "cullmode": "nocull",
                "depthtest": "disabled", "depthwrite": "disabled"}]})

    if particle_child_depth is not None:
        for name, depth in (("particle_root", "disabled"),
                            ("particle_child", "enabled" if particle_child_depth else "disabled")):
            write_json(root / f"materials/{name}.json", {"passes": [{
                "shader": "genericparticle", "textures": ["util/white"], "blending": "additive",
                "cullmode": "nocull", "depthtest": depth, "depthwrite": "disabled"}]})
        write_json(root / "particles/root.json", {
            "maxcount": 1, "material": "materials/particle_root.json",
            "children": [{"type": "static", "name": "particles/child.json"}]})
        write_json(root / "particles/child.json", {
            "maxcount": 1, "material": "materials/particle_child.json",
            "emitter": [{"name": "sphererandom", "rate": 0, "instantaneous": 1,
                         "distancemin": 0, "distancemax": 0}],
            "initializer": [{"name": "lifetimerandom", "min": 20, "max": 20},
                            {"name": "sizerandom", "min": 40, "max": 40}],
            "renderer": [{"name": "sprite"}]})

    capture, control = root / "result.png", root / "control.sock"
    env = dict(os.environ, WPE_LOG_FILE=str(root / "engine.log"), WPE_CONTROL_SOCKET=str(control))
    with (root / "output.log").open("w") as log:
        process = subprocess.Popen([
            str(engine), "--window", "100x100x320x180", "--scaling", mode, "--clamp", "border",
            "--fps", "15", "--volume", "0", "--screenshot", str(capture),
            "--screenshot-delay", "30", *extra_args, str(root)], env=env, stdout=log,
            stderr=subprocess.STDOUT, start_new_session=True)
        try:
            deadline = time.monotonic() + 30
            while not capture.exists() and process.poll() is None and time.monotonic() < deadline:
                time.sleep(0.1)
            assert capture.exists(), (root / "output.log").read_text()
            with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as client:
                client.settimeout(3)
                client.connect(str(control))
                client.sendall(b"fbostats\n")
                chunks = []
                while chunk := client.recv(65536):
                    chunks.append(chunk)
            stats = b"".join(chunks).decode()
            (root / "fbostats.txt").write_text(stats)
            with Image.open(capture) as image:
                result = image.convert("RGB")
        finally:
            if process.poll() is None:
                os.killpg(process.pid, signal.SIGINT)
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    os.killpg(process.pid, signal.SIGKILL)
                    process.wait()
    return result, stats


def run(engine, root):
    failures = []

    def check(name, actual, expected):
        passed = actual == expected
        print(f"{'PASS' if passed else 'FAIL'} {name}: {actual!r} (expected {expected!r})", flush=True)
        if not passed:
            failures.append(name)

    # Literal border/interior markers catch double cropping and lost fit margins.
    framed = Image.new("RGB", (64, 40), GREEN)
    for y in (0, 1, 38, 39):
        for x in range(64):
            framed.putpixel((x, y), RED)
    for mode, samples in {
        "fill": [((160, 2), GREEN), ((2, 90), GREEN)],
        "fit": [((8, 90), BLACK), ((20, 90), GREEN), ((160, 2), RED)],
        "stretch": [((2, 90), GREEN), ((160, 2), RED)],
    }.items():
        image, stats = render(engine, root / mode, mode,
                              [layer(1, "32 20 0", "64 40")], {1: framed})
        match = re.search(r"(?:^|[ ;])_rt_FullFrameBuffer@(\d+)x(\d+)x", stats)
        dimensions = tuple(map(int, match.groups())) if match else stats
        check(f"{mode}: main FBO uses output pixels", dimensions, (320, 180))
        for point, expected in samples:
            check(f"{mode}: framing at {point}", image.getpixel(point), expected)

    # Fullscreen stack effects and isolated composition subtrees use scene
    # pixels, unlike the ordinary 8x8 source-image effect checked below.
    for composition, mode in ((False, "stretch"), (True, "stretch"), (True, "fill"), (True, "fit")):
        name = f"composition-{mode}" if composition else "fullscreen"
        parent = {"id": 10, "name": name, "origin": "32 20 0", "size": "64 40",
                  "image": "models/util/composelayer.json" if composition
                  else "models/util/fullscreenlayer.json",
                  "effects": [{"id": 11, "file": "effects/identity/effect.json"}]}
        background = layer(1, "0 0 0" if composition else "32 20 0", "64 40")
        if composition:
            # Implicit composition captures still follow output resolution.
            parent.pop("size")
            background["parent"] = 10
        image, stats = render(engine, root / name, mode, [background, parent],
                              {1: framed}, effect=True, check_source_size=False)
        targets = ["_rt_imageLayerComposite_10_a", "_rt_imageLayerComposite_10_b"]
        if composition:
            targets.append("_rt_compositionLayer_10")
        for target in targets:
            match = re.search(re.escape(target) + r"@(\d+)x(\d+)x", stats)
            dimensions = tuple(map(int, match.groups())) if match else stats
            check(f"{name}: {target} uses scene pixels", dimensions, (320, 180))
        check(f"{name}: identity retains center and border",
              [image.getpixel((160, 90)), image.getpixel((160, 2))],
              [GREEN, GREEN if mode == "fill" else RED])
        if mode == "fit":
            check("composition-fit: identity retains fit margin", image.getpixel((8, 90)), BLACK)

    # A childless water pass evaluates discontinuities at final scene pixels.
    # Rendering 12 periods into a 16-pixel local target loses the bands.
    water = {"id": 10, "name": "water", "image": "models/util/composelayer.json", "origin": "32 20 0",
             "size": "16 16", "scale": "3 1 1", "copybackground": True,
             "effects": [{"id": 11, "file": "effects/identity/effect.json"}]}
    for effect in ("water_edges", "waves", "sway", "custom_waves", "blended_waves",
                   "clouds", "custom_clouds", "precise_blur"):
        name = "childless-water" if effect == "water_edges" else f"childless-{effect}"
        layers, sources = [water], {}
        if effect == "precise_blur":
            layers.insert(0, layer(1, "32 20 0", "64 40"))
            sources[1] = Image.new("RGB", (8, 8), GREEN)
        image, _ = render(engine, root / name, "stretch", layers, sources, effect=effect)
        scan = [image.getpixel((x, 90))[0] for x in range(40, 280)]
        if effect in ("custom_waves", "blended_waves", "custom_clouds"):
            check(f"{effect} keeps the filtered local target", len(set(scan)) > 2, True)
        else:
            check(f"{effect} retains foreground bands at scene pixels",
                  (set(scan), sum(a != b for a, b in zip(scan, scan[1:]))), ({0, 255}, 23))
        if effect == "precise_blur":
            check("vertical blur reads both the horizontal target and the background",
                  {image.getpixel((x, 90))[1:] for x in range(40, 280)}, {(255, 255)})

    # A static parent changes the blur's placement, not its final sampling resolution.
    image, _ = render(engine, root / "parented-blur", "stretch",
                      [layer(1, "32 20 0", "64 40"), dict(water, parent=1, origin="0 0 0")],
                      {1: Image.new("RGB", (8, 8), GREEN)}, effect="precise_blur")
    scan = [image.getpixel((x, 90)) for x in range(40, 280)]
    check("parented vertical blur retains bands at scene pixels",
          (set(scan), sum(a != b for a, b in zip(scan, scan[1:]))), ({(0, 255, 255), (255, 255, 255)}, 23))

    # A parented layer with optional effects keeps the two blur draws local.
    # Tint draws the red bands on the scene while sampling both blur inputs.
    visible = {"value": True, "script": "export function update(value) { return value; }"}
    tinted = dict(water, parent=1, origin="0 0 0", effects=[
        {"id": 11, "file": "effects/identity/effect.json", "visible": visible},
        {"id": 12, "file": "effects/tint/effect.json", "visible": visible},
    ])
    for effect in ("blur_tint", "custom_tint"):
        image, _ = render(engine, root / effect, "stretch", [layer(1, "32 20 0", "64 40"), tinted],
                          {1: Image.new("RGB", (8, 8), GREEN)}, effect=effect)
        scan = [image.getpixel((x, 90)) for x in range(40, 280)]
        if effect == "blur_tint":
            check("parented tint samples the local blur at scene pixels",
                  (set(scan), sum(a != b for a, b in zip(scan, scan[1:]))), ({(0, 255, 255), (255, 255, 255)}, 23))
        else:
            check("custom tint retains the local presentation", len(set(scan)) > 2, True)

    # Turning tint off leaves the blur on the original low-resolution layer.
    tinted["effects"][1]["visible"] = {"value": True, "script": "export function update() { return false; }"}
    image, _ = render(engine, root / "disabled-tint", "stretch", [layer(1, "32 20 0", "64 40"), tinted],
                      {1: Image.new("RGB", (8, 8), GREEN)}, effect="blur_tint")
    check("disabling tint preserves the local blur", len({image.getpixel((x, 90)) for x in range(40, 280)}) > 2, True)

    # At 431999.5 seconds the recovered DXBC speed-square product has bit 0
    # set in 12484.7861328125; the left-associated product rounds one ULP lower.
    image, _ = render(engine, root / "childless-water-clock", "stretch", [water], {}, effect="water_clock")
    check("ripple retains positive and negative long-clock phases", image.getpixel((160, 90)), (255, 255, 0))

    image, _ = render(engine, root / "childless-water-clock-override", "stretch", [water], {}, effect="water_clock_override")
    check("ripple leaves the custom speed identifier intact", image.getpixel((160, 90)), (0, 0, 255))

    # Explicit full-canvas groups can preserve source detail before minification.
    parent = {"id": 10, "name": "authored composition", "origin": "320 180 0", "size": "640 360",
              "image": "models/util/composelayer.json",
              "effects": [{"id": 11, "file": "effects/identity/effect.json"}]}
    child = layer(1, "0 0 0", "640 360", parent=10)
    for scale, expected in (("1", (640, 360)), ("0.5", (320, 180))):
        image, stats = render(engine, root / f"authored-composition-{scale}", "stretch",
                              [child, parent], {1: framed}, effect=True, check_source_size=False,
                              canvas=(640, 360), extra_args=("--render-scale", scale))
        match = re.search(r"_rt_compositionScratch_[^@]+@(\d+)x(\d+)x", stats)
        dimensions = tuple(map(int, match.groups())) if match else stats
        check(f"authored composition capture at {scale} render scale", dimensions, expected)
        check(f"authored composition retains center color at {scale} render scale",
              image.getpixel((160, 90)), GREEN)

    # Both effects read 640x360 textures, while the terminal effect draws at
    # 320x180. The channel swap exposes both the child and the copied background.
    parent = {"id": 10, "name": "authored composition chain", "origin": "320 180 0", "size": "640 360",
              "image": "models/util/composelayer.json", "effects": [
                  {"id": 11, "file": "effects/identity/effect.json"},
                  {"id": 12, "file": "effects/composition_terminal/effect.json"},
              ]}
    background = layer(1, "320 180 0", "640 360")
    child = layer(2, "0 0 0", "160 160", parent=10)
    sibling = {"id": 20, "name": "first composition", "origin": "100 180 0", "size": "120 120",
               "image": "models/util/composelayer.json", "copybackground": False}
    sibling_child = layer(3, "0 0 0", "120 120", parent=20)
    particle = {"id": 4, "name": "static particle root", "origin": "200 0 0",
                "particle": "particles/root.json", "parent": 10}
    composition_args = ("--render-scale", "1", "--msaa", "off")
    image, stats = render(engine, root / "authored-composition-chain", "stretch",
                          [background, sibling, sibling_child, parent, child, particle],
                          {1: Image.new("RGB", (8, 8), BLUE), 2: Image.new("RGB", (8, 8), RED),
                           3: Image.new("RGB", (8, 8), GREEN)},
                          effect="composition_chain", canvas=(640, 360), extra_args=composition_args,
                          particle_child_depth=False)
    check("the earlier sibling occupies a 120x120 composition scratch target",
          bool(re.search(r"_rt_compositionScratch_[^@;]+@120x120x", stats)), True)
    check("authored composition effects retain the child and copied background at scene pixels",
          [image.getpixel((160, 90)), image.getpixel((240, 90))], [BLUE, GREEN])
    check("authored composition effects sample the earlier sibling",
          image.getpixel((50, 90)), RED)
    check("the depth-disabled static particle child contributes to the effect input",
          min(image.getpixel((260, 90))) > 240, True)

    # Depth in a descendant particle material must retain scene-space capture.
    image, stats = render(engine, root / "composition-particle-depth", "stretch",
                          [dict(parent, effects=[]), particle], {}, canvas=(640, 360),
                          extra_args=composition_args, particle_child_depth=True)
    check("a depth-tested static particle keeps the depth-capable composition target",
          "_rt_compositionScratch_" in stats, False)
    check("the depth-tested static particle is visible", min(image.getpixel((260, 90))) > 240, True)

    # A translated group clips its child at the authored edge without moving
    # the portion of the child that remains inside the group.
    parent = {"id": 20, "name": "translated authored composition", "origin": "400 210 0",
              "size": "240 144", "copybackground": False, "image": "models/util/composelayer.json"}
    child = layer(1, "100 20 0", "80 80", parent=20)
    image, stats = render(engine, root / "translated-composition", "stretch",
                          [child, parent], {1: Image.new("RGB", (8, 8), RED)}, canvas=(640, 360))
    match = re.search(r"_rt_compositionScratch_[^@]+@(\d+)x(\d+)x", stats)
    dimensions = tuple(map(int, match.groups())) if match else stats
    check("translated composition uses its local authored extent", dimensions, (240, 144))
    check("translated composition keeps the child anchored and clips at the group edge",
          [image.getpixel((250, 65)), image.getpixel((270, 65))], [RED, BLACK])

    # Equal-size siblings complete in order and share capture storage.
    objects, textures = [], {}
    for identifier, x, color in ((40, 160, RED), (50, 480, GREEN)):
        objects += [
            {"id": identifier, "name": f"composition {identifier}",
             "image": "models/util/composelayer.json", "origin": f"{x} 180 0",
             "size": "160 160", "copybackground": False},
            layer(identifier + 1, "0 0 0", "160 160", parent=identifier),
        ]
        textures[identifier + 1] = Image.new("RGB", (8, 8), color)
    image, stats = render(engine, root / "composition-siblings", "stretch", objects, textures,
                          canvas=(640, 360), extra_args=("--msaa", "off"))
    targets = re.findall(r"_rt_compositionScratch_[^@;]+@160x160x1=([0-9]+)", stats)
    check("sibling compositions share one RGBA8 capture", targets, [str(160 * 160 * 4)])
    check("sibling compositions retain distinct colors in the scene",
          [image.getpixel(point) for point in ((80, 90), (240, 90))], [RED, GREEN])

    objects[2]["size"] = objects[3]["size"] = "120 120"
    image, stats = render(engine, root / "composition-mixed-siblings", "stretch", objects, textures,
                          canvas=(640, 360), extra_args=("--msaa", "off"))
    targets = re.findall(r"_rt_compositionScratch_[^@;]+@([0-9]+x[0-9]+)x1", stats)
    check("mixed-size siblings keep the first scratch extent", targets, ["160x160"])
    check("mixed-size siblings both render after the second size falls back",
          [image.getpixel(point) for point in ((80, 90), (240, 90))], [RED, GREEN])

    # The offset group center maps to u=.75 for an external reader of the
    # published scene-space texture.
    group = {"id": 60, "name": "published composition", "image": "models/util/composelayer.json",
             "origin": "480 180 0", "size": "160 160", "copybackground": False}
    child = layer(1, "0 0 0", "80 80", parent=60)
    reader = layer(2, "140 300 0", "160 80", dependencies=[60])
    image, stats = render(engine, root / "composition-named-reader", "stretch", [group, child, reader],
                          {1: Image.new("RGB", (8, 8), BLUE), 2: "_rt_compositionLayer_60"}, canvas=(640, 360))
    check("published composition with an external reader keeps its scene-space source",
          "_rt_compositionScratch_" in stats, False)
    check("external capture reader samples the mark at the same world UV",
          [image.getpixel(point) for point in ((90, 30), (70, 30), (240, 90))], [BLUE, BLACK, BLUE])

    group = {"id": 40, "name": "offset group", "image": "models/util/composelayer.json",
             "origin": "400 180 0", "size": "160 120", "copybackground": False}
    child = layer(1, "0 0 0", "60 60", parent=40,
                  effects=[{"id": 42, "file": "effects/identity/effect.json"}])
    image, stats = render(engine, root / "composition-child-write", "stretch", [group, child],
                          {1: Image.new("RGB", (8, 8), GREEN)}, effect=True, check_source_size=False,
                          canvas=(640, 360), effect_target="_rt_compositionLayer_40")
    check("a child effect output retains the named composition source", "_rt_compositionScratch_" in stats, False)
    check("the parent presents the child's targeted output within its bounds",
          [image.getpixel(point) for point in ((200, 90), (10, 90))], [GREEN, BLACK])

    group = {"id": 60, "name": "depth composition", "image": "models/util/composelayer.json",
             "origin": "320 180 0", "size": "640 360", "copybackground": False}
    child = layer(1, "0 0 0", "160 160")
    coplanar = layer(2, "0 0 0", "160 160", color={"value": "1 1 1", "script": """
        let parentSet = false;
        export function update(value) {
            if (!parentSet) {
                const group = thisScene.getLayer("depth composition");
                if (group) {
                    thisScene.getLayer("probe 1").setParent(group);
                    thisScene.getLayer("probe 2").setParent(group);
                    parentSet = true;
                }
            }
            return value;
        }
    """})
    authored_child = layer(3, "-400 -200 0", "8 8", parent=60)
    image, stats = render(engine, root / "composition-child-depth", "stretch",
                          [group, child, coplanar, authored_child], {
                              1: Image.new("RGB", (8, 8), RED), 2: Image.new("RGB", (8, 8), BLUE),
                              3: Image.new("RGB", (8, 8), GREEN),
                          }, canvas=(640, 360), depth_layers=(1, 2))
    check("depth-tested children keep the depth-capable composition target",
          "_rt_compositionScratch_" in stats, False)
    check("depth-tested composition rejects a dynamically reparented coplanar child",
          image.getpixel((160, 90)), RED)

    # A fullscreen base shader can write clip positions directly and still
    # receive the full UV range without the passthrough flag.
    image, _ = render(engine, root / "fullscreen-base-uv", "stretch",
                      [layer(1, "32 20 0", "64 40")], {1: framed}, direct_fullscreen=True)
    corners = ((20, 20), (299, 20), (20, 159), (299, 159))
    check("fullscreen base material receives the full top-origin UV range",
          [image.getpixel(point) for point in corners],
          [(16, 29, 0), (239, 29, 0), (16, 226, 0), (239, 226, 0)])

    # Eight source columns span eight output pixels under stretch. An authored
    # 64-wide scene FBO cannot preserve them, even if screenshot scaling is nearest.
    stripes = Image.new("RGB", (8, 8))
    for y in range(8):
        for x in range(8):
            stripes.putpixel((x, y), RED if x % 2 == 0 else BLUE)
    images = []
    for index, x in enumerate((16, 16.2)):
        image, _ = render(engine, root / f"fractional-{index}", "stretch",
                          [layer(1, f"{x} 20 0", "1.6 2")], {1: stripes})
        images.append(image)
    expected = [RED, BLUE] * 4
    check("nearest source texels retain one-output-pixel edges",
          [images[0].getpixel((x, 90)) for x in range(76, 84)], expected)
    check("0.2 canvas-unit movement shifts exactly one output pixel",
          [images[1].getpixel((x, 90)) for x in range(77, 85)], expected)
    bounds = []
    for image in images:
        occupied = [x for x in range(320) if image.getpixel((x, 90)) != BLACK]
        bounds.append((min(occupied), max(occupied)) if occupied else None)
    check("fractional layer geometry does not snap to authored pixels", bounds, [(76, 83), (77, 84)])

    # Without an authored size, composition geometry still uses canvas units.
    # Accidentally using the 320x180 source texture as logical size can preserve
    # broad framing while erasing these fine columns in the intermediate pass.
    parent = {"id": 10, "name": "implicit composition", "origin": "32 20 0",
              "image": "models/util/composelayer.json",
              "effects": [{"id": 11, "file": "effects/identity/effect.json"}]}
    image, _ = render(engine, root / "composition-implicit", "stretch",
                      [layer(1, "-16 0 0", "1.6 2", parent=10), parent],
                      {1: stripes}, effect=True, check_source_size=False)
    check("omitted composition size preserves one-output-pixel detail",
          [image.getpixel((x, 90)) for x in range(76, 84)], expected)

    # Growing scene storage must not grow a source effect or change SceneScript units.
    canvas_script = """export function update(value) {
        const size = engine.canvasSize;
        return size.x === 64 && size.y === 40 ? new Vec3(0, 1, 0) : new Vec3(1, 0, 0);
    }"""
    image, _ = render(engine, root / "logical-controls", "stretch", [
        layer(1, "16 20 0", "8 8", effects=[{"id": 3, "file": "effects/identity/effect.json"}]),
        layer(2, "48 20 0", "8 8", color={"value": "1 1 1", "script": canvas_script}),
    ], {1: stripes, 2: Image.new("RGB", (8, 8), "white")}, effect=True)
    check("identity effect preserves its 8x8 source and texture content",
          [image.getpixel((62, 90)), image.getpixel((67, 90))], [RED, BLUE])
    check("SceneScript canvasSize stays authored 64x40", image.getpixel((240, 90)), GREEN)
    if failures:
        raise AssertionError(f"{len(failures)} scene-resolution regressions failed: {', '.join(failures)}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("engine", type=Path)
    parser.add_argument("--artifacts", type=Path)
    args = parser.parse_args()
    if args.artifacts:
        run(args.engine.resolve(), args.artifacts.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix="lwe-resolution-") as directory:
            run(args.engine.resolve(), Path(directory))
