"""Legacy file-model lists preserve geometry, material-generated IDs and authored JSON."""
import json
import os
from pathlib import Path
import tempfile
import unittest

from scene_render import render_scene
from test_model_volumetric_order import write_model


@unittest.skipUnless(os.environ.get('LWE_TEST_BINARY'), 'Set LWE_TEST_BINARY for graphics tests')
class LegacyModelIdentities(unittest.TestCase):
    def test_anonymous_models_and_shared_materials(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / 'models').mkdir()
            (root / 'materials').mkdir()
            for name, color in [('red', '1 0 0'), ('green', '0 1 0'), ('blue', '0 0 1')]:
                surfaces = [(name, 0, .8)]
                if name != 'blue':
                    surfaces.append(('blue', -.1, .05))
                write_model(root, name, surfaces)
                material = {'passes': [{'shader': 'generic4', 'textures': ['util/white'],
                    'constantshadervalues': {'color': color, 'alpha': 1},
                    'combos': {'LIGHTING': 0, 'FOG': 0}, 'cullmode': 'nocull'}]}
                (root / f'materials/{name}.json').write_text(json.dumps(material))
            script = """let checked=false;
export function update(value) {
    if (checked) return true;
    const layers=thisScene.enumerateLayers();
    const ids=[2,5,7,8];
    if (layers.length !== ids.length || layers[0].name !== '' || layers[1].name !== 'green')
        throw Error('Anonymous model missing');
    for (let i=0;i<ids.length;i++) {
        if (thisScene.getLayerByID(String(ids[i])) !== layers[i]) throw Error('Wrong ID at '+i);
    }
    const original=thisScene.getInitialLayerConfig(layers[0]);
    if ('id' in original || 'name' in original) throw Error('Authored JSON changed');
    checked=true;
    console.log('LEGACY_LOOKUP_OK');
    return true;
}"""
            scene = {'camera': {'eye': '0 0 12', 'center': '0 0 0', 'up': '0 1 0'},
                     'general': {'fov': 45, 'nearz': .1, 'farz': 100, 'clearcolor': '0 0 0'},
                     'objects': [{'model': 'models/red.mdl', 'origin': '-3 0 0',
                                  'visible': {'value': True, 'script': script}},
                                 {'name': 'green', 'model': 'models/green.mdl'},
                                 {'name': 'blue', 'model': 'models/blue.mdl', 'origin': '3 0 0'},
                                 {'model': 'models/red.mdl', 'visible': False}]}
            frame, log = render_scene(self, root, scene, extra_args=('--msaa', 'off'))
            self.assertIn('LEGACY_LOOKUP_OK', log)
            colors = frame.getcolors(frame.width * frame.height)
            for channel in range(3):
                count = sum(n for n, rgb in colors if rgb[channel] > 170 and
                            all(rgb[k] < 50 for k in range(3) if k != channel))
                self.assertGreater(count, 30, f'Expected visible model for channel {channel}')


if __name__ == '__main__':
    unittest.main()
