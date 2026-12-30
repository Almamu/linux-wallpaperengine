"""Image material callbacks, forwarded clip coordinates and planar reflection readback."""
import json
import os
from pathlib import Path
import tempfile
import unittest

from scene_render import render_scene
from test_model_volumetric_order import write_model


IMAGE_VERTEX = '''
attribute vec3 a_Position;
attribute vec2 a_TexCoord;
uniform mat4 g_ModelViewProjectionMatrix;
varying vec2 v_TexCoord;
void main() {
    v_TexCoord = a_TexCoord;
    gl_Position = mul(vec4(a_Position, 1.0), g_ModelViewProjectionMatrix);
}
'''


def material(root, name, shader, **options):
    draw = dict(shader=shader, blending='normal', cullmode='nocull', depthtest='disabled', depthwrite='disabled')
    draw.update(options)
    (root / f'materials/{name}.json').write_text(json.dumps({'passes': [draw]}))


def image(root, name, shader, height, **options):
    material(root, name, shader, **options)
    (root / f'models/{name}.json').write_text(json.dumps({
        'material': f'materials/{name}.json', 'width': 64, 'height': height}))


def perspective(objects, clear='0 0 0'):
    return {'camera': {'eye': '0 0 50', 'center': '0 0 0', 'up': '0 1 0'},
            'general': {'orthogonalprojection': None, 'nearz': 1, 'farz': 10000, 'fov': 53,
                        'clearcolor': clear, 'clearenabled': True, 'bloom': False},
            'objects': objects}


def reflection_scene(root):
    (root / 'shaders/copy.vert').write_text(IMAGE_VERTEX)
    (root / 'shaders/copy.frag').write_text('''
uniform sampler2D g_Texture0;
varying vec2 v_TexCoord;
void main() { gl_FragColor = texSample2D(g_Texture0, v_TexCoord); }
''')
    for cull in ('normal', 'nocull'):
        image(root, cull, 'copy', 4, textures=['util/white'], cullmode=cull, depthtest='enabled')
    objects = [dict(id=i, name=f'Strip {i}', image='models/normal.json', origin=f'0 {y} 0', size='64 4')
               for i, y in enumerate((13, 5, -3, -11, -19), 1)]
    objects[1]['reflected'] = False
    objects[2]['reflected'] = True
    objects[3]['image'] = 'models/nocull.json'
    objects[4]['visible'] = False

    # The four top-row sprites cover both blend modes in local and world space.
    (root / 'particles').mkdir()
    for i, blend in enumerate(('normal', 'normal', 'additive', 'additive')):
        name = f'marker{i}'
        material(root, name, 'genericparticle', textures=['util/white'], blending=blend, depthtest='enabled')
        sprite = dict(flags=i % 2, maxcount=4, material=f'materials/{name}.json', operator=[],
                      emitter=[dict(name='sphererandom', instantaneous=1, rate=0, distancemin=0, distancemax=0)],
                      initializer=[dict(name='sizerandom', min=3, max=3), dict(name='lifetimerandom', min=100, max=100),
                                   dict(name='colorrandom', min='163 239 255', max='163 239 255')],
                      renderer=[dict(name='sprite')])
        (root / f'particles/{name}.json').write_text(json.dumps(sprite))
        objects.append(dict(id=6+i, name=name, particle=f'particles/{name}.json', origin=f'{10*i-36} 19 0'))

    # Two fixed births make a stationary strip between the lower image rows.
    for i, (world, reflected) in enumerate(((True, True), (False, True), (True, False))):
        name = f'rope{i}'
        rope = dict(flags=int(world), maxcount=2, material=f'materials/marker{2 if world else 0}.json', operator=[],
                    emitter=[dict(name='sphererandom', instantaneous=1, rate=0, origin=f'{x} 0 0',
                                  distancemin=0, distancemax=0) for x in (-4, 4)],
                    initializer=[dict(name='sizerandom', min=2, max=2), dict(name='lifetimerandom', min=100, max=100)],
                    renderer=[dict(name='rope', subdivision=2)])
        (root / f'particles/{name}.json').write_text(json.dumps(rope))
        objects.append(dict(id=20+i, name=name, particle=f'particles/{name}.json',
                            origin=f'{12*i-36} -15 0', reflected=reflected))

    # Show the left half of the planar target on the right, undoing the mirror in Y.
    write_model(root, 'reader', [('reader', 0, 1)])
    (root / 'shaders/reader.vert').write_text('''
attribute vec3 a_Position;
varying vec2 v_UV;
void main() {
    gl_Position = vec4(a_Position.x * 0.5 + 0.5, a_Position.y, 0.5, 1.0);
    v_UV = gl_Position.xy * 0.5 + 0.5;
}
''')
    (root / 'shaders/reader.frag').write_text('''
uniform sampler2D g_Texture3;
varying vec2 v_UV;
void main() { gl_FragColor = texSample2D(g_Texture3, vec2(v_UV.x - 0.5, 1.0 - v_UV.y)); }
''')
    material(root, 'reader', 'reader', textures=['util/white', None, None, '_rt_Reflection'])
    objects.append(dict(id=10, name='Planar readback', model='models/reader.mdl'))
    return perspective(objects, '0.125 0.098 0.204')


@unittest.skipUnless(os.environ.get('LWE_TEST_BINARY'), 'Set LWE_TEST_BINARY for graphics integration tests')
class ImageMaterialRendering(unittest.TestCase):
    def project(self, name):
        tmp = tempfile.TemporaryDirectory(prefix=f'lwe-{name}-')
        self.addCleanup(tmp.cleanup)
        root = Path(tmp.name)
        for folder in ('models', 'materials', 'shaders'):
            (root / folder).mkdir()
        return root

    def test_base_material_callbacks_stay_local_to_each_image(self):
        root = self.project('image-material')
        (root / 'shaders/probe.vert').write_text(IMAGE_VERTEX)
        (root / 'shaders/probe.frag').write_text('''
uniform float uFade; // {"material":"alpha","default":1}
uniform float uTint; // {"material":"tint","default":0}
uniform float uFixed; // {"material":"fixed","default":0}
void main() { gl_FragColor = vec4(uFade, uTint, uFixed, 1.0); }
''')
        image(root, 'probe', 'probe', 64, constantshadervalues={
            'alpha': {'value': 1, 'script': '''
let count = 0;
export function update() {
    if (++count < 2 || thisLayer.alpha !== 1) return 0;
    return thisLayer.name === 'left' ? 0.2 : 0.8;
}'''},
            'tint': {'value': 0, 'script': '''
export function applyUserProperties(props) {
    thisObject.tint = thisLayer.name === 'left' ? 0.8 : 0.2;
}'''},
            'fixed': 0.4})
        scene = {'camera': {'eye': '160 90 100', 'center': '160 90 0', 'up': '0 1 0'},
                 'general': {'orthogonalprojection': {'width': 320, 'height': 180}, 'clearcolor': '0 0 0',
                             'bloom': False, 'camerafade': False},
                 'objects': [dict(id=1, name='left', image='models/probe.json', origin='80 90 0', size='64 64'),
                             dict(id=2, name='right', image='models/probe.json', origin='240 90 0', size='64 64')]}
        frame, _ = render_scene(self, root, scene)
        self.assertEqual(frame.getpixel((80, 90)), (51, 204, 102))
        self.assertEqual(frame.getpixel((240, 90)), (204, 51, 102))

    def test_forwarded_clip_y_does_not_invert_off_center_image(self):
        root = self.project('image-clip')
        (root / 'shaders/forward.vert').write_text('''
attribute vec3 a_Position;
uniform mat4 g_ModelViewProjectionMatrix;
varying vec4 v_Clip;
void main() {
    gl_Position = mul(vec4(a_Position, 1.0), g_ModelViewProjectionMatrix);
    v_Clip = gl_Position;
}
''')
        (root / 'shaders/forward.frag').write_text('''
varying vec4 v_Clip;
void main() {
    vec2 position = v_Clip.xy / v_Clip.w;
    gl_FragColor = vec4(position * 0.5 + 0.5, 1.0, 1.0);
}
''')
        image(root, 'forward', 'forward', 24)
        frame, _ = render_scene(self, root, perspective([
            dict(id=1, name='Off-center', image='models/forward.json', origin='0 7 0', size='64 24')]))
        self.assertEqual(frame.getpixel((160, 135)), (0, 0, 0))
        for x in (80, 240):
            r, g, b = frame.getpixel((x, 45))
            self.assertEqual(b, 255)
            self.assertAlmostEqual(r, (x + .5) / 320 * 255, delta=1)
            self.assertAlmostEqual(g, (1 - 45.5 / 180) * 255, delta=1)

    def test_planar_target_includes_only_eligible_images_and_particles(self):
        clear, white = (32, 25, 52), (255, 255, 255)
        for quality in ('enabled', 'disabled'):
            with self.subTest(quality=quality):
                root = self.project(f'planar-{quality}')
                frame, _ = render_scene(self, root, reflection_scene(root),
                                        extra_args=('--reflection', quality, '--msaa', 'off'))
                rows = (43, 72, 101, 130, 159)
                self.assertEqual([frame.getpixel((110, y)) for y in rows], [white, white, white, white, clear])
                expected = [white, clear, white, white, clear] if quality == 'enabled' else [clear] * 5
                self.assertEqual([frame.getpixel((210, y)) for y in rows], expected)
                xs = (30, 66, 102, 138)
                direct = [frame.getpixel((x, 21)) for x in xs]
                self.assertNotIn(clear, direct)
                self.assertNotEqual(direct[0], direct[2])
                target = [frame.getpixel((x + 160, 21)) for x in xs]
                self.assertEqual(target, direct if quality == 'enabled' else [clear] * 4)
                for x in (30, 73, 117):
                    rope = frame.getpixel((x, 144))
                    self.assertNotEqual(rope, clear)
                    expected = rope if quality == 'enabled' and x != 117 else clear
                    self.assertEqual(frame.getpixel((x + 160, 144)), expected)

    def test_fullscreen_effect_obeys_reflected_flag(self):
        for reflect in (True, False):
            with self.subTest(reflected=reflect):
                root = self.project('reflection-gain')
                scene = reflection_scene(root)
                (root / 'shaders/gain.vert').write_text(IMAGE_VERTEX)
                (root / 'shaders/gain.frag').write_text('''
uniform sampler2D g_Texture0; // {"material":"framebuffer","hidden":true}
varying vec2 v_TexCoord;
void main() {
    vec3 scene = texSample2D(g_Texture0, v_TexCoord).rgb;
    float stripe = 1.0 - step(0.5, v_TexCoord.y);
    gl_FragColor = vec4(scene.r * 2.0, scene.g + 32.0 / 255.0, scene.b + stripe * (32.0 / 255.0), 1.0);
}
''')
                material(root, 'gain', 'gain')
                (root / 'gain.json').write_text(json.dumps({
                    'version': 1, 'name': 'Gain', 'passes': [{'material': 'materials/gain.json'}]}))
                scene['objects'].append(dict(id=11, name='Gain', image='models/util/fullscreenlayer.json',
                                             reflected=reflect, effects=[dict(file='gain.json', id=12, passes=[dict(id=13)])]))
                frame, _ = render_scene(self, root, scene, extra_args=('--reflection', 'enabled', '--msaa', 'off'))
                # One gain on the ordinary half. A reflected effect also runs before readback.
                self.assertEqual(frame.getpixel((100, 6)), (64, 57, 84))
                self.assertEqual(frame.getpixel((260, 6)), (128, 89, 116) if reflect else (64, 57, 84))
                self.assertEqual(frame.getpixel((260, 174)), (128, 89, 52) if reflect else (64, 57, 52))


if __name__ == '__main__':
    unittest.main()
