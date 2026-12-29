"""The prepared model and its puppet parent use the same socket pose."""
import json
import os
from pathlib import Path
import struct
import tempfile
import unittest

from scene_render import render_scene


SEEK = """
let ticks = 0, previous = 0;
export function update(value) {
    if (engine.runtime <= previous) return value;
    previous = engine.runtime;
    const clip = thisLayer.getAnimationLayer('Action');
    clip.pause();
    clip.setFrame(++ticks % 2 ? 10 : 0);
    if (ticks === 3) console.log('SOCKET_SEEK_ACTIVE');
    return value;
}
"""


def write_socket_model(path):
    def pack(format, *values):
        return struct.pack('<' + format, *values)

    # One skinned triangle, one root bone, and an identity socket on the root.
    layout = 0x0180000f
    data = bytearray(b'MDLV0023\0' + pack('III', layout, 1, 1) + b'materials/probe.json\0')
    data.extend(pack('I6fII', 0, -5, -5, 0, 5, 5, 0, layout, 3 * 80))
    for x, y in ((-5, -5), (5, -5), (0, 5)):
        data.extend(pack('10f4I6f', x, y, 0, 0, 0, 1, 1, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0))
    data.extend(pack('I3HBBI', 6, 0, 1, 2, 0, 0, 0))

    def append_section(marker, payload):
        next_section = len(data) + len(marker) + 4 + len(payload)
        data.extend(marker + pack('I', next_section) + payload)

    identity = pack('16f', *(1 if index % 5 == 0 else 0 for index in range(16)))
    append_section(b'MDLS0002\0', pack('I', 1) + b'root\0' + pack('III', 0, 0xffffffff, 64)
                   + identity + b'\0' + pack('HBIHHBB', 0, 0, 0, 0, 0, 0, 0))
    append_section(b'MDAT0001\0', pack('HH', 1, 0) + b'tip\0' + identity)

    # Clip id 2 translates the bone along X from 100 to 110 in ten steps.
    frames = b''.join(pack('9f', 100 + index, 0, 0, 0, 0, 0, 1, 1, 1) for index in range(11))
    append_section(b'MDLA0006\0', pack('III', 1, 2, 0) + b'Action\0single\0'
                   + pack('fIIIII', 10, 10, 0, 1, 0, len(frames)) + frames
                   + pack('IBB6fBI', 0, 0, 0, *([0] * 6), 0, 0))
    path.write_bytes(data)


def write_fixture(root):
    (root / 'models').mkdir(parents=True)
    (root / 'materials').mkdir()
    write_socket_model(root / 'models/probe.mdl')
    (root / 'materials/puppet.json').write_text(json.dumps({'passes': [{
        'shader': 'genericimage4', 'textures': ['util/white'], 'blending': 'normal',
        'cullmode': 'nocull', 'depthtest': 'disabled', 'depthwrite': 'disabled'}]}))
    (root / 'materials/probe.json').write_text(json.dumps({'passes': [{
        'shader': 'generic4', 'textures': ['util/white'], 'blending': 'normal',
        'cullmode': 'nocull', 'depthtest': 'enabled', 'depthwrite': 'enabled',
        'combos': {'LIGHTING': 0}}]}))
    (root / 'models/puppet.json').write_text(json.dumps({
        'material': 'materials/puppet.json', 'puppet': 'models/probe.mdl',
        'width': 10, 'height': 10}))
    return {
        'camera': {'eye': '160 90 100', 'center': '160 90 0', 'up': '0 1 0'},
        'general': {'orthogonalprojection': {'width': 320, 'height': 180},
                    'clearcolor': '0 0 0', 'bloom': False},
        'objects': [
            {'id': 1, 'name': 'Puppet pose marker', 'image': 'models/puppet.json',
             'size': '10 10', 'origin': '55 60 0',
             'visible': {'value': True, 'script': SEEK},
             'animationlayers': [{'id': 10, 'name': 'Action', 'animation': 2, 'rate': 0}]},
            {'id': 2, 'name': 'Socket-attached model', 'model': 'models/probe.mdl',
             'parent': 1, 'attachment': 'tip', 'origin': '0 60 0', 'perspective': False},
        ],
    }


@unittest.skipUnless(os.environ.get('LWE_TEST_BINARY'), 'Set LWE_TEST_BINARY for graphics integration tests')
class PuppetSocketDraw(unittest.TestCase):
    def test_model_follows_first_puppet_draw_under_moving_image(self):
        with tempfile.TemporaryDirectory(prefix='lwe-puppet-first-') as directory:
            root = Path(directory) / 'puppet-socket-model'
            scene = write_fixture(root)
            (root / 'models/root.json').write_text(json.dumps({
                'material': 'materials/puppet.json', 'width': 10, 'height': 10}))
            scene['objects'][0].update(parent=3, origin='35 40 0', visible=True)
            scene['objects'].insert(0, {
                'id': 3, 'name': 'Moving parent', 'image': 'models/root.json', 'size': '10 10',
                'origin': {'value': '20 20 0', 'script': 'export function update(v) { v.x = 60; return v; }'}})
            frame, _ = render_scene(self, root, scene, frames=1, fps=15)

        # Root draws at its scripted X. The puppet and attachment both retain
        # their prepared transform at 20 + 35 + 100 on this opening draw.
        for row, center in ((160, 60), (120, 155), (60, 155)):
            columns = [x for y in range(row - 8, row + 8) for x in range(frame.width)
                       if min(frame.getpixel((x, y))) > 96]
            self.assertGreater(len(columns), 15)
            self.assertAlmostEqual((min(columns) + max(columns) + 1) / 2, center, delta=1.0)

    def test_model_uses_matching_parent_pose(self):
        with tempfile.TemporaryDirectory(prefix='lwe-puppet-socket-') as directory:
            root = Path(directory) / 'puppet-socket-model'
            frame, output = render_scene(self, root, write_fixture(root), frames=9, fps=15)

        self.assertIn('SOCKET_SEEK_ACTIVE', output)
        self.assertEqual(frame.size, (320, 180))

        def bounds_center_x(y_start, y_end, label):
            columns = [x for y in range(y_start, y_end) for x in range(frame.width)
                       if min(frame.getpixel((x, y))) > 96]
            self.assertGreater(len(columns), 15, f'{label} is missing')
            return (min(columns) + max(columns)) / 2 + .5

        puppet_x = bounds_center_x(36, 84, 'Puppet pose marker')
        model_x = bounds_center_x(96, 144, 'Socket-attached model')
        # The two poses are the authored origin plus the clip's endpoint translations.
        self.assertLessEqual(min(abs(puppet_x - x) for x in (155, 165)), 1.0)
        self.assertAlmostEqual(model_x, puppet_x, delta=1.0,
                               msg=f'Attached model x={model_x:g}; drawn puppet x={puppet_x:g}')


if __name__ == '__main__':
    unittest.main()
