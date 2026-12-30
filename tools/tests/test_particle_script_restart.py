"""Automatic particle births precede update(), including for permanent children."""
import json
import os
from pathlib import Path
import tempfile
import unittest

from scene_render import render_scene


SCRIPT = """
const single = engine.registerAsset('particles/marker.json');
const pair = engine.registerAsset('particles/pair.json');
let tick = 0, settings, restarted, split, group;
function restart(layer) {
    layer.stop();
    layer.play();
}
export function init(value) {
    restart(thisScene.getLayer('init'));
    settings = thisScene.getLayer('settings');
    settings.stop();
    restarted = thisScene.getLayer('restart');
    split = thisScene.getLayer('split');
    group = thisScene.createLayer(pair);
    group.origin = new Vec3(220, 90, 0);
    return value;
}
export function applyUserProperties(properties) {
    if (properties.enabled) {
        restart(settings);
        restart(group);
    }
}
export function update(value) {
    ++tick;
    if (tick === 1 || tick === 3) {
        restart(restarted);
        restart(group);
    }
    if (tick === 1) {
        split.stop();
        const late = thisScene.createLayer(single);
        late.origin = new Vec3(300, 90, 0);
    }
    if (tick === 2) split.play();
    return value;
}
"""


def fixture(root):
    def write(name, data):
        path = root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(json.dumps(data))

    for name, shader in (('marker', 'genericparticle'), ('empty', 'genericimage2')):
        write(f'materials/{name}.json', {'passes': [dict(shader=shader, textures=['util/white'],
              blending='normal', cullmode='nocull', depthtest='disabled', depthwrite='disabled')]})
    write('models/empty.json', dict(material='materials/empty.json'))
    marker = dict(flags=0, maxcount=4, material='materials/marker.json', operator=[],
                  emitter=[dict(name='sphererandom', instantaneous=1, rate=0, distancemin=0, distancemax=0)],
                  initializer=[dict(name='sizerandom', min=12, max=12),
                               dict(name='lifetimerandom', min=100, max=100)],
                  renderer=[dict(name='sprite')])
    write('particles/marker.json', marker)
    write('particles/pair.json', dict(marker, children=[
        dict(name='particles/marker.json', type='static', origin='40 0 0')]))
    objects = [dict(id=i+1, name=name, origin=f'{20+i*40} 90 0', particle='particles/marker.json')
               for i, name in enumerate(('baseline', 'init', 'settings', 'restart', 'split'))]
    objects.append(dict(id=6, name='controller', image='models/empty.json', origin='0 0 0',
                        size='1 1', visible=dict(value=False, script=SCRIPT)))
    return dict(camera=dict(eye='160 90 100', center='160 90 0', up='0 1 0'),
                general=dict(orthogonalprojection=dict(width=320, height=180),
                             clearcolor='0 0 0', clearenabled=True, bloom=False, camerafade=False),
                objects=objects)


@unittest.skipUnless(os.environ.get('LWE_TEST_BINARY'), 'Set LWE_TEST_BINARY for graphics integration tests')
class ParticleScriptRestart(unittest.TestCase):
    def test_stop_clears_immediately_and_automatic_birth_waits_for_next_tick(self):
        project = dict(type='scene', file='scene.json', title='Automatic particle restarts',
                       general=dict(properties=dict(enabled=dict(type='bool', value=True, text='Enabled'))))
        # Baseline, init, settings, restart, split stop/play, dynamic root, child, created in update.
        for tick, expected in enumerate(('11100000', '11110111', '11101001', '11111111'), 1):
            with self.subTest(tick=tick), tempfile.TemporaryDirectory(prefix='lwe-restart-') as directory:
                root = Path(directory) / f'restart-{tick}'
                frame, output = render_scene(self, root, fixture(root), frames=tick, project=project)
                actual = ''.join('1' if max(frame.getpixel((x, 90))) > 128 else '0' for x in range(20, 320, 40))
                self.assertEqual(actual, expected, output)


if __name__ == '__main__':
    unittest.main()
