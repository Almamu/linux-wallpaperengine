"""Each scene model selects its own material skin across all MDLV submeshes."""
import json
import os
from pathlib import Path
import struct
import tempfile
import unittest

from scene_render import render_scene


COLORS = ((255, 0, 0), (0, 255, 0), (0, 0, 255))
SKINS = (None, 1, 2, 0, 1)


def fixture(root, skins=SKINS):
    for folder in ('models', 'materials', 'shaders'):
        (root / folder).mkdir(parents=True, exist_ok=True)
    model = bytearray(b'MDLV0023\0' + struct.pack('<III', 15, len(COLORS), 2))
    for row, y in enumerate((6, -6)):
        for index, rgb in enumerate(COLORS):
            name = f'strip{row}_{index}'
            model += f'materials/{name}.json\0'.encode()
            channels = tuple(255 - c for c in rgb) if row else rgb
            color = ', '.join(str(c / 255) for c in channels)
            (root / f'shaders/{name}.vert').write_text('''
attribute vec3 a_Position;
uniform mat4 g_ModelViewProjectionMatrix;
void main() { gl_Position = mul(vec4(a_Position, 1.0), g_ModelViewProjectionMatrix); }
''')
            (root / f'shaders/{name}.frag').write_text('void main() { gl_FragColor = vec4(' + color + ', 1.0); }\n')
            (root / f'materials/{name}.json').write_text(json.dumps({'passes': [{
                'shader': name, 'textures': ['util/white'], 'blending': 'normal',
                'depthtest': 'enabled', 'depthwrite': 'enabled', 'cullmode': 'normal'}]}))
        model += struct.pack('<I6fII', 0, -5, y - 4, 0, 5, y + 4, 0, 15, 4 * 48)
        for x, dy in ((-5, -4), (5, -4), (5, 4), (-5, 4)):
            model += struct.pack('<12f', x, y + dy, 0, 0, 0, 1, 1, 0, 0, 1, 0, 0)
        model += struct.pack('<I6HBBI', 12, 0, 1, 2, 0, 2, 3, 0, 0, 0)
    (root / 'models/strips.mdl').write_bytes(model)
    objects = []
    for i, skin in enumerate(skins):
        layer = {'id': i + 1, 'model': 'models/strips.mdl', 'name': f'Skin {i}',
                 'origin': f'{(i - 2) * 15} 0 0'}
        if skin is not None:
            layer['skin'] = skin
        objects.append(layer)
    return {'camera': {'eye': '0 0 50', 'center': '0 0 0', 'up': '0 1 0'},
            'general': {'orthogonalprojection': None, 'nearz': 1, 'farz': 10000, 'fov': 53,
                        'clearcolor': '0.125 0.098 0.204', 'clearenabled': True, 'bloom': False},
            'objects': objects, 'version': 0}


@unittest.skipUnless(os.environ.get('LWE_TEST_BINARY'), 'Set LWE_TEST_BINARY for graphics tests')
class ModelMaterialSkins(unittest.TestCase):
    def test_material_index_is_per_instance_and_applies_to_each_submesh(self):
        # Native selection is zero-based and clamps both ends of the path list.
        for skins, expected in ((SKINS, (0, 1, 2, 0, 1)), ((None, -1, 3, 4, 5), (0, 0, 2, 2, 2))):
            with self.subTest(skins=skins), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                frame, _ = render_scene(self, root, fixture(root, skins), extra_args=('--msaa', 'off'))
                for x, index in zip((52, 106, 160, 214, 268), expected):
                    self.assertEqual(frame.getpixel((x, 68)), COLORS[index])
                    self.assertEqual(frame.getpixel((x, 112)), tuple(255 - c for c in COLORS[index]))


if __name__ == '__main__':
    unittest.main()
