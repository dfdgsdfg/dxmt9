import os
from pathlib import Path
import subprocess
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[2]


class StkcopControls(unittest.TestCase):
    def run_lane(self, cap=None, fail=False, locked=False, originals=True, binary=None,
                 extra_args=None, lane='day', scene_symlink=False, scene_absent=False,
                 signal=False, config_symlink=False, malformed_scene=False, already_patched=False,
                 stage_dxca=True):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            app = root / 'experiments/apps_3rd/app-d3d9-stkcop-bench/app'
            (app / 'BenchCfg').mkdir(parents=True)
            (app / '_appdata_').mkdir()
            old_result = app / '_appdata_' / f'{lane}benchmark.result'
            old_result.write_bytes(b'earlier score')
            unrelated = app / '_appdata_/other.result'
            unrelated.write_bytes(b'other scene')
            (app / 'BenchCfg/base.cfg').write_text('snd_targets 32\n')
            (app / 'BenchCfg/rspec_high.ltx').write_text('snd_targets 32\n')
            scenes = {
                'day': ('dayBenchmark.test', 'DayBenchmark'),
                'night': ('NightBenchmark.test', 'NightBenchmark'),
                'rain': ('RainBenchmark.test', 'RainBenchmark'),
                'sunshafts': ('SunShaftsBenchmark.test', 'SunShaftsBenchmark'),
            }
            for test_file, entry in scenes.values():
                (app / '_appdata_' / test_file).write_text(
                    f'[benchmark]\n{entry} = "-ltx test.ltx -start server(scene/path)"\n'
                )
            original_scene = app / '_appdata_' / scenes[lane][0]
            if malformed_scene == 'missing-start':
                original_scene.write_text('[benchmark]\nScene = "-ltx test.ltx"\n')
            elif malformed_scene == 'duplicate-start':
                original_scene.write_text('[benchmark]\nScene = "-start server(one) -start server(two)"\n')
            elif malformed_scene == 'duplicate-nojit':
                original_scene.write_text('[benchmark]\nScene = "-nojit -nojit -start server(scene/path)"\n')
            elif malformed_scene == 'late-nojit':
                original_scene.write_text('[benchmark]\nScene = "-start server(scene/path) -nojit"\n')
            profiler = app / 'gamedata/scripts/profiler.script'
            render_nojit = app / 'gamedata/shaders/r2/_00_dxmt9_nojit.s'
            if already_patched:
                original_scene.write_bytes(b'[benchmark]\r\nScene = "-nojit -start server(scene/path)"')
                profiler.parent.mkdir(parents=True)
                profiler.write_bytes(b'original profiler\r\n')
                render_nojit.parent.mkdir(parents=True)
                render_nojit.write_bytes(b'original render nojit\r\n')
            if scene_absent:
                original_scene.unlink()
                common_test = root / 'experiments/apps_3rd/app-d3d9-stkcop-bench/commondocs/CallOfPripyatBench/_appdata_'
                common_test.mkdir(parents=True)
                (common_test / scenes[lane][0]).write_text(
                    f'[benchmark]\nScene = "-ltx test.ltx -start server(scene/path)"\n'
                )
            if scene_symlink:
                original_scene.unlink()
                scene_target = root / 'original-scene.test'
                scene_target.write_bytes(b'[benchmark]\r\nScene = "-start server(scene/path)"\r\n')
                original_scene.symlink_to(scene_target)
            if originals:
                for name in ('user.ltx', 'test.ltx'):
                    (app / '_appdata_' / name).write_bytes(b'original\r\n')
            if config_symlink:
                user_config = app / '_appdata_' / 'user.ltx'
                user_config.unlink(missing_ok=True)
                config_target = root / 'original-user.ltx'
                config_target.write_bytes(b'original symlink target\r\n')
                user_config.symlink_to(config_target)
            lock = app / '.dxmt9-experiment-config-lock'
            if locked:
                lock.mkdir()
            redist = app.parent / 'redist'
            redist.mkdir()
            (redist / 'test.dll').write_bytes(b'native')
            (root / 'prefix/drive_c/windows/syswow64').mkdir(parents=True)
            launcher = root / 'launch.sh'
            launcher.write_bytes((REPO / 'experiments/launchers/app-d3d9-stkcop-bench.sh').read_bytes())
            (root / 'common.sh').write_text('''
exp_repo_root=$FIXTURE_ROOT
exp_require_var() { :; }
exp_stage_dxmt9() { :; }
exp_stage_dxca() { touch "$FIXTURE_ROOT/dxca-staged"; }
exp_run_wine_binary() {
  printf '%s\\0' "$DXMT9_EXPERIMENT_WORKDIR" "$@" > "$FIXTURE_ROOT/invocation.bin"
  cp -P "$DXMT9_EXPERIMENT_WORKDIR/_appdata_/$6" "$FIXTURE_ROOT/scene-during.test"
  cp "$DXMT9_EXPERIMENT_WORKDIR/gamedata/scripts/profiler.script" "$FIXTURE_ROOT/profiler-during.script"
  cp "$DXMT9_EXPERIMENT_WORKDIR/gamedata/shaders/r2/_00_dxmt9_nojit.s" "$FIXTURE_ROOT/render-nojit-during.s"
  if [[ "$FIXTURE_FAIL" == 1 ]]; then return 7; fi
  printf 'result' > "$DXMT9_EXPERIMENT_WORKDIR/_appdata_/${DXMT9_STKCOP_LANE}benchmark.result"
  if [[ "$FIXTURE_SIGNAL" == 1 ]]; then kill -TERM $$; fi
}
''')
            env = {k:v for k,v in os.environ.items() if not k.startswith('DXMT')}
            env.update(FIXTURE_ROOT=str(root), FIXTURE_FAIL=str(int(fail)),
                       FIXTURE_SIGNAL=str(int(signal)),
                       DXMT9_EXPERIMENT_PREFIX=str(root/'prefix'),
                       DXMT9_EXPERIMENT_BINARY=binary or str(app/'bin_test/xrEngine.exe'),
                       DXMT9_EXPERIMENT_OUTPUT_DIR=str(root/'out'))
            if cap is not None:
                env['DXMT9_STKCOP_SND_TARGETS'] = cap
            if not stage_dxca:
                env['DXMT9_STKCOP_USE_DXCA'] = '0'
            if extra_args is not None:
                env['DXMT9_STKCOP_EXTRA_ARGS'] = extra_args
            env['DXMT9_STKCOP_LANE'] = lane
            proc = subprocess.run(['bash', str(launcher)], env=env, capture_output=True, text=True)
            self.assertEqual(old_result.read_bytes(), b'earlier score')
            self.assertEqual(unrelated.read_bytes(), b'other scene')
            self.assertFalse((root/'out/other.result').exists())
            if proc.returncode == 0:
                self.assertEqual((root/'out'/old_result.name).read_bytes(), b'result')
            elif fail or malformed_scene:
                self.assertFalse((root/'out'/old_result.name).exists())
            for name in ('user.ltx', 'test.ltx'):
                path = app/'_appdata_'/name
                if originals:
                    if name == 'user.ltx' and config_symlink:
                        self.assertTrue(path.is_symlink(), proc.stderr)
                        self.assertEqual(path.read_bytes(), b'original symlink target\r\n', proc.stderr)
                    else:
                        self.assertEqual(path.read_bytes(), b'original\r\n', proc.stderr)
                else:
                    self.assertFalse(path.exists(), proc.stderr)
            if already_patched:
                self.assertEqual(profiler.read_bytes(), b'original profiler\r\n')
                self.assertEqual(render_nojit.read_bytes(), b'original render nojit\r\n')
            else:
                self.assertFalse(profiler.exists(), proc.stderr)
                self.assertFalse(profiler.parent.exists(), proc.stderr)
                self.assertFalse(render_nojit.exists(), proc.stderr)
                self.assertFalse(render_nojit.parent.exists(), proc.stderr)
                self.assertFalse(render_nojit.parent.parent.exists(), proc.stderr)
            self.assertEqual(lock.exists(), locked, proc.stderr)
            invocation = root/'invocation.bin'
            scene_file = {
                'day': 'dayBenchmark.test', 'night': 'NightBenchmark.test',
                'rain': 'RainBenchmark.test', 'sunshafts': 'SunShaftsBenchmark.test',
            }[lane]
            scene_path = app/'_appdata_'/scene_file
            if invocation.exists():
                self.assertEqual((root/'dxca-staged').exists(), stage_dxca)
                self.assertIn(b'-nojit -start server(scene/path)', (root/'scene-during.test').read_bytes())
                self.assertEqual((root/'scene-during.test').read_bytes().count(b'-nojit'), 1)
                hook = (root/'profiler-during.script').read_text()
                self.assertIn('[stkcop] profiler hook skipped, jit=', hook)
                self.assertIn('.. type(rawget(globals, "jit"))', hook)
                self.assertIn('.. type(rawget(globals, "debug"))', hook)
                self.assertIn('j.off()', (root/'render-nojit-during.s').read_text())
                if scene_symlink:
                    self.assertTrue(scene_path.is_symlink())
                    self.assertEqual(scene_path.read_bytes(), b'[benchmark]\r\nScene = "-start server(scene/path)"\r\n')
                elif scene_absent:
                    self.assertFalse(scene_path.exists())
                elif already_patched:
                    self.assertEqual(scene_path.read_bytes(), b'[benchmark]\r\nScene = "-nojit -start server(scene/path)"')
                else:
                    self.assertNotIn('-nojit', scene_path.read_text())
                self.assertIn(f'lane={lane} via {scene_file}', proc.stdout)
                controls = (root/'out/stkcop-controls.txt').read_text()
                self.assertIn(f'lane={lane}\nscene_test={scene_file}\n', controls)
                self.assertIn('process_nojit=true\nscene_nojit=true\n', controls)
                self.assertIn('[stkcop] jit/debug marker', controls)
                expected_args = [
                    str(app).encode(), env['DXMT9_EXPERIMENT_BINARY'].encode(),
                    b'-ltx', b'test.ltx', b'-silent_error_mode',
                    b'-openautomate', scene_file.encode(),
                ]
                effective_extra = '-max-threads 2' if extra_args is None else extra_args
                expected_args.extend(
                    tok.encode() for tok in effective_extra.split() if tok != '-nojit'
                )
                expected_args.append(b'-nojit')
                self.assertEqual(invocation.read_bytes().split(b'\0')[:-1], expected_args, proc.stderr)
            elif not locked and not malformed_scene and cap not in ('0', '3', '33', 'abc', '16\nsnd_volume_eff 0'):
                self.fail(f'launcher did not dispatch: {proc.stderr}')
            config = root/'out/stkcop-requested.ltx'
            return proc.returncode, config.read_text() if config.exists() else ''

    def test_cap_and_baseline(self):
        self.assertTrue(self.run_lane('16')[1].endswith('snd_targets 16\n'))
        # Default launcher applies -max-threads 2, snd_efx off, and preserves preset snd_targets.
        code, config = self.run_lane()
        self.assertEqual(code, 0)
        self.assertIn('snd_efx off\n', config)
        self.assertNotIn('snd_targets 4', config)
        self.assertNotIn('snd_targets 16', config)
        # Explicit extra_args are forwarded verbatim to xrEngine.exe.
        code_cap, config_cap = self.run_lane(cap='4', extra_args='-max-threads 2')
        self.assertEqual(code_cap, 0)
        self.assertTrue(config_cap.endswith('snd_targets 4\n'))
        # Empty string explicitly opts out back to unrestricted threads.
        code_optout, config_optout = self.run_lane(cap='', extra_args='')
        self.assertEqual(code_optout, 0)
        self.assertIn('snd_efx off\n', config_optout)
        self.assertNotIn('snd_targets 4', config_optout)
        self.assertNotIn('snd_targets 16', config_optout)

    def test_dxca_staging_opt_out(self):
        self.assertEqual(self.run_lane(stage_dxca=False)[0], 0)

    def test_failure_and_absence_restore(self):
        self.assertEqual(self.run_lane('16', fail=True)[0], 7)
        self.assertEqual(self.run_lane('16', originals=False)[0], 0)

    def test_invalid_and_locked(self):
        for value in ('0', '3', '33', 'abc', '16\nsnd_volume_eff 0'):
            self.assertEqual(self.run_lane(value)[0], 2)
        self.assertEqual(self.run_lane('16', locked=True)[0], 2)

    def test_binary_override_preserves_workdir_arguments_and_config(self):
        self.assertEqual(self.run_lane(binary='/private diagnostic/bin_test/xrEngine.exe')[0], 0)
        self.assertEqual(self.run_lane(binary='/private diagnostic/bin_test/xrEngine.exe', fail=True)[0], 7)

    def test_nojit_is_applied_to_each_selected_native_scene(self):
        for lane in ('day', 'night', 'rain', 'sunshafts'):
            with self.subTest(lane=lane):
                self.assertEqual(self.run_lane(lane=lane)[0], 0)

    def test_selected_scene_symlink_is_restored_after_failure(self):
        self.assertEqual(self.run_lane(lane='night', fail=True, scene_symlink=True)[0], 7)

    def test_absent_scene_is_restored_after_signal(self):
        self.assertEqual(self.run_lane(lane='rain', scene_absent=True, signal=True)[0], 143)

    def test_config_symlink_is_restored(self):
        self.assertEqual(self.run_lane(config_symlink=True)[0], 0)

    def test_process_nojit_is_deduplicated(self):
        code, _ = self.run_lane(extra_args='-nojit -max-threads 2 -nojit')
        self.assertEqual(code, 0)

    def test_existing_scene_nojit_and_profiler_are_preserved(self):
        self.assertEqual(self.run_lane(already_patched=True)[0], 0)
        self.assertEqual(self.run_lane(already_patched=True, fail=True)[0], 7)

    def test_scene_without_start_server_fails_and_restores(self):
        self.assertEqual(self.run_lane(malformed_scene='missing-start')[0], 2)

    def test_scene_must_have_one_start_and_one_pre_start_nojit(self):
        for malformed in ('duplicate-start', 'duplicate-nojit', 'late-nojit'):
            with self.subTest(malformed=malformed):
                self.assertEqual(self.run_lane(malformed_scene=malformed)[0], 2)


if __name__ == '__main__':
    unittest.main()
