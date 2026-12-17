"""The generated wrapper must coexist with an installed glass preset."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import tomllib
import unittest

ROOT = Path(__file__).resolve().parents[2]


class GlassSessionTests(unittest.TestCase):
    def test_existing_glass_and_preserved_wrapper(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root/'tools').mkdir()
            shutil.copy(ROOT/'tools/glass-session', root/'tools/glass-session')
            shutil.copytree(ROOT/'examples/effects/backdrop/glass', root/'examples/effects/backdrop/glass')
            binary = root/'build-debug/umbriel'
            binary.parent.mkdir()
            binary.write_text('#!/bin/sh\nexit 0\n')
            binary.chmod(0o755)
            production = root/'config/umbriel/config.toml'
            production.parent.mkdir(parents=True)
            production.write_text('[effects.preset.glass]\nkind = "backdrop"\nshader = "installed.glsl"\n')
            env = dict(os.environ, XDG_CONFIG_HOME=str(production.parent.parent))
            command = [str(root/'tools/glass-session'), '--check']
            subprocess.run(command, env=env, check=True, capture_output=True)
            wrapper = root/'build-debug/glass-session/config.toml'
            document = tomllib.loads(wrapper.read_text())
            self.assertEqual(document['include']['files'], [str(production)])
            presets = document['effects']['preset']
            installed = tomllib.loads(production.read_text())['effects']['preset']
            self.assertFalse(presets.keys() & installed.keys())
            preset = presets['glass-session']
            shader = preset.get('shader') or preset['passes'][0]['shader']
            self.assertEqual(Path(shader), root/'examples/effects/backdrop/glass/shader.glsl')
            for rule in document['window_rule']:
                if 'backdrop_effect' in rule:
                    self.assertIn(rule['backdrop_effect'], presets)
            # Running the launcher again must retain the user's local rules.
            edited = wrapper.read_text() + '\n# local override\n'
            wrapper.write_text(edited)
            subprocess.run(command, env=env, check=True, capture_output=True)
            self.assertEqual(wrapper.read_text(), edited)


if __name__ == '__main__':
    unittest.main()
