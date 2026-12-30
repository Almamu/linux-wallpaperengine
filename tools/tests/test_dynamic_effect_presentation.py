"""Opt-in GPU checks for routing dynamic image effects to the scene."""
import json
import os
from pathlib import Path
import tempfile
import unittest

from scene_render import render_scene


VERTEX = '''
attribute vec3 a_Position;
attribute vec2 a_TexCoord;
uniform mat4 g_ModelViewProjectionMatrix;
varying vec2 v_TexCoord;
void main() {
    v_TexCoord = a_TexCoord;
    gl_Position = mul(vec4(a_Position, 1.0), g_ModelViewProjectionMatrix);
}
'''
COPY = 'gl_FragColor = texSample2D(g_Texture0, v_TexCoord);'
STRIPES = '''
    float stripe = mod(floor(gl_FragCoord.x), 2.0);
    float mask = texSample2D(g_Texture0, v_TexCoord).g;
    gl_FragColor = vec4((1.0 - stripe) * mask, 0.0, stripe * mask, 1.0);
'''
SCRATCH = {'name': '_rt_scratch', 'scale': 1, 'format': 'rgba8888'}
MSAA_OFF = ('--msaa', 'off')


def write_assets(root):
    for directory in ('effects', 'materials', 'models', 'shaders'):
        (root / directory).mkdir()


def write_shader(root, name, body, textures=None):
    (root / f'shaders/{name}.vert').write_text(VERTEX)
    (root / f'shaders/{name}.frag').write_text('''
uniform sampler2D g_Texture0;
varying vec2 v_TexCoord;
void main() {
''' + body + '\n}\n')
    material = {'shader': name, 'blending': 'normal', 'depthtest': 'disabled',
                'depthwrite': 'disabled', 'cullmode': 'nocull'}
    if textures is not None:
        material['textures'] = textures
    (root / f'materials/{name}.json').write_text(json.dumps({'passes': [material]}))


def write_source(root, texture):
    write_shader(root, 'copy', COPY, [texture])
    (root / 'models/source.json').write_text(json.dumps({'material': 'materials/copy.json'}))


def scene_for(layer, width=320, height=180, clearcolor='0 0 0'):
    center = f'{width // 2} {height // 2}'
    return {'camera': {'eye': f'{center} 100', 'center': f'{center} 0', 'up': '0 1 0'},
            'general': {'orthogonalprojection': {'width': width, 'height': height},
                        'clearcolor': clearcolor, 'camerafade': False, 'bloom': False},
            'objects': [layer]}


@unittest.skipUnless(os.environ.get('LWE_TEST_BINARY'), 'Set LWE_TEST_BINARY for graphics integration tests')
class DynamicEffectPresentation(unittest.TestCase):
    def assert_output_stripes(self, frame):
        # A local draw at twice output resolution puts both stripes in each pixel.
        self.assertEqual([frame.getpixel((x, 90)) for x in range(156, 164)],
                         [(255, 0, 0), (0, 0, 255)] * 4)

    def test_scratch_target_does_not_force_terminal_effect_to_draw_locally(self):
        from PIL import Image

        for active in (False, True):
            with self.subTest(active=active), tempfile.TemporaryDirectory(prefix='lwe-effect-scratch-') as directory:
                root = Path(directory)
                write_assets(root)
                Image.new('RGBA', (240, 160), (0, 0, 255, 255)).save(root / 'materials/source.png')
                (root / 'materials/source.tex-json').write_text(json.dumps({'format': 'rgba8888', 'nomip': True}))
                write_source(root, 'source')
                write_shader(root, 'scratch', '''
    gl_FragColor = vec4(0.0, texSample2D(g_Texture0, v_TexCoord).b, 0.0, 1.0);
''')
                write_shader(root, 'stripes', STRIPES)
                (root / 'effects/probe.json').write_text(json.dumps({
                    'fbos': [SCRATCH],
                    'passes': [
                        {'material': 'materials/scratch.json', 'target': '_rt_scratch'},
                        {'material': 'materials/stripes.json', 'bind': [{'index': 0, 'name': '_rt_scratch'}]},
                    ],
                }))
                rule = '++frames > 3' if active else '++frames <= 3'
                scene = scene_for({
                    'id': 1, 'image': 'models/source.json', 'origin': '320 180 0', 'size': '240 160',
                    'effects': [{'id': 2, 'file': 'effects/probe.json', 'visible': {
                        'value': not active, 'script': f'let frames=0; export function update() {{ return {rule}; }}',
                    }}],
                }, 640, 360)
                frame, _ = render_scene(self, root, scene, frames=10, extra_args=MSAA_OFF)
                self.assertEqual(frame.size, (320, 180))
                if active:
                    self.assert_output_stripes(frame)
                else:
                    self.assertEqual([frame.getpixel((x, 90)) for x in (156, 157)], [(0, 0, 255)] * 2)
                self.assertEqual(frame.getpixel((20, 20)), (0, 0, 0))

    def test_autosized_project_layer_draws_terminal_effect_at_output_resolution(self):
        with tempfile.TemporaryDirectory(prefix='lwe-effect-project-') as directory:
            root = Path(directory)
            write_assets(root)
            write_shader(root, 'stripes', STRIPES)
            (root / 'effects/probe.json').write_text(json.dumps({
                'passes': [{'material': 'materials/stripes.json'}],
            }))
            scene = scene_for({
                'id': 1, 'image': 'models/util/projectlayer.json', 'origin': '320 180 0',
                'effects': [{'id': 2, 'file': 'effects/probe.json', 'visible': {
                    'value': False, 'script': 'let frames=0; export function update() { return ++frames > 3; }',
                }}],
            }, 640, 360, clearcolor='0 1 0')
            frame, _ = render_scene(self, root, scene, frames=10, extra_args=MSAA_OFF)
            self.assertEqual(frame.size, (320, 180))
            self.assert_output_stripes(frame)

    def test_named_target_is_presented_when_following_effect_turns_off(self):
        with tempfile.TemporaryDirectory(prefix='lwe-effect-named-tail-') as directory:
            root = Path(directory)
            write_assets(root)
            write_source(root, 'util/white')
            write_shader(root, 'green', 'gl_FragColor = vec4(0, 1, 0, 1);')
            write_shader(root, 'red', 'gl_FragColor = vec4(1, 0, 0, 1);')
            (root / 'effects/target.json').write_text(json.dumps({
                'fbos': [SCRATCH],
                'passes': [{'material': 'materials/green.json', 'target': '_rt_scratch'}],
            }))
            (root / 'effects/direct.json').write_text(json.dumps({
                'passes': [{'material': 'materials/red.json'}],
            }))
            scene = scene_for({
                'id': 1, 'image': 'models/source.json', 'origin': '160 90 0', 'size': '120 80',
                'effects': [
                    {'id': 2, 'file': 'effects/target.json'},
                    {'id': 3, 'file': 'effects/direct.json', 'visible': {
                        'value': True, 'script': 'let frames=0; export function update() { return ++frames <= 3; }',
                    }},
                ],
            })
            frame, _ = render_scene(self, root, scene, frames=10)
            self.assertEqual(frame.getpixel((160, 90)), (0, 255, 0))
            self.assertEqual(frame.getpixel((20, 20)), (0, 0, 0))

    def test_disabled_project_effect_leaves_background_copy_offscreen(self):
        with tempfile.TemporaryDirectory(prefix='lwe-effect-project-disabled-') as directory:
            root = Path(directory)
            write_assets(root)
            write_shader(root, 'copy', COPY)
            (root / 'effects/copy.json').write_text(json.dumps({
                'passes': [{'material': 'materials/copy.json'}],
            }))
            scene = scene_for({
                'id': 1, 'image': 'models/util/projectlayer.json', 'origin': '160 90 0',
                'effects': [{'id': 2, 'file': 'effects/copy.json', 'visible': {
                    'value': False, 'script': 'export function update() { return false; }',
                }}],
            }, clearcolor='0 1 0')
            frame, output = render_scene(self, root, scene, extra_args=(*MSAA_OFF, '--render-debug', 'pass-log'))
            draws = [line for line in output.splitlines() if 'Render pass object=1 shader=composelayer ' in line]
            self.assertTrue(draws, output)
            self.assertTrue(all('drawTo=_rt_imageLayerComposite_1_a ' in line for line in draws), draws)
            self.assertEqual(frame.getpixel((160, 90)), (0, 255, 0))


if __name__ == '__main__':
    unittest.main()
