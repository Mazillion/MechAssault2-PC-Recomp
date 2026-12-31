"""RecompLauncher setup over an installed copy of this ZIP (1.2.8, from 2.0 1e55d06a; 1.2.8 has no capital maps or shadows).

Run from tests/installer with py -3.13 -B -m unittest test_zip_repair.
The kit, installation and player files are tiny fixtures. Neither the installer
engine nor the window runs. Only the launcher's decisions and local copies run.
"""
import io, json, os, sys, tempfile, types, unittest
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import isolate  # noqa: E402  (before the installer, never the real Local AppData)


def local_env(path):
    return {'LOCALAPPDATA': os.fspath(path)}


sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'kit' / 'installer'))
import install, precheck, selfupdate, gui  # noqa: E402

EXE, XBE, MGF = precheck.INSTALL_FILES
REPORT, EDITOR, SDL = 'MA2 Report.exe', 'MA2 Scenario Editor.exe', 'SDL3.dll'
FF, CRT = 'avcodec-63.dll', 'vcruntime140.dll'
INI, DEFAULT = 'pc_settings.ini', 'pc_settings.default.ini'
DOC, LICENSE = 'Docs/Changelog.txt', 'Licenses/LICENSE.txt'
SOUND = 'pc_assets/dsp_params.ndsp'
OPTIONAL = ('pc_assets/shader-seed.pack', 'pc_assets/shader-seed.json', 'pc_assets/shader-levels.txt')
ALREADY = 'progress 1 Already built'


def put(root, name, data):
    path = root / name
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


class ZipRepair(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(self.enterContext(tempfile.TemporaryDirectory(prefix='ma2 zip repair '))).resolve()
        self.enterContext(mock.patch.dict(os.environ, local_env(self.tmp / 'local')))
        self.enterContext(mock.patch.object(selfupdate, '_switched_off', False))
        self.kit, self.d = self.tmp / 'Setup', self.tmp / 'MechAssault 2 Expanded'
        package = {
            'report/' + REPORT: b'MZ report tool', 'editor/' + EDITOR: b'MZ editor',
            'defaults/SDL3/' + SDL: b'MZ sdl3', 'defaults/' + INI: b'[Settings]\r\nVSync=2\r\n',
            'defaults/README.txt': b'Read me {{VERSION}}\r\nmore', 'defaults/Controls.txt': b'Controls\r\n',
            'defaults/' + DOC: b'Changes in {{VERSION}}\r\n{{BUILD}}', 'defaults/' + LICENSE: b'Licence {{VERSION}}',
        }
        for name, data in package.items():
            put(self.kit, name, data)
        self.enterContext(mock.patch.object(install, 'KIT', self.kit))
        self.shipped = {n.lower() for n in package}
        self.enterContext(mock.patch.object(install, 'KIT_FILES', self.shipped))
        self.original = {
            EXE: b'MZ game', XBE: b'xbe', MGF: b'menus', INI: package['defaults/' + INI], DEFAULT: b'new defaults',
            REPORT: package['report/' + REPORT], EDITOR: package['editor/' + EDITOR], SDL: package['defaults/SDL3/' + SDL],
            'README.txt': install.render_doc(package['defaults/README.txt']), 'Controls.txt': package['defaults/Controls.txt'],
            DOC: install.render_doc(package['defaults/' + DOC]), LICENSE: package['defaults/' + LICENSE],
            'pc_assets/cache.version': b'PC2-1\r\n', 'pc_assets/qte-glyphs.txt': b'glyphs', SOUND: b'sound',
        }
        for name in (*install.FFMPEG_DLLS, CRT, *OPTIONAL):
            self.original[name] = name.encode('ascii')
        for name, data in self.original.items():
            put(self.d, name, data)
        stamp = dict(kit_id=install.KIT_ID, version=install.VERSION, built_sha256=install.sha256(self.d / EXE),
                     managed_by='recomplauncher')
        (self.d / precheck.STAMP).write_text(json.dumps(stamp), encoding='utf-8')
        self.manifest = install.write_manifest(self.d)
        self.record = self.d / install.MANIFEST
        self.mine = {'Docs/my notes.txt': b'mine', 'my-mod.dll': b'MZ mod', 'pc_assets/my list.txt': b'notes'}
        for name, data in self.mine.items():
            put(self.d, name, data)
        self.runs = []
        self.enterContext(mock.patch.object(install.Installer, 'run', lambda inst: self.update_run(inst)))
        self.window = mock.Mock(return_value={'last': None, 'ran': False})
        self.enterContext(mock.patch.dict(sys.modules, gui=types.SimpleNamespace(launcher_window=self.window)))

    def update_run(self, inst):
        """The update Repair runs, without building: it brings FFmpeg back (kept or downloaded), as a real one does (1.2.8: the game
        is linked to FFmpeg, so a setup that ends without it stops)."""
        self.runs.append(inst)
        for name in install.FFMPEG_DLLS:
            if not (self.d / name).is_file() or (self.d / name).read_bytes() != self.original[name]: put(self.d, name, self.original[name])

    def launch(self, window=False, textures=(), expected=0):
        a = types.SimpleNamespace(dest=str(self.d), xiso=None, textures=list(textures), videos=False, window=window,
                                  jobs=None, keep_work=False, allow_cpu=False, install_build_tools=False, vs=None,
                                  no_merge_settings=False, switch_textures=False, low_priority=False, no_keep_build=False,
                                  clean_build=False, until=None, recomplauncher=True, no_shader_seed=False, shader_seed=False)
        out, err = io.StringIO(), io.StringIO()
        self.runs.clear()
        with redirect_stdout(out), redirect_stderr(err):
            code = install.run_launcher(a, list(textures))
        self.assertEqual(code, expected, out.getvalue() + err.getvalue())
        for name, data in self.mine.items():
            self.assertEqual((self.d / name).read_bytes(), data, name)
        return out.getvalue().splitlines(), err.getvalue()

    def built(self):
        lines, err = self.launch()
        self.assertEqual((lines[-1], self.runs), (ALREADY, []), (lines, err))

    def repair(self, update=False, window=False):
        lines, err = self.launch(window)
        self.assertNotIn('Already built', '\n'.join(lines) + err)
        self.assertEqual([(i.update, i.launcher) for i in self.runs], [(True, True)] if update else [], (lines, err))
        return lines, err

    def test_whole_install_and_same_size_binary_edits(self):
        self.built()
        for name in (REPORT, SDL, FF, CRT):
            data = b'x' * len(self.original[name])
            put(self.d, name, data)
            self.built()
            self.assertEqual((self.d / name).read_bytes(), data)

    def test_missing_package_files_are_replaced_without_running_setup(self):
        for name in (REPORT, SDL, EDITOR, 'README.txt', 'Controls.txt', DOC, LICENSE):
            with self.subTest(name=name):
                self.assertIn(name, self.manifest['files'])
                (self.d / name).unlink()
                self.repair()
                self.assertEqual((self.d / name).read_bytes(), self.original[name])
                self.built()

    def test_short_packages_and_missing_directory_are_repaired_together(self):
        put(self.d, REPORT, b'MZ')
        put(self.d, SDL, b'')
        (self.d / LICENSE).unlink()
        (self.d / LICENSE).parent.rmdir()
        self.repair()
        for name in (REPORT, SDL, LICENSE):
            self.assertEqual((self.d / name).read_bytes(), self.original[name])
        self.built()

    def test_preserve_edits_and_absent_default_even_during_repair(self):
        edits = {INI: b'[Mine]\r\n', DOC: b'my changes', 'README.txt': b'', LICENSE: b'notes'}
        for name, data in edits.items():
            put(self.d, name, data)
        self.assertIn(DEFAULT, self.manifest['files'])
        (self.d / DEFAULT).unlink()
        self.built()
        (self.d / REPORT).unlink()
        self.repair()
        self.assertEqual((self.d / REPORT).read_bytes(), self.original[REPORT])
        for name, data in edits.items():
            self.assertEqual((self.d / name).read_bytes(), data)
        self.assertFalse((self.d / DEFAULT).exists())

    def test_missing_or_unusable_list_keeps_the_existing_launcher_plan(self):
        (self.d / REPORT).unlink()
        m = self.manifest
        for label, text in [('missing', None), ('truncated', '{"files":'), ('old kit', json.dumps(dict(m, kit_id='older'))),
                            ('schema', json.dumps(dict(m, schema=-1))), ('bad entries', json.dumps(dict(m, files={REPORT: 'x'}))),
                            ('empty', json.dumps(dict(m, files={})))]:
            with self.subTest(label=label):
                self.record.unlink(missing_ok=True)
                if text is not None:
                    self.record.write_text(text, encoding='utf-8')
                self.built()
                self.assertFalse((self.d / REPORT).exists())

    def test_required_generated_files_go_through_one_normal_update(self):
        for name in (FF, 'pc_assets/cache.version', 'pc_assets/qte-glyphs.txt', SOUND, INI):
            with self.subTest(name=name):
                self.assertIn(name, self.manifest['files'])
                (self.d / name).unlink()
                try:
                    self.repair(update=True)
                finally:
                    put(self.d, name, self.original[name])
        put(self.d, FF, b'MZ')
        self.repair(update=True)

    def test_required_startup_files_checked_again_after_the_single_attempt(self):
        for name in (EXE, MGF, CRT):
            with self.subTest(name=name):
                put(self.d, name, b'M')
                lines, _ = self.launch(expected=1)
                self.assertIn(name, lines[-1])
                self.assertEqual([i.update for i in self.runs], [True])
                (self.d / name).unlink()
                def restore(inst):
                    self.runs.append(inst)
                    put(self.d, name, self.original[name])
                with mock.patch.object(install.Installer, 'run', restore):
                    lines, _ = self.repair(update=True)
                self.assertEqual(lines[-1], 'progress 1 Ready to play')

    def test_rebuilt_program_can_change_size_but_an_omission_is_still_reported(self):
        (self.d / EXE).unlink()
        (self.d / REPORT).unlink()
        def rebuild(inst):
            self.runs.append(inst)
            put(self.d, EXE, b'MZ a newly built program')
            install.write_manifest(self.d)
        with mock.patch.object(install.Installer, 'run', rebuild):
            lines, _ = self.repair(update=True)
        self.assertNotIn(EXE, lines[-1])
        self.assertIn(REPORT, lines[-1])

    # 1.2.8 (review): a run whose list can't be trusted never ends on "Already built"
    def test_unreadable_saved_progress_is_named_and_never_already_built(self):
        (self.d / REPORT).unlink()
        put(self.d, '_work/state.json', b'{"done": [')
        lines, err = self.launch(expected=1)
        self.assertNotIn('Already built', '\n'.join(lines) + err)
        self.assertIn('did not finish', lines[-1]); self.assertIn('state.json', lines[-1]); self.assertEqual(self.runs, [])

    def test_a_cut_off_going_back_is_named_and_never_already_built(self):
        put(self.d, EXE + '.rollback-new', b'MZ newer')
        (self.d / REPORT).unlink()                         # a file of the install is missing: the leftover counts
        lines, err = self.launch(expected=1)
        self.assertNotIn('Already built', '\n'.join(lines) + err)
        self.assertIn(EXE + '.rollback-new', lines[-1]); self.assertEqual(self.runs, [])
        self.assertTrue((self.d / (EXE + '.rollback-new')).is_file())          # never deleted by the setup

    def test_a_leftover_beside_a_complete_install_is_only_a_file(self):
        put(self.d, EXE + '.rollback-new', b'MZ newer')       # e.g. after the Repair: every listed file is there again
        self.built()
        self.assertTrue((self.d / (EXE + '.rollback-new')).is_file())

    def test_the_window_opens_for_an_unfinished_run_and_closing_it_stops(self):
        (self.d / REPORT).unlink()
        put(self.d, '_work/state.json', b'{"done": [')
        lines, err = self.launch(window=True, expected=1)
        self.assertEqual(self.window.call_count, 1)          # its Repair is offered
        self.assertNotIn('Already built', '\n'.join(lines) + err)
        self.assertIn('did not finish', lines[-1]); self.assertIn('state.json', lines[-1])
        def repaired(*a, **k):                              # the window's Repair: the record is finished, the file is back
            (self.d / '_work' / 'state.json').unlink(); put(self.d, REPORT, self.original[REPORT]); return {'last': None, 'ran': True}
        self.window.side_effect = repaired
        lines, _ = self.launch(window=True)
        self.assertEqual(lines[-1], 'progress 1 Ready to play')

    def test_ffmpeg_still_missing_after_the_update_stops(self):
        (self.d / FF).unlink()
        with mock.patch.object(install.Installer, 'run', lambda inst: self.runs.append(inst)):    # an update that doesn't bring it back
            lines, _ = self.launch(expected=1)
        self.assertEqual([i.update for i in self.runs], [True]); self.assertIn(FF, lines[-1])

    def test_a_resumed_run_that_leaves_the_old_version_is_never_ready(self):
        # 1.2.8 (second read): a 1.2.7 run whose core finished but whose extras did not leaves state.json; the hidden 1.2.8 setup
        # resumed it, trusted the old core and said "Ready to play" with 1.2.7 still installed. Now it checks as the window does.
        stamp = json.loads((self.d / precheck.STAMP).read_text(encoding='utf-8')); stamp['kit_id'] = 'a56ae282e6dd820b'; stamp['version'] = '2026.12.15'   # 1.2.7's
        (self.d / precheck.STAMP).write_text(json.dumps(stamp), encoding='utf-8')
        put(self.d, '_work/state.json', json.dumps({'done': ['check', 'core'], 'core_done': True}).encode('ascii'))
        def resumed(inst):                          # the old run's core is trusted; the state is retired, the old stamp stays
            self.runs.append(inst); (self.d / '_work' / 'state.json').unlink()
        with mock.patch.object(install.Installer, 'run', resumed):
            lines, err = self.launch(expected=1)
        self.assertEqual(len(self.runs), 0)               # third read: stopped before it runs (its core is not this version's)
        self.assertNotIn('Ready to play', '\n'.join(lines))
        self.assertTrue(lines[-1].endswith(install.LAUNCHER_STOPPED), lines[-1])

    def test_an_extras_only_resume_on_an_unvouched_game_never_stamps_it(self):
        # 1.2.8 (third read): core done in the saved run, but the stamp is missing, unreadable or of another kit: the run is never
        # resumed (it would write this version's stamp on a core it did not build), nothing is written, and Setup again is asked for.
        stamp_file = self.d / precheck.STAMP
        good = stamp_file.read_bytes()
        for stamp in (None, b'{"kit_id": ', json.dumps({'kit_id': 'a56ae282e6dd820b', 'version': '2026.12.15'}).encode('ascii')):
            for done in ({'core_done': True}, {'addons_only': True}):
                if stamp is None: stamp_file.unlink(missing_ok=True)
                else: stamp_file.write_bytes(stamp)
                put(self.d, '_work/state.json', json.dumps(dict(done=['check'], **done)).encode('ascii'))
                with mock.patch.object(install.Installer, 'run', lambda inst: self.fail('resumed')):
                    lines, _ = self.launch(expected=1)
                self.assertTrue(lines[-1].endswith(install.LAUNCHER_STOPPED), lines[-1])
                self.assertEqual(stamp_file.read_bytes() if stamp is not None else stamp_file.exists(), stamp if stamp is not None else False)
        stamp_file.write_bytes(good)
        put(self.d, '_work/state.json', json.dumps({'done': ['check'], 'addons_only': True}).encode('ascii'))
        self.assertFalse(install.launcher_core_unproven(self.d))           # this version's own add-on run resumes as before

    def test_optional_content_failing_is_exit_2_only_with_this_version_installed(self):
        def extras_fail(inst):
            self.runs.append(inst)          # as the engine does: state.json stays so Resume runs only the optional steps
            put(self.d, '_work/state.json', json.dumps({'done': ['check'], 'core_done': True}).encode('ascii'))
            raise install.Stop('No textures.', 'extras')
        with mock.patch.object(install.Installer, 'run', extras_fail):
            self.launch(textures=['2x'], expected=2)
            stamp = json.loads((self.d / precheck.STAMP).read_text(encoding='utf-8')); stamp['kit_id'] = 'a56ae282e6dd820b'
            (self.d / precheck.STAMP).write_text(json.dumps(stamp), encoding='utf-8')
            lines, _ = self.launch(textures=['2x'], expected=1)
        self.assertTrue(lines[-1].endswith(install.LAUNCHER_STOPPED), lines[-1])

    def test_a_resumed_run_that_finishes_this_version_is_ready(self):
        put(self.d, '_work/state.json', json.dumps({'done': ['check']}).encode('ascii'))
        def resumed(inst):
            self.runs.append(inst); (self.d / '_work' / 'state.json').unlink()
        with mock.patch.object(install.Installer, 'run', resumed):
            lines, _ = self.launch()
        self.assertEqual(lines[-1], 'progress 1 Ready to play')

    def test_saved_progress_that_cannot_be_read_beside_an_install_is_none(self):
        state = self.d / '_work' / 'state.json'
        put(self.d, '_work/state.json', b'{"done": [')
        self.assertIsInstance(install.progress_unreadable(self.d, state), ValueError)
        state.write_text('{"done": ["check"]}', encoding='utf-8')
        self.assertIsNone(install.progress_unreadable(self.d, state))       # readable: resumed as before
        bare = self.tmp / 'fresh'; put(bare, '_work/state.json', b'{"done": [')
        self.assertIsNone(install.progress_unreadable(bare, bare / '_work' / 'state.json'))   # no game beside it: as before

    def test_another_setup_has_the_folder(self):
        (self.d / REPORT).unlink()
        with mock.patch.object(install.FolderGuard, 'acquire', return_value=False):
            self.launch(expected=1)
        self.assertFalse((self.d / REPORT).exists())
        self.assertFalse(self.runs)

    def test_repair_takes_precedence_over_a_new_tick_in_the_window(self):
        def action():
            self.launch(window=True, textures=['2x'])
            app = types.SimpleNamespace(mode='maintain', lw={'ran': False}, new_extras=lambda: True,
                                        gone=lambda: [], launcher={'report': self.window.call_args.kwargs['report']})
            return gui.App.action(app)
        self.assertEqual(action(), 'addons')
        (self.d / SOUND).unlink()
        self.assertEqual(action(), 'repair')

    def test_locally_built_editor_cannot_be_restored_from_a_leftover_in_setup(self):
        self.shipped.remove(('editor/' + EDITOR).lower())
        (self.d / EDITOR).unlink()
        (self.kit / 'editor' / EDITOR).unlink()
        self.repair(update=True)
        put(self.kit, 'editor/' + EDITOR, b'MZ leftover')
        self.repair(update=True)
        self.assertFalse((self.d / EDITOR).exists())

    def test_mixed_faults_require_just_one_update(self):
        for name in (EDITOR, REPORT, DOC, FF, SOUND):
            (self.d / name).unlink()
        put(self.d, INI, b'personal settings')
        self.repair(update=True)
        self.assertEqual((self.d / INI).read_bytes(), b'personal settings')

    def test_optional_files_are_not_new_repair_triggers(self):
        for name in OPTIONAL:
            (self.d / name).unlink()
        self.built()
        self.launch(textures=['2x'])
        self.assertEqual([(i.update, i.launcher) for i in self.runs], [(False, True)])

    def test_forged_names_cannot_reach_outside_or_repair_player_files(self):
        outside = self.tmp / 'Other' / REPORT
        put(self.tmp, 'Other/' + REPORT, b'mine')
        names = ('../Other/' + REPORT, str(outside), 'Docs/../../Other/' + REPORT,
                 'Docs/../' + REPORT, 'my-mod.dll', 'Docs/my notes.txt', 'pc_assets/my list.txt')
        m = dict(self.manifest, files={**self.manifest['files'], **dict.fromkeys(names, self.manifest['files'][REPORT])})
        self.record.write_text(json.dumps(m), encoding='utf-8')
        self.built()
        self.assertEqual(outside.read_bytes(), b'mine')

    @unittest.skipUnless(os.name == 'nt', 'Windows junction')
    def test_a_linked_document_folder_is_never_followed(self):
        import _winapi
        away = self.tmp / 'Other documents'
        docs = self.d / 'Docs'
        docs.rename(away)
        (away / Path(DOC).name).unlink()
        self.mine.pop('Docs/my notes.txt')
        _winapi.CreateJunction(str(away), str(docs))
        try:
            self.built()
            self.assertFalse((away / Path(DOC).name).exists())
            self.assertEqual((away / 'my notes.txt').read_bytes(), b'mine')
        finally:
            if docs.is_junction():
                docs.rmdir()

    def test_unwritable_or_removed_again_named_once_and_playable(self):
        path = self.d / REPORT
        real = install.write_whole
        for blocked in (True, False):
            with self.subTest(blocked=blocked):
                path.unlink(missing_ok=True)
                attempts = []
                def write(dst, *args, **kw):
                    if Path(dst) != path:
                        return real(dst, *args, **kw)
                    attempts.append(dst)
                    if blocked:
                        raise PermissionError(13, 'access denied', str(path))
                    real(dst, *args, **kw)
                    path.unlink()
                with mock.patch.object(install, 'write_whole', write):
                    lines, err = self.repair()
                self.assertEqual(len(attempts), 1)
                self.assertFalse(path.exists())
                self.assertIn(REPORT, lines[-1])
                self.assertNotRegex(lines[-1] + err, r'(?i)disable|turn off|switch off|traceback|exception')
                self.assertIn(REPORT, install.read_manifest(self.d)['files'])
        self.repair()
        self.assertEqual(path.read_bytes(), self.original[REPORT])

    def test_window_closed_without_running_setup(self):
        lines, err = self.launch(window=True)
        self.assertEqual(lines[-1], ALREADY, err)
        (self.d / REPORT).unlink()
        lines, _ = self.repair(window=True)
        self.assertEqual((self.d / REPORT).read_bytes(), self.original[REPORT])
        self.assertEqual(lines[-1], 'progress 1 Ready to play')
        (self.d / FF).unlink()
        lines, err = self.launch(window=True, expected=1)     # closed without Repair: the game can't start without FFmpeg
        self.assertNotIn('Already built', '\n'.join(lines) + err); self.assertIn(FF, lines[-1])
        self.assertEqual(self.window.call_count, 3)


if __name__ == '__main__':
    unittest.main()
