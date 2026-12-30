"""The scene-facing image quad insets UVs in source-storage texels."""
import json
import os
from pathlib import Path
import struct
import tempfile
import unittest

from scene_render import render_scene


PROBE_VERTEX = '''
attribute vec3 a_Position;
attribute vec2 a_TexCoord;
uniform mat4 g_ModelViewProjectionMatrix;
varying vec2 v_TexCoord;
void main() {
    v_TexCoord = a_TexCoord;
    gl_Position = mul(vec4(a_Position, 1.0), g_ModelViewProjectionMatrix);
}
'''


@unittest.skipUnless(os.environ.get('LWE_TEST_BINARY'), 'Set LWE_TEST_BINARY for graphics tests')
class ImageQuadUV(unittest.TestCase):
    def test_point_sampled_child_projects_authored_local_corners(self):
        with tempfile.TemporaryDirectory(prefix='lwe-image-quad-point-') as directory:
            root = Path(directory)
            for folder in ('models', 'materials'):
                (root / folder).mkdir()
            red, green = (255, 0, 0), (0, 255, 0)
            pixels = (bytes((*red, 255)) * 55 + bytes((*green, 255)) * 125) * 40
            # Point sampling and clamp-to-edge on a single, unpadded mip.
            (root / 'materials/source.tex').write_bytes(
                b'TEXV0005\0TEXI0001\0' + struct.pack('<7I', 0, 3, 180, 40, 180, 40, 0)
                + b'TEXB0001\0' + struct.pack('<5I', 1, 1, 180, 40, len(pixels)) + pixels)
            (root / 'models/probe.json').write_text(json.dumps({'material': 'materials/probe.json'}))
            (root / 'materials/probe.json').write_text(json.dumps({'passes': [{
                'shader': 'genericimage4', 'textures': ['source'], 'blending': 'translucent',
                'cullmode': 'nocull', 'depthtest': 'disabled', 'depthwrite': 'disabled'}]}))
            layer = {'image': 'models/probe.json', 'size': '180 40'}
            scene = {'camera': {'eye': '0 0 0', 'center': '0 0 -1', 'up': '0 1 0'},
                     'general': {'orthogonalprojection': {'width': 1920, 'height': 1080},
                                 'clearcolor': '0 0 0', 'bloom': False, 'camerafade': False},
                     'objects': [
                         {'id': 1, 'name': 'Parent', 'origin': '290.146515 540 0',
                          'scale': '1.4375 1 1'},
                         {**layer, 'id': 2, 'name': 'Child', 'parent': 1, 'origin': '20 0 0'},
                         {**layer, 'id': 3, 'name': 'Control', 'origin': '1200 540 0'},
                     ]}
            frame, _ = render_scene(self, root, scene, window_geometry='0x0x640x360')
            # At screen X=89.5, the 0.15-texel inset and corners at ±90 put
            # U*180 at 54.99594 with local projection, or 55.00408 with baked
            # positions, when the viewport rounds to 1/256 pixel.
            self.assertEqual([frame.getpixel((x, 180)) for x in (88, 89, 90)], [red, red, green])
            self.assertEqual([frame.getpixel((x, 180)) for x in (375, 400)], [red, green])

    def test_filtered_parallax_image_projects_local_corners(self):
        with tempfile.TemporaryDirectory(prefix='lwe-filtered-autosize-') as directory:
            root = Path(directory)
            for folder in ('models', 'materials'):
                (root / folder).mkdir()
            width, height = 2659, 874
            half = width * (height // 2)
            # A blue channel across both halves exposes coverage. Red and green
            # meet at the center so one interior sample also checks filtering.
            pixels = bytes((255, 0, 255, 255)) * half + bytes((0, 255, 255, 255)) * half
            (root / 'materials/source.tex').write_bytes(
                b'TEXV0005\0TEXI0001\0' + struct.pack('<7I', 0, 2, width, height, width, height, 0)
                + b'TEXB0001\0' + struct.pack('<5I', 1, 1, width, height, len(pixels)) + pixels)
            (root / 'models/probe.json').write_text(json.dumps({
                'material': 'materials/probe.json', 'autosize': True}))
            (root / 'materials/probe.json').write_text(json.dumps({'passes': [{
                'shader': 'genericimage4', 'textures': ['source'], 'blending': 'translucent',
                'cullmode': 'nocull', 'depthtest': 'disabled', 'depthwrite': 'disabled'}]}))
            scene = {
                'camera': {'eye': '0 0 0', 'center': '0 0 -1', 'up': '0 1 0'},
                'general': {'orthogonalprojection': {'width': 3440, 'height': 1440},
                            'clearcolor': '0 0 0', 'bloom': False, 'camerafade': False,
                            'cameraparallax': True, 'cameraparallaxamount': .5,
                            'cameraparallaxmouseinfluence': 0, 'cameraparallaxdelay': 0},
                'objects': [{'id': 1, 'name': 'Probe', 'image': 'models/probe.json',
                             'alignment': 'center', 'origin': '737.1109619140625 989.53638 0',
                             'scale': '1.04 1.04 1', 'parallaxDepth': '.2 .2'}],
            }
            frame, _ = render_scene(self, root, scene, parallax=True, window_geometry='0x0x3440x1440')

        # Screenshot rows count from the top.
        self.assertEqual(frame.size, (3440, 1440))
        red, green, blue = frame.getpixel((1500, 423))
        self.assertEqual(blue, 255)
        self.assertTrue(100 <= red <= 155 and 100 <= green <= 155, (red, green, blue))
        # The deterministic parallax shifts the right edge to X=2021.50185
        # from local corners, versus X=2021.50208 from baked positions. With
        # 1/256-pixel viewport rounding only the former excludes X=2021.5.
        self.assertEqual([frame.getpixel((x, 423))[2] for x in (2020, 2021, 2022)], [255, 0, 0])

    def test_left_aligned_image_rotates_about_authored_origin(self):
        with tempfile.TemporaryDirectory(prefix='lwe-image-alignment-pivot-') as directory:
            root = Path(directory)
            for folder in ('models', 'materials'):
                (root / folder).mkdir()
            pixels = bytes((255, 255, 255, 255)) * (60 * 20)
            (root / 'materials/source.tex').write_bytes(
                b'TEXV0005\0TEXI0001\0' + struct.pack('<7I', 0, 2, 60, 20, 60, 20, 0)
                + b'TEXB0001\0' + struct.pack('<5I', 1, 1, 60, 20, len(pixels)) + pixels)
            (root / 'models/probe.json').write_text(json.dumps({'material': 'materials/probe.json'}))
            (root / 'materials/probe.json').write_text(json.dumps({'passes': [{
                'shader': 'genericimage4', 'textures': ['source'], 'blending': 'translucent',
                'cullmode': 'nocull', 'depthtest': 'disabled', 'depthwrite': 'disabled'}]}))
            layer = {'image': 'models/probe.json', 'size': '60 20', 'alignment': 'left'}
            scene = {'camera': {'eye': '0 0 0', 'center': '0 0 -1', 'up': '0 1 0'},
                     'general': {'orthogonalprojection': {'width': 320, 'height': 180},
                                 'clearcolor': '0 0 0', 'bloom': False, 'camerafade': False},
                     'objects': [
                         {**layer, 'id': 1, 'name': 'Rotated', 'origin': '80 90 0',
                          'angles': '0 0 1.57079632679'},
                         {**layer, 'id': 2, 'name': 'Control', 'origin': '190 90 0'},
                     ]}
            frame, _ = render_scene(self, root, scene)

        black, white = (0, 0, 0), (255, 255, 255)
        # Readback rows increase opposite authored Y. The rotated strip spans
        # X=70..90 and rows 30..90. Rotating around its center would move it
        # to X=100..120 instead.
        for point, expected in (((80, 55), white), ((80, 100), black), ((110, 80), black),
                                ((180, 90), black), ((195, 90), white), ((245, 90), white)):
            with self.subTest(point=point):
                self.assertEqual(frame.getpixel(point), expected)

    def test_scene_quad_interpolates_across_the_authored_diagonal(self):
        with tempfile.TemporaryDirectory(prefix='lwe-image-diagonal-') as directory:
            root = Path(directory)
            for folder in ('models', 'materials', 'shaders'):
                (root / folder).mkdir()
            pixels = bytes([255]) * (16 * 16 * 4)
            (root / 'materials/source.tex').write_bytes(
                b'TEXV0005\0TEXI0001\0' + struct.pack('<7I', 0, 2, 16, 16, 16, 16, 0)
                + b'TEXB0001\0' + struct.pack('<5I', 1, 1, 16, 16, len(pixels)) + pixels)
            (root / 'models/probe.json').write_text(json.dumps({'material': 'materials/probe.json'}))
            (root / 'materials/probe.json').write_text(json.dumps({'passes': [{
                'shader': 'probe', 'textures': ['source'], 'blending': 'normal', 'cullmode': 'nocull',
                'depthtest': 'disabled', 'depthwrite': 'disabled'}]}))
            (root / 'shaders/probe.vert').write_text(PROBE_VERTEX.replace(
                'v_TexCoord = a_TexCoord;', 'v_TexCoord = vec2(a_TexCoord.x * a_TexCoord.y, 0.0);'))
            (root / 'shaders/probe.frag').write_text(
                'varying vec2 v_TexCoord; void main() { gl_FragColor = vec4(v_TexCoord.x, 0.0, 0.0, 1.0); }')
            scene = {'camera': {'eye': '160 90 100', 'center': '160 90 0', 'up': '0 1 0'},
                     'general': {'orthogonalprojection': {'width': 320, 'height': 180},
                                 'clearcolor': '0 0 0', 'bloom': False, 'camerafade': False},
                     'objects': [{'id': 1, 'name': 'Quad', 'image': 'models/probe.json',
                                  'origin': '160 90 0', 'size': '64 64'}]}
            frame, _ = render_scene(self, root, scene)
            # The center interpolates between the (0,1) and (1,0) vertices.
            self.assertLess(frame.getpixel((160, 90))[0], 8)
            self.assertGreater(frame.crop((128, 58, 192, 122)).getextrema()[0][1], 235)

            # Run the same vertex probe into a named effect target, then sample
            # that target on an ordinary final pass with a different vertex buffer.
            (root / 'effects').mkdir()
            (root / 'shaders/copy.vert').write_text(PROBE_VERTEX)
            (root / 'shaders/copy.frag').write_text(
                'uniform sampler2D g_Texture0; varying vec2 v_TexCoord; '
                'void main() { gl_FragColor = texSample2D(g_Texture0, v_TexCoord); }')
            for name, shader, textures in (('base', 'copy', ['source']), ('target', 'probe', []),
                                           ('readback', 'copy', [])):
                (root / f'materials/{name}.json').write_text(json.dumps({'passes': [{
                    'shader': shader, 'textures': textures, 'blending': 'normal', 'cullmode': 'nocull',
                    'depthtest': 'disabled', 'depthwrite': 'disabled'}]}))
            (root / 'models/probe.json').write_text(json.dumps({'material': 'materials/base.json'}))
            (root / 'effects/probe.json').write_text(json.dumps({
                'fbos': [{'name': '_rt_probe', 'scale': 1, 'format': 'rgba8888'}],
                'passes': [{'material': 'materials/target.json', 'target': '_rt_probe'},
                           {'material': 'materials/readback.json', 'bind': [{'index': 0, 'name': '_rt_probe'}]}]}))
            scene['objects'][0]['effects'] = [{'id': 2, 'file': 'effects/probe.json'}]
            (root / 'frame.png').unlink()
            frame, _ = render_scene(self, root, scene)
            self.assertLess(frame.getpixel((160, 90))[0], 8)
            self.assertGreater(frame.crop((128, 58, 192, 122)).getextrema()[0][1], 235)

            # An ordinary intermediate effect uses the same diagonal without a named target.
            (root / 'effects/probe.json').write_text(json.dumps({
                'passes': [{'material': 'materials/target.json'}, {'material': 'materials/readback.json'}]}))
            (root / 'frame.png').unlink()
            frame, _ = render_scene(self, root, scene)
            self.assertLess(frame.getpixel((160, 90))[0], 8)
            self.assertGreater(frame.crop((128, 58, 192, 122)).getextrema()[0][1], 235)

            # Put the nonlinear vertex probe on the source copy. A zero-speed
            # scroll reads that copy without changing the sampled position.
            (root / 'models/probe.json').write_text(json.dumps({'material': 'materials/probe.json'}))
            (root / 'shaders/effects').mkdir()
            for stage in ('vert', 'frag'):
                (root / f'shaders/effects/scroll.{stage}').write_text((root / f'shaders/copy.{stage}').read_text())
            scroll = json.loads((root / 'materials/readback.json').read_text())
            scroll['passes'][0]['shader'] = 'effects/scroll'
            (root / 'materials/scroll.json').write_text(json.dumps(scroll))
            (root / 'effects/probe.json').write_text(json.dumps({
                'passes': [{'material': 'materials/scroll.json'}]}))
            (root / 'frame.png').unlink()
            frame, _ = render_scene(self, root, scene)
            self.assertLess(frame.getpixel((160, 90))[0], 8)
            self.assertGreater(frame.crop((128, 58, 192, 122)).getextrema()[0][1], 235)

            # A fullscreen post-process draws its last effect directly on the scene.
            (root / 'models/probe.json').write_text(json.dumps({
                'material': 'materials/base.json', 'fullscreen': True, 'passthrough': True}))
            (root / 'effects/probe.json').write_text(json.dumps({
                'passes': [{'material': 'materials/target.json'}]}))
            (root / 'frame.png').unlink()
            frame, _ = render_scene(self, root, scene)
            self.assertLess(frame.getpixel((160, 90))[0], 8)
            self.assertGreater(frame.getextrema()[0][1], 235)

    def test_last_visible_effect_samples_the_scene_quad_after_each_toggle(self):
        from PIL import ImageChops

        with tempfile.TemporaryDirectory(prefix='lwe-dynamic-quad-') as directory:
            root = Path(directory)
            for folder in ('models', 'materials', 'shaders', 'effects'):
                (root / folder).mkdir()
            pixels = bytes([255]) * (8 * 8 * 4)
            (root / 'materials/source.tex').write_bytes(
                b'TEXV0005\0TEXI0001\0' + struct.pack('<7I', 0, 2, 8, 8, 8, 8, 0)
                + b'TEXB0001\0' + struct.pack('<5I', 1, 1, 8, 8, len(pixels)) + pixels)
            (root / 'models/probe.json').write_text(json.dumps({'material': 'materials/base.json'}))
            for name, textures, body in (
                ('base', ['source'], 'gl_FragColor = vec4(v_TexCoord, 0.4, 0.65);'),
                ('filter', [], '''
                    vec2 delta = v_TexCoord - vec2(0.5);
                    vec4 center = texSample2D(g_Texture0, v_TexCoord);
                    vec4 shifted = texSample2D(g_Texture0, v_TexCoord + 0.7 * delta * delta);
                    gl_FragColor = vec4(shifted.r, center.g, abs(ddx(v_TexCoord.x)) * 5.0, center.a);
                '''),
            ):
                (root / f'shaders/{name}.vert').write_text(PROBE_VERTEX)
                (root / f'shaders/{name}.frag').write_text(
                    'uniform sampler2D g_Texture0; varying vec2 v_TexCoord; '
                    'void main() { ' + body + ' }')
                (root / f'materials/{name}.json').write_text(json.dumps({'passes': [{
                    'shader': name, 'textures': textures, 'cullmode': 'nocull',
                    'blending': 'translucent' if name == 'base' else 'normal',
                    'depthtest': 'disabled', 'depthwrite': 'disabled'}]}))
            (root / 'effects/filter.json').write_text(json.dumps({
                'passes': [{'material': 'materials/filter.json'}]}))
            filter_effect = {'id': 4, 'file': 'effects/filter.json'}
            layer = {'name': 'Probe', 'image': 'models/probe.json', 'size': '64 64'}
            scene = {'camera': {'eye': '160 90 100', 'center': '160 90 0', 'up': '0 1 0'},
                     'general': {'orthogonalprojection': {'width': 320, 'height': 180},
                                 'clearcolor': '0.1 0.2 0.3', 'bloom': False, 'camerafade': False},
                     'objects': [
                         {**layer, 'id': 1, 'origin': '64 90 0', 'effects': [filter_effect]},
                         {**layer, 'id': 2, 'origin': '160 90 0', 'effects': [
                             {**filter_effect, 'visible': {'value': True, 'script':
                                 'let n = 0; export function update() { return ++n < 7 || n >= 10; }'}}]},
                         {**layer, 'id': 3, 'origin': '256 90 0'},
                     ]}
            for frames, expected_x in ((4, 64), (8, 256), (12, 64)):
                with self.subTest(frames=frames):
                    (root / 'frame.png').unlink(missing_ok=True)
                    image, _ = render_scene(self, root, scene, frames=frames)
                    actual = image.crop((130, 60, 190, 120))
                    expected = image.crop((expected_x - 30, 60, expected_x + 30, 120))
                    difference = ImageChops.difference(actual, expected)
                    self.assertLessEqual(max(high for _, high in difference.getextrema()), 1)

    def test_legacy_composition_blur_applies_opacity_at_scene_resolution(self):
        with tempfile.TemporaryDirectory(prefix='lwe-compose-blur-opacity-') as directory:
            root = Path(directory)
            for folder in ('materials', 'effects'):
                (root / folder).mkdir()
            white = bytes([255]) * (4 * 32)
            black = bytes((0, 0, 0, 255)) * 32
            pixels = white * 9 + black * 14 + white * 9
            (root / 'materials/legacy-opacity-mask.tex').write_bytes(
                b'TEXV0005\0TEXI0001\0' + struct.pack('<7I', 0, 3, 32, 32, 32, 32, 0)
                + b'TEXB0001\0' + struct.pack('<5I', 1, 1, 32, 32, len(pixels)) + pixels)

            scratch = '_rt_FullCompoBuffer1'
            (root / 'effects/legacy-blur-opacity.json').write_text(json.dumps({
                'fbos': [{'name': scratch, 'scale': 1, 'format': 'rgba8888'}],
                'passes': [
                    {'material': 'materials/effects/blur_precise_gaussian_x.json',
                     'target': scratch, 'bind': [{'name': 'previous', 'index': 0}]},
                    {'material': 'materials/effects/blur_precise_gaussian_y.json',
                     'bind': [{'name': scratch, 'index': 0}]},
                    {'material': 'materials/effects/opacity.json'},
                ],
            }))
            objects = [
                {'id': 1, 'image': 'models/util/solidlayer.json', 'size': '80 180',
                 'origin': '40 90 0', 'color': '1 0 0'},
                {'id': 2, 'image': 'models/util/composelayer.json', 'size': '16 16',
                 'origin': '80 90 0', 'scale': '6 6 1', 'effects': [
                     {'id': 3, 'file': 'effects/legacy-blur-opacity.json', 'passes': [
                         {'id': 4, 'constantshadervalues': {'scale': '2 2'}},
                         {'id': 5, 'constantshadervalues': {'scale': '2 2'}},
                         {'id': 6, 'textures': [None, 'legacy-opacity-mask']},
                     ]}]}]
            scene = {'camera': {'eye': '160 90 100', 'center': '160 90 0', 'up': '0 1 0'},
                     'general': {'orthogonalprojection': {'width': 320, 'height': 180},
                                 'clearcolor': '0 0 1', 'clearenabled': True, 'camerafade': False,
                                 'bloom': False, 'hdr': False},
                     'objects': objects}
            frame, _ = render_scene(self, root, scene, extra_args=(
                '--post-processing', 'disabled', '--msaa', 'off', '--texture-resolution', 'full'))

        # On the blue side of the background, red comes from the blur. The
        # mask switches at rows 69 and 111, through the middle of blur texels.
        ys = (68, 69, 90, 110, 111)
        samples = [frame.getpixel((80, y)) for y in ys]
        for index in (0, 4):
            self.assertGreater(samples[index][0], 16, list(zip(ys, samples)))
        self.assertEqual(samples[1:4], [(0, 0, 255)] * 3, list(zip(ys, samples)))

    def test_scene_quad_only_insets_eligible_images(self):
        with tempfile.TemporaryDirectory(prefix='lwe-image-quad-uv-') as directory:
            for name, model_flags, effect, sheet, sample, expected in (
                ('direct', {}, False, False, (128, 121), (6, 180, 0)),
                ('effect', {}, True, False, (128, 121), (7, 244, 16)),
                ('fullscreen', {'fullscreen': True}, False, False, (0, 179), (0, 191, 0)),
                ('passthrough', {'passthrough': True}, True, False, (128, 121), (2, 253)),
                ('solidlayer', {'solidlayer': True}, False, False, (128, 121), (1, 190, 0)),
                ('direct-nopadding', {'nopadding': True}, False, False, (128, 121), (1, 190, 0)),
                ('effect-nopadding', {'nopadding': True}, True, False, (128, 121), (7, 244, 16)),
                ('repeat-sheet', {}, False, 'repeat', (128, 121), (1, 190, 0)),
                ('atlas-direct', {'nopadding': True}, False, 'atlas', (128, 121), (2, 253)),
                ('atlas-effect', {'nopadding': True}, True, 'atlas', (128, 121), (7, 244)),
                # The source quad uses the TEXI crop. The final effect quad uses
                # unit UVs inset by 0.15 / (8, 4) on both axes.
                ('legacy-direct', {}, False, 'legacy-atlas', (128, 121), (1, 190, 0)),
                ('legacy-direct-nopadding', {'nopadding': True}, False, 'legacy-atlas', (128, 121), (1, 190, 0)),
                ('legacy-effect', {}, True, 'legacy-atlas', (128, 121), (7, 244, 16)),
                ('legacy-effect-nopadding', {'nopadding': True}, True, 'legacy-atlas', (128, 121), (7, 244, 16)),
            ):
                with self.subTest(name=name):
                    root = Path(directory) / name
                    for folder in ('models', 'materials', 'shaders', 'effects'):
                        (root / folder).mkdir(parents=True, exist_ok=True)
                    # Six by three authored pixels in an eight by four allocation.
                    # The legacy atlas page deliberately differs from TEXI storage.
                    page_width, page_height = (16, 12) if sheet == 'legacy-atlas' else (8, 4)
                    pixels = bytes([255]) * (page_width * page_height * 4)
                    flags = {'repeat': 0, 'atlas': 7, 'legacy-atlas': 7}.get(sheet, 2)
                    data = (
                        b'TEXV0005\0TEXI0001\0' + struct.pack('<7I', 0, flags, 8, 4, 6, 3, 0)
                        + b'TEXB0001\0'
                        + struct.pack('<5I', 1, 1, page_width, page_height, len(pixels)) + pixels)
                    if sheet == 'atlas':
                        data += b'TEXS0003\0' + struct.pack('<3I', 1, 6, 3)
                        data += struct.pack('<If6f', 0, 100, 0, 0, 6, 0, 0, 3)
                    elif sheet == 'legacy-atlas':
                        data += b'TEXS0002\0' + struct.pack('<IIf6f', 1, 0, 100, 2, 1, 8, 0, 0, 4)
                    (root / 'materials/source.tex').write_bytes(data)
                    if sheet == 'repeat':
                        (root / 'materials/source.tex-json').write_text(json.dumps({
                            'spritesheetsequences': [{'frames': 2, 'width': 3, 'height': 3}]}))
                    (root / 'models/probe.json').write_text(json.dumps({
                        'material': 'materials/probe.json', **model_flags}))
                    for shader, textures, blue in (
                        ('probe', ['source'], '0.0'),
                        # Blue reads the first texel of the six-by-three local pass.
                        ('probe_effect', [], 'texSample2D(g_Texture0, vec2(1.0/12.0, 1.0/6.0)).r'),
                    ):
                        (root / f'shaders/{shader}.vert').write_text(PROBE_VERTEX)
                        (root / f'shaders/{shader}.frag').write_text(f'''
uniform sampler2D g_Texture0;
varying vec2 v_TexCoord;
void main() {{ gl_FragColor = vec4(v_TexCoord, {blue}, 1.0); }}
''')
                        (root / f'materials/{shader}.json').write_text(json.dumps({'passes': [{
                            'shader': shader, 'textures': textures, 'blending': 'normal',
                            'depthtest': 'disabled', 'depthwrite': 'disabled', 'cullmode': 'nocull'}]}))
                    layer = {'id': 1, 'name': name, 'image': 'models/probe.json',
                             'origin': '160 90 0', 'size': '64 64'}
                    if effect:
                        (root / 'effects/probe.json').write_text(json.dumps({
                            'passes': [{'material': 'materials/probe_effect.json'}]}))
                        layer['effects'] = [{'id': 2, 'file': 'effects/probe.json'}]
                    scene = {'camera': {'eye': '160 90 100', 'center': '160 90 0', 'up': '0 1 0'},
                             'general': {'orthogonalprojection': {'width': 320, 'height': 180},
                                         'clearcolor': '0 0 0', 'bloom': False, 'camerafade': False},
                             'objects': [layer]}
                    frame, _ = render_scene(self, root, scene)
                    actual = frame.getpixel(sample)
                    for value, want in zip(actual, expected):
                        self.assertAlmostEqual(value, want, delta=1, msg=f'{actual} != {expected}')


if __name__ == '__main__':
    unittest.main()
