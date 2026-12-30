"""A numeric SceneScript return must not overwrite Boolean layer visibility."""
import json
import os
from pathlib import Path
import tempfile
import unittest

from scene_render import render_scene
from test_wallpaper_switch_progress import layer, request, running_engine, wait_log
from test_text_effect_targets import base_scene


@unittest.skipUnless(os.environ.get('LWE_TEST_BINARY'), 'Set LWE_TEST_BINARY for graphics tests')
class ScriptNumericVisibility(unittest.TestCase):
    def test_script_slider_preserves_authored_decimal(self):
        speed = 0.0024999999
        script = '''
            export const scriptProperties = createScriptProperties()
                .addSlider({name: 'speed', value: 0.1, min: -1, max: 1}).finish();
            export function init(value) {
                console.log('LWE_SLIDER ' + JSON.stringify(scriptProperties.speed));
                return value;
            }'''
        setting = dict(value=True, script=script, scriptproperties=dict(speed=speed))
        scene = dict(camera={'eye': '0 0 1', 'center': '0 0 0', 'up': '0 1 0'},
                     general={'orthogonalprojection': {'width': 320, 'height': 180}, 'clearcolor': '0 0 0'},
                     objects=[dict(id=1, name='probe', solid=True, visible=setting)])
        project = dict(type='scene', file='scene.json', title='Slider',
                       general=dict(properties=dict(strength=dict(type='slider', value=0.1, min=0, max=1))))
        bound = dict(user='strength', value=0.2)
        for source, args, expected in ((speed, (), speed), (bound, (), 0.1),
                                       (bound, ('--set-property', 'strength=0.3'), 0.3)):
            with self.subTest(source=source, args=args), tempfile.TemporaryDirectory(prefix='lwe-script-slider-') as directory:
                setting['scriptproperties']['speed'] = source
                _, output = render_scene(self, Path(directory), scene, frames=3, project=project, extra_args=args)
                values = [json.loads(line.split('LWE_SLIDER ', 1)[1])
                          for line in output.splitlines() if 'LWE_SLIDER ' in line]
                self.assertEqual(values, [expected], output)

    def test_user_slider_preserves_decimals_in_callbacks_and_engine_properties(self):
        script = '''
            export function applyUserProperties(changed) {
                console.log('LWE_USER_SLIDER ' + JSON.stringify([changed.center, engine.userProperties.center]));
            }
            let ticks = 0;
            export function update(value) {
                if (++ticks === 3) console.log('LWE_SLIDER_READY');
                return value;
            }'''
        slider = dict(type='slider', value=0.42, min=0, max=1)
        project = dict(type='scene', file='scene.json', title='User slider',
                       general=dict(properties=dict(center=slider)))
        with tempfile.TemporaryDirectory(prefix='lwe-user-slider-') as directory:
            root = Path(directory)
            (root / 'project.json').write_text(json.dumps(project))
            (root / 'scene.json').write_text(json.dumps(base_scene([layer(1, script)])))
            assets = os.environ.get('LWE_TEST_ASSETS')
            args = ('--assets-dir', assets) if assets else ()
            binary = Path(os.environ['LWE_TEST_BINARY']).resolve()
            with running_engine(root, root, arguments=args, LD_LIBRARY_PATH=str(binary.parent)) as (process, control, log):
                wait_log(self, process, log, 'LWE_SLIDER_READY')
                # The first update and the default round to the same renderer float.
                for value in ('0.420000001', '0.31'):
                    self.assertEqual(request(control, process.pid, 'prop default center ' + value), 'ok')
                wait_log(self, process, log, 'LWE_USER_SLIDER ', 3)
            output = log.read_text()
            values = [json.loads(line.split('LWE_USER_SLIDER ', 1)[1])
                      for line in output.splitlines() if 'LWE_USER_SLIDER ' in line]
            self.assertEqual(values, [[0.42, 0.42], [0.420000001, 0.420000001], [0.31, 0.31]], output)

    def test_numeric_updates_preserve_visibility_and_update_numeric_properties(self):
        settings = {'zero': (True, '0'), 'one': (False, '1'), 'half': (True, '0.5'),
                    'true': (False, 'true'), 'false': (True, 'false'), 'void': (True, 'undefined')}
        objects = [dict(id=i, name=name, text=name, font='systemfont_arial', origin='160 90 0',
                        visible={'value':default,'script':f'export function update() {{ return {result}; }}'})
                   for i,(name,(default,result)) in enumerate(settings.items(),1)]
        objects[0]['pointsize'] = {'value':27,'script':'export function update() { return 42.5; }'}
        objects.append(dict(id=10,name='reader',solid=True,visible={'value':True,'script':'''let frames = 0;
            export function update(value) {
                if (++frames === 4) {
                    const layers = ['zero', 'one', 'half', 'true', 'false', 'void'];
                    console.log('LWE_VISIBILITY ' + JSON.stringify({
                        visibility: layers.map(name => thisScene.getLayer(name).visible),
                        pointsize: thisScene.getLayer('zero').pointsize
                    }));
                }
                return value;
            }'''}))
        scene = dict(camera={'eye':'0 0 1','center':'0 0 0','up':'0 1 0'},
                     general={'orthogonalprojection':{'width':320,'height':180},'clearcolor':'0 0 0'},
                     objects=objects)
        with tempfile.TemporaryDirectory(prefix='lwe-number-visibility-') as directory:
            _, output = render_scene(self, Path(directory), scene, frames=10)
        lines = [line.split('LWE_VISIBILITY ',1)[1] for line in output.splitlines() if 'LWE_VISIBILITY ' in line]
        self.assertEqual(len(lines),1,output)
        self.assertEqual(json.loads(lines[0]),dict(visibility=[True,False,True,True,False,True],pointsize=42.5))
        self.assertTrue(all(type(value) is bool for value in json.loads(lines[0])['visibility']),lines[0])


if __name__ == '__main__':
    unittest.main()
