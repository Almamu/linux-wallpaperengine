"""Open early scene projects whose manifests declare only a JSON entry file."""
import json
import os
from pathlib import Path
import struct
import tempfile
import unittest

from scene_render import render_scene


@unittest.skipUnless(os.environ.get('LWE_TEST_BINARY'), 'Set LWE_TEST_BINARY for graphics tests')
class LegacySceneProject(unittest.TestCase):
    def test_project_local_scene_entry(self):
        scene = {
            'camera': {'eye': '160 90 100', 'center': '160 90 0', 'up': '0 1 0'},
            'general': {'orthogonalprojection': {'width': 320, 'height': 180},
                        'clearcolor': '0.25 0.5 0.75', 'bloom': False},
            'objects': [],
        }
        for packed in (False, True):
            with self.subTest(packed=packed), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                name = b'legacy.json'
                entry = json.dumps(scene).encode()
                if packed:
                    header = struct.pack('<I8sII', 8, b'PKGV0020', 1, len(name))
                    (root / 'legacy.pkg').write_bytes(header + name + struct.pack('<II', 0, len(entry)) + entry)
                else:
                    (root / name.decode()).write_bytes(entry)
                metadata = {'title': 'Legacy scene', 'file': name.decode()}
                image, _ = render_scene(self, root, {}, project=metadata)
                self.assertEqual(image.getpixel((160, 90)), (64, 128, 191))


if __name__ == '__main__':
    unittest.main()
