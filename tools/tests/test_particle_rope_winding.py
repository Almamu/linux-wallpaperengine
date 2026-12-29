"""Rope back-face culling and ordinary rope subdivision."""
import json
import os
from pathlib import Path
import tempfile
import unittest

from scene_render import render_scene


def write_rope_probe(root, renderer, case, culling, positions=None):
    for directory in ('particles', 'materials'):
        (root / directory).mkdir(parents=True, exist_ok=True)
    perspective = case.startswith('perspective')
    distance, size = (.2, .05) if perspective else (60, 12)
    if positions is None:
        positions = [(-distance, 0, 0), (distance, 0, 0)]
    emitters = [{'name': 'sphererandom', 'rate': 0, 'instantaneous': 1, 'delay': .25,
                 'origin': f'{x} {y} {z}', 'distancemin': 0, 'distancemax': 0}
                for x, y, z in positions]
    definition = {'flags': 5 if perspective else 1, 'maxcount': len(emitters),
                  'material': 'materials/probe.json', 'emitter': emitters,
                  'initializer': [{'name': 'lifetimerandom', 'min': 100, 'max': 100},
                                  {'name': 'sizerandom', 'min': size, 'max': size}],
                  'operator': [{'name': 'angularmovement', 'force': '0 0 0', 'drag': 0}],
                  'renderer': [{'name': renderer, 'subdivision': 1, 'segments': 12, 'length': 60}]}
    layer = {'id': 1, 'name': 'Rope winding probe', 'origin': '160 90 0',
             'particle': 'particles/probe.json', 'instanceoverride': {'size': 1, 'rate': 1, 'count': 1, 'speed': 1, 'lifetime': 1}}
    scene = {'version': 1, 'objects': [layer],
             'camera': {'eye': '160 90 100', 'center': '160 90 0', 'up': '0 1 0'},
             'general': {'orthogonalprojection': {'width': 320, 'height': 180},
                         'clearcolor': '0 0 0', 'bloom': False, 'camerapreview': True,
                         'camerafade': False, 'hdr': False}}
    if perspective:
        scene['camera'] = {'eye': '0 0 1', 'center': '0 0 0', 'up': '0 1 0'}
        scene['general'].update(orthogonalprojection=None, fov=50, nearz=.1, farz=1000)
        layer['origin'] = '0 0 0'
    if case.endswith('mirror'):
        layer['scale'] = '-1 1 1'
    if 'local' in case:
        definition['flags'] &= ~1
    if case.endswith('tilted'):
        layer['angles'] = '0 .4 .6'
    if renderer == 'ropetrail':
        definition['maxcount'] = 1
        definition['emitter'] = emitters[:1]
        speed = .4 if perspective else 120
        definition['initializer'].append({'name': 'velocityrandom', 'min': f'{speed} 0 0', 'max': f'{speed} 0 0'})
        definition['operator'] = [{'name': 'movement', 'drag': 0, 'gravity': '0 0 0'}]
    # Ignore startup/shader compilation delta and hold after a fixed amount of simulation.
    layer['origin'] = {'value': layer['origin'], 'script': """let ticks=0;
export function update(value) {
    ticks++;
    thisLayer.instance.rate=ticks<=80 ? .01/engine.frametime : 0;
    return value;
}"""}
    material = {'passes': [{'shader': 'genericparticle', 'textures': ['util/white'],
                            'blending': 'normal', 'depthtest': 'disabled',
                            'depthwrite': 'disabled', 'cullmode': culling}]}
    for filename, value in [('particles/probe.json', definition), ('materials/probe.json', material),
                            ('scene.json', scene), ('project.json', {'type': 'scene', 'file': 'scene.json', 'title': 'Rope winding probe'})]:
        (root / filename).write_text(json.dumps(value))
    return scene


def visible_pixels(frame):
    from PIL import ImageChops

    red, green, blue = frame.split()
    brightest = ImageChops.lighter(ImageChops.lighter(red, green), blue)
    return sum(brightest.histogram()[21:])


@unittest.skipUnless(os.environ.get('LWE_TEST_BINARY'), 'Set LWE_TEST_BINARY for graphics integration tests')
class ParticleRopeWinding(unittest.TestCase):
    def render_culling_pair(self, renderer, case):
        counts = []
        for culling in ('nocull', 'normal'):
            with tempfile.TemporaryDirectory(prefix='lwe-rope-') as directory:
                root = Path(directory)
                scene = write_rope_probe(root, renderer, case, culling)
                frame, _ = render_scene(self, root, scene, frames=100, fps=60)
                counts.append(visible_pixels(frame))
        self.assertGreater(counts[0], 20, 'Unculled rope must be visible')
        return counts

    def test_rope_remains_visible_with_native_backface_culling(self):
        for renderer in ('rope', 'ropetrail'):
            for case in ('ortho', 'perspective', 'perspective-mirror', 'perspective-local', 'perspective-tilted'):
                with self.subTest(renderer=renderer, case=case):
                    unculled, culled = self.render_culling_pair(renderer, case)
                    self.assertGreater(culled, unculled * .9, (unculled, culled))

    def test_short_rope_trail_defaults_to_four_history_samples(self):
        from PIL import ImageChops

        frames = []
        with tempfile.TemporaryDirectory(prefix='lwe-short-rope-trail-') as directory:
            for name, settings in (('implicit', {}), ('explicit', {'segments': 4})):
                root = Path(directory) / name
                scene = write_rope_probe(root, 'ropetrail', 'ortho', 'nocull')
                path = root / 'particles/probe.json'
                definition = json.loads(path.read_text())
                definition['emitter'][0]['delay'] = .1
                definition['initializer'][-1].update(min='320 0 0', max='320 0 0')
                definition['renderer'] = [{'name': 'ropetrail', 'length': .2, **settings}]
                path.write_text(json.dumps(definition))

                scene['objects'][0]['origin']['script'] = """let ticks=0, steps=0;
export function init(value) {
    thisLayer.instance.rate=0;
    return value;
}
export function update(value) {
    ++ticks;
    thisLayer.instance.rate=0;
    if (ticks>4 && steps<18 && engine.frametime>.0001 && engine.frametime<.08) {
        thisLayer.instance.rate=.03125/engine.frametime;
        ++steps;
    }
    return value;
}"""
                # Draw the entire stock vertex shader's ribbon, including its oldest interval.
                (root / 'shaders').mkdir()
                (root / 'shaders/genericropeparticle.frag').write_text(
                    'void main() { gl_FragColor = vec4(1.0); }\n')
                frame, _ = render_scene(self, root, scene, frames=60, fps=60)
                self.assertGreater(visible_pixels(frame), 20, name)
                frames.append(frame)

        self.assertIsNone(ImageChops.difference(*frames).getbbox(),
                          'An omitted history count must render exactly like four samples')
        left, _, right, _ = frames[0].getbbox()
        # A .05 s countdown resets every two .03125 s steps. On the final
        # step the live head is seven 10-pixel steps beyond the oldest sample.
        self.assertAlmostEqual(right - left, 70, delta=2)

    def test_ordinary_rope_subdivision_one_curves_between_particles(self):
        positions = [(-126, 72, 0), (-72, 0, 0), (56, 0, 0), (122, 64, 0)]
        with tempfile.TemporaryDirectory(prefix='lwe-rope-curve-') as directory:
            root = Path(directory)
            scene = write_rope_probe(root, 'rope', 'ortho', 'nocull', positions)
            frame, _ = render_scene(self, root, scene, frames=100, fps=60)

        # At t=.5, each Bézier control point contributes 3/8 of its
        # displacement from its endpoint. The middle span has a horizontal chord.
        x, y, _ = ((start + end) / 2 + 3 / 8 * .15 * (end - previous + start - following)
                   for previous, start, end, following in zip(*positions))
        column = int(frame.width / 2 + x)
        rows = [row for row in range(frame.height) if max(frame.getpixel((column, row))) > 20]
        self.assertTrue(rows, f'Rope is missing from column {column}')
        center = (rows[0] + rows[-1] + 1) / 2
        self.assertAlmostEqual(center, frame.height / 2 - y, delta=1.5,
                               msg=f'Rope column {column} spans rows {rows[0]} through {rows[-1]}')

    def test_local_reflection_preserves_native_back_facing_body(self):
        for renderer in ('rope', 'ropetrail'):
            for case in ('ortho-local-mirror', 'perspective-local-mirror'):
                with self.subTest(renderer=renderer, case=case):
                    unculled, culled = self.render_culling_pair(renderer, case)
                    if renderer == 'rope':
                        self.assertEqual(culled, 0)
                    else:
                        # Native may expose a small reversed history end segment;
                        # the reflected trail body must remain back-facing.
                        self.assertLess(culled, unculled * .1, (unculled, culled))


if __name__ == '__main__':
    unittest.main()
