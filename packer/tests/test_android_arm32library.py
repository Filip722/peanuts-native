"""ARM32 games in the normal library (the arm32ag test app): javac compiles Arm32Detect and the classes it reads with a stub BuildConfig and app/src/jvmtest's
Arm32LibraryJvmTest (its header): one detection rule for a game folder, a direct NSP/XCI folder and a .nup, judged by the newest version. Skipped without a JDK."""
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
SRC = REPO / 'app/src/main/java/dev/peanuts/app'
TEST = REPO / 'app/src/jvmtest/java/dev/peanuts/app/Arm32LibraryJvmTest.java'
ONDEVICE = REPO / 'app/src/ondevice/java/dev/peanuts/app'
MAIN = REPO / 'app/src/main/java/dev/peanuts/app'
UI = REPO / 'app/src/main/java/dev/peanuts/ui'

STUB = '''package dev.peanuts.app;
public final class BuildConfig {
    public static final String NX_PROFILES = "";
    public static final boolean NX_ARM32_PREPARED = true;
    public static final String NX_ARM32_TITLES = "0100F4C009322000";
    public static final String NX_DMSH_VK_CHAIN = "c0ffee000001", NX_DMSH_VK_ABI = "abc123abc123", NX_DMSH_VK_ABI_COMPAT = "";
    public static final String NX_ARM32_ENCODER = "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff";
}
'''


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class Arm32LibraryJvm(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp(prefix='arm32library_'))
        (cls.tmp / 'stub').mkdir()
        (cls.tmp / 'stub/BuildConfig.java').write_text(STUB)
        srcs = [SRC / f'{n}.java' for n in ('Arm32Detect', 'Arm32Card', 'Arm32Saves', 'Arm32Store', 'Arm32Package', 'BuildCheck', 'DumpLayout', 'RomfsCheck', 'GameList', 'Frontend', 'Nup', 'Nsp', 'Zstd', 'Pack', 'Profile', 'ShaderLibs')]
        r = subprocess.run(['javac', '-Xlint:all,-try', '-Werror', '-d', str(cls.tmp / 'classes'), *map(str, srcs), str(ONDEVICE / 'Arm32Steps.java'), str(TEST), str(cls.tmp / 'stub/BuildConfig.java')],
                           capture_output=True, text=True)
        assert r.returncode == 0, r.stdout + r.stderr

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def java(self, *args):
        return subprocess.run(['java', '-cp', str(self.tmp / 'classes'), 'dev.peanuts.app.Arm32LibraryJvmTest', *map(str, args)], capture_output=True, text=True)

    def test_detect(self):
        run = self.tmp / 'detect'
        run.mkdir()
        r = self.java('detect', REPO, run, sys.executable)
        self.assertEqual(r.returncode, 0, r.stdout[-3000:] + r.stderr[-3000:])
        self.assertRegex(r.stdout, r'^ok \d+')

    def test_card(self):
        r = self.java('card')
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertRegex(r.stdout, r'^ok \d+')

    def test_saves(self):
        run = self.tmp / 'saves'
        run.mkdir()
        r = self.java('saves', run)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertRegex(r.stdout, r'^ok \d+')

    def test_steps(self):
        r = self.java('steps')
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertRegex(r.stdout, r'^ok \d+')

    def test_encoder(self):
        run = self.tmp / 'encoder'
        run.mkdir()
        r = self.java('encoder', run)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertRegex(r.stdout, r'^ok \d+')


def body(src, head):
    """The text of the method that starts with head, to its closing brace at the same indent"""
    i = src.index(head)
    indent = src.rfind('\n', 0, i)
    pad = src[indent + 1:i]
    end = src.index('\n' + pad + '}', i)
    return src[i:end]


class JobKind(unittest.TestCase):
    """Job.java's kind: absent reads as ARM64; an ARM32 job runs check, code and shaders and keeps every ARM64 step list and weight as it was"""
    src = (ONDEVICE / 'Job.java').read_text(encoding='utf-8')

    def test_no_kind_is_arm64(self):
        self.assertIn('optString("kind", "")', self.src)
        self.assertIn('static final String KIND_ARM32 = "arm32";', self.src)

    def test_arm64_steps_unchanged(self):
        self.assertIn('static final String[] STEPS = {"identify", "rewrite", "split", "shaders", "pack"};', self.src)
        self.assertIn('private static final int[] WEIGHT = {1, 5, 12, 78, 4};', self.src)
        self.assertIn('STEP_TEXT = {"Checking the game files", "Converting the game\'s code", "Finding the shaders", "Making shaders for this phone", "Finishing up"};', self.src)

    def test_create_arm32(self):
        b = body(self.src, 'static Job createArm32(')
        self.assertIn('create(r, buildDir)', b)
        self.assertIn('KIND_ARM32', b)
        self.assertIn('if (!Arm32Steps.runs(i)) j.stepState(STEPS[i], "done");', b)   # split and pack are not ARM32 steps
        self.assertIn('"own_pack", false', b)

    def test_arm32_keeps_its_outputs(self):
        """dropMissing and resetChainSteps read ARM64 pack outputs: an ARM32 job never has them, so neither touches it"""
        self.assertIn('if (arm32()) return new java.util.ArrayList<>();', body(self.src, 'synchronized java.util.List<String> dropMissing()'))
        self.assertIn('arm32()', body(self.src, 'synchronized void resetChainSteps()'))

    def test_step_numbers(self):
        self.assertIn('stepNumber(current()) + " of " + stepCount()', body(self.src, 'synchronized String statusText('))


class ServiceArm32(unittest.TestCase):
    """PackService runs an ARM32 job's steps with the ARM32 tools (Arm32Workflow) and skips what reads an ARM64 profile, kit or pack"""
    src = (ONDEVICE / 'PackService.java').read_text(encoding='utf-8')

    def test_step_dispatches_arm32(self):
        b = body(self.src, 'private String step(Job j, int i)')
        self.assertLess(b.index('if (j.arm32()) return stepArm32(j, i);'), b.index('if (s.equals("identify"))'))

    def test_arm32_steps_use_workflow(self):
        b = body(self.src, 'private String stepArm32(Job j, int i)')
        for call in ('Arm32Workflow.reuse(', 'Arm32Workflow.prepare(', 'Arm32Workflow.shadersReady(', 'Arm32Workflow.prepareShaders(', 'Arm32Detect.of('):
            self.assertIn(call, b)
        self.assertIn('j.stepState("rewrite", "done")', b)   # matching prepared code: the code step is not needed
        self.assertIn('new File(new File(j.dir(), "logs"), s + ".log")', b)   # a log per step, as the ARM64 steps

    def test_work_skips_arm64_only_parts(self):
        b = body(self.src, 'private void work()')
        self.assertIn('j.arm32() ? null : Profile.missing(', b)
        self.assertIn('if (dev.peanuts.build.Kits.remote()) {   // never for an ARM32 game', b)   # an ARM32 build is never remote:
        self.assertIn("if (nxArm32Pack && nxKits == 'remote') throw new GradleException(", (REPO / 'app/build.gradle').read_text(encoding='utf-8'))
        self.assertIn('s.equals("rewrite") && !j.arm32()', b)
        self.assertIn('if (!j.arm32()) {', b)   # the ARM64 caches and the reuse check at the end

    def test_notification_counts_steps_of_the_kind(self):
        self.assertFalse('" of " + Job.STEPS.length' in self.src, 'a step count that ignores the job kind')
        self.assertEqual(self.src.count('"Step " + j.stepNumber(i) + " of " + j.stepCount()'), 2)

    def test_picked_nup_descriptor(self):
        """A .nup picked through the system picker is read by the tools through a descriptor (DM_NUP_FD), for the ARM32 tools too"""
        b = body(self.src, 'private String stepArm32(Job j, int i)')
        self.assertIn('Nup.picked(dump)', b)
        self.assertIn('PackEngine.setenv("DM_NUP_FD", nupFd)', b)


class AddGameArm32(unittest.TestCase):
    """Add game: an ARM32 game goes on through the normal flow to its own build job and card, never to the experimental screen"""
    main = (MAIN / 'MainActivity.java').read_text(encoding='utf-8')
    ondevice = (ONDEVICE / 'Ondevice.java').read_text(encoding='utf-8')
    check = (ONDEVICE / 'DumpCheck.java').read_text(encoding='utf-8')

    def test_no_prepare_screen_diversion(self):
        self.assertNotIn('Arm32PrepareActivity', self.main)
        self.assertNotIn('Arm32PrepareActivity.offer(', self.ondevice)

    def test_arm32_gated(self):
        b = body(self.main, 'private void addAll(')
        self.assertIn('Arm32Card.listed(idOrNull(g)) && Arm32Detect.of(g) == Arm32Detect.Kind.ARM32', b)
        self.assertLess(b.index('Arm32Detect.of(g)'), b.index('Pack.playableIdOf(g)'))
        p = body(self.ondevice, 'void picked(File dump, boolean start, File packOverride, boolean again, boolean card, boolean anyBuild)')
        self.assertIn('Arm32Card.listed(id) && !card && packOverride == null && Arm32Detect.of(dump) == Arm32Detect.Kind.ARM32', p)
        self.assertLess(p.index('Arm32Detect.of(dump)'), p.index('DumpCheck.check(dump'))

    def test_added_sends_arm32_to_prepare(self):
        b = body(self.main, 'private void added(')
        self.assertIn('if (k.arm32) { Ondevice.prepare(this, k.game, false); return; }', b)
        self.assertIn('if (k.arm32) { arm32.add(k.game.getName()); continue; }', b)

    def test_check_arm32_keeps_space_check(self):
        b = body(self.check, 'static Result checkArm32(')
        self.assertIn('space(r, needFree)', b)
        self.assertIn('Arm32Detect.newestVersion(dump)', b)
        self.assertNotIn('Profile.of', b)

    def test_ready_and_card(self):
        self.assertIn('if (j.arm32()) return "done".equals(j.state());', body(self.ondevice, 'boolean ready(Job j)'))
        b = body(self.ondevice, 'void addGame(Job j)')
        self.assertLess(b.index('if (j.arm32())'), b.index('Pack.read(j.pack())'))
        self.assertIn('Job.createArm32(r, build, name)', self.ondevice)


class PlayArm32(unittest.TestCase):
    """Play and the game page of an ARM32 card: the normal checks and driver questions, the ARM32 build checked first, ARM64-only areas hidden"""
    main = (MAIN / 'MainActivity.java').read_text(encoding='utf-8')
    card = (MAIN / 'Arm32Card.java').read_text(encoding='utf-8')

    def test_launch_branches_before_pack_read(self):
        b = body(self.main, 'void launch(Game card) {')
        i = b.index('if (BuildConfig.NX_ARM32_PREPARED && Arm32Card.isArm32(card.packDir)) { launchArm32(card); return; }')
        self.assertLess(i, b.index('Edition.on('))
        self.assertLess(i, b.index('Pack.read('))
        self.assertLess(i, b.index('Profile.missing('))

    def test_launch_reuses_before_start(self):
        b = body(self.main, 'private void launchArm32(Game g) {')
        for need in ('Folders.goneSave(', 'Folders.savesFolderProblem(', 'gone(g)', 'SaveUi.busy(', '.resolve(', 'Arm32Workflow.shadersReady(',
                     'Arm32Detect.newestVersion(', 'Arm32Workflow.romfsReady(', 'dev.peanuts.ui.GameSheet.open(this, g.titleId)', 'start(g)'):
            self.assertIn(need, b)
        self.assertNotIn('Ondevice.prepare(', b)   # Rebuild goes through the build queue (the Build area), so Home lists it under Building
        self.assertLess(b.index('Arm32Workflow.romfsReady('), b.index('Arm32Workflow.shadersReady('))
        self.assertIn('new Thread(', b)   # the store's check reads the code files: off the main thread

    def test_driver_checks_kept_and_extras(self):
        self.assertIn('start(g)', body(self.main, 'private void launchArm32(Game g) {'))
        b = body(self.main, 'private void startWithDriver(Game g, ProgramSwitchActivity.Handoff switched) {')
        self.assertIn('intent.putExtra("arm32", true).putExtra("arm32_title", Arm32Card.title(g.packDir)).putExtra("arm32_version", Arm32Card.version(g.packDir))', b)

    def test_label(self):
        self.assertIn('public static final String LABEL = "ARM32 (experimental)";', self.card)
        self.assertNotIn('Not available for ARM32 games yet', self.card)   # the page is the normal one (its profile says arch 32)

    def test_home_and_page(self):
        lib = (UI / 'Library.java').read_text(encoding='utf-8')
        self.assertIn('if (!Upstream.hasProfile(entry.titleId)) return NO_PROFILE;', lib)   # an ARM32 game has a profile (arch 32)
        self.assertIn('dev.peanuts.app.Arm32Card.LABEL', lib)
        page = (UI / 'GamePage.java').read_text(encoding='utf-8')
        h = body(page, 'boolean has(String key) {')
        for k in ('COMPANION', 'AMIIBO', 'ONLINE'):   # every area as for any game
            line = next(l for l in h.splitlines() if f'case GameAreas.{k}:' in l)
            self.assertNotIn('f.arm32', line)
        port = (MAIN / 'GamePagePort.java').read_text(encoding='utf-8')
        b = body(port, 'static boolean build(MainActivity a, LinearLayout content, Game g, Runnable again, Runnable close) {')
        self.assertNotIn('Arm32Card.NOTE', b)
        self.assertIn('f.sheet = dev.peanuts.ui.GameSheet.forPage(a, g.titleId, g.name);', b)

    def test_manage_rows(self):
        b = body(self.main, 'void gameTab(LinearLayout content, Game g, boolean savesTab) {')
        self.assertIn('"ARM32 tools"', b)
        self.assertIn('Ondevice.arm32Tools(this, g.gameDir, g.packDir)', b)
        self.assertIn('arm32 || Ondevice.isDump(new File(g.gameDir)) && noProfile == null', b)


class GameArm32(unittest.TestCase):
    """GameActivity starts an ARM32 card's prepared code with the normal save, log, control file, user lines and driver; ARM64 starts as before"""
    src = (MAIN / 'GameActivity.java').read_text(encoding='utf-8')
    flow = (ONDEVICE / 'Arm32Workflow.java').read_text(encoding='utf-8')

    def test_start_arm32_before_pack_read(self):
        b = body(self.src, 'private void start() {')
        self.assertLess(b.index('if (BuildConfig.NX_ARM32_PREPARED && getIntent().getBooleanExtra("arm32", false)) { startArm32(id, name, game, packDir, files); return; }'),
                        b.index('Pack.read(packDir)'))

    def test_arm32_uses_normal_parts(self):
        b = body(self.src, 'private void startArm32(String id, String name, File game, File packDir, File files) {')
        for need in ('saveDir(files, game, id)', 'Arm32Saves.migrate(Arm32Saves.oldDir(getFilesDir(), title), save)', 'save: migrated from the ARM32 test folder',
                     'guard(', 'settingsEnv(id, null, env)', 'controls.setPicture(', '"DM_SAVE=" + save', '"DM_TEMP=" + temp', '"HOME=" + files', '"DM_CTL=" + new File(files, "ctl.txt")',
                     '"NX_EXIT_RECORD=" + ExitWatch.record(this)', 'LogProvider.dir(this)', 'ExitWatch.log(log)', 'Arm32Workflow.startInGame(', 'hostSetup()'):
            self.assertIn(need, b)
        for never in ('Pack.read', 'DM_ROMFS', 'aocLinks(', 'GenericProfile'):
            self.assertNotIn(never, b)

    def test_arm64_args_unchanged(self):
        self.assertIn('String[] args = {"nxhost", packDir.getPath()};', self.src)

    def test_start_in_game(self):
        b = body(self.flow, 'static String startInGame(')
        for need in ('"--arm32-prepared"', 'bind(', 'DM_VK_SHLIB=', '.resolve(title, version)', 'Native.start('):
            self.assertIn(need, b)


class LibraryArm32(unittest.TestCase):
    """Home's scan, the build queue and the card: a game whose profile says arch 32 is built with the ARM32 job; an ARM32 game without one is not included"""
    root = MAIN.parents[2]

    def read(self, rel):
        return (self.root / rel).read_text(encoding='utf-8')

    def test_listed_from_profile_arch(self):
        g = (REPO / 'app/build.gradle').read_text(encoding='utf-8')
        self.assertIn("'NX_ARM32_TITLES'", g)
        self.assertIn('arch', g)
        self.assertIn('public static boolean listed(String titleId)', self.read('dev/peanuts/app/Arm32Card.java'))

    def test_scanner_marks_listed(self):
        s = self.read('dev/peanuts/ui/LibraryScanner.java')
        self.assertIn('t.arm32 = dev.peanuts.app.Arm32Card.listed(t.titleId);', s)
        self.assertIn('if (!profiles.containsKey(t.titleId)) t.status = Status.NO_PROFILE;', s)

    def test_prepare_runs_arm32_job(self):
        s = self.read('dev/peanuts/build/Prepare.java')
        self.assertIn('final boolean arm32 = program == 0 && dev.peanuts.app.Arm32Card.listed(id);', s)
        self.assertIn('dev.peanuts.app.Arm32Jobs.job(c, dump, id)', s)
        self.assertIn('if (!arm32) note(', s)

    def test_service_skips_arm64_steps(self):
        s = self.read('dev/peanuts/build/BuildService.java')
        for need in ('if (!arm32) stepKit(r);', '!cancelled && !arm32) pack = stepRuntimeShaders', 'if (!arm32) GameEnv.ensureBuildId', 'if (!arm32) startCheck(r, dump);'):
            self.assertIn(need, s)
        # the companion and the points: guarded inside the method, so upstream's calls stay as they are
        for method in ('private void stepCompanion(BuildRequest r, File pack) throws IOException {\n', 'private void cracked(BuildRequest r, File dump, long since) {\n'):
            self.assertIn(method + '        if (dev.peanuts.app.Arm32Card.listed(r.titleId)) return;', s)

    def test_card_label(self):
        s = self.read('dev/peanuts/ui/Library.java')
        self.assertEqual(s.count('PUi.joined(') and s.count('dev.peanuts.app.Arm32Card.LABEL).toString()'), 2)

    def test_ready_card(self):
        self.assertIn('if (Arm32Card.isArm32(g.packDir)) return BuildConfig.NX_ARM32_PREPARED', self.read('dev/peanuts/app/Game.java'))


if __name__ == '__main__':
    unittest.main()


class RomfsStepWired(unittest.TestCase):
    def test_shaders_step_writes_the_game_data_first(self):
        pack = (REPO / 'app/src/ondevice/java/dev/peanuts/app/PackService.java').read_text(encoding='utf-8')
        b = pack[pack.index('case "shaders": {'):]
        self.assertLess(b.index('Arm32Workflow.romfsReady('), b.index('Arm32Workflow.prepareRomfs('))
        self.assertLess(b.index('Arm32Workflow.prepareRomfs('), b.index('Arm32Workflow.shadersReady('))
        self.assertIn("'scripts/prepare_arm32_romfs.py'", (REPO / 'app/build.gradle').read_text(encoding='utf-8'))


class FirstBuildNotice(unittest.TestCase):
    def test_once_a_game_before_the_build(self):
        sheet = (REPO / 'app/src/main/java/dev/peanuts/ui/GameSheet.java').read_text(encoding='utf-8')
        b = sheet[sheet.index('    private void startBuild() {'):]
        b = b[:b.index('\n    }\n')]
        self.assertLess(b.index('arm32Notices(a).getBoolean(arm32Notice(titleId), false)'), b.index('chosenVersionState()'))   # before the version question and the build
        self.assertIn('putBoolean(arm32Notice(titleId), true).apply(); startBuild();', b)
        card = (REPO / 'app/src/main/java/dev/peanuts/app/Arm32Card.java').read_text(encoding='utf-8')
        self.assertIn('Your game files and saves stay as they are.', card)
        self.assertIn('if (!BuildConfig.NX_ARM32_PREPARED || titleId == null) return false;', card)   # listed: never in an app without the ARM32 path


class Arm32ConsoleMode(unittest.TestCase):
    # An ARM32 start loads no game profile, so the host's dm_opmode default (an empty profile's 0) is handheld: the start must say the chosen mode
    def test_start_always_says_the_mode(self):
        act = (REPO / 'app/src/main/java/dev/peanuts/app/GameActivity.java').read_text(encoding='utf-8')
        b = act[act.index('    private void startArm32('):]
        b = b[:b.index('\n    }\n')]
        line = 'env.add("DM_OPMODE=" + (1 - ScreenMode.mode(this, id)));'
        self.assertIn(line, b)
        self.assertLess(b.index('settingsEnv(id, null, env)'), b.index(line))   # after the settings' own line, which it never doubles
        self.assertLess(b.index(line), b.index('env.addAll(user);'))   # before the player's lines, so env.txt still wins
        self.assertIn('ScreenMode.fixed(id) == null && env.stream().noneMatch(kv -> kv.startsWith("DM_OPMODE="))', b)


class Arm32Encoder(unittest.TestCase):
    """Code prepared by another ARM32 translator than the installed app's needs a new build: the app knows its own packer's stamp, and the library says so"""

    def test_build_records_the_packer_stamp(self):
        gradle = (REPO / 'app/build.gradle').read_text()
        self.assertIn("buildConfigField 'String', 'NX_ARM32_ENCODER'", gradle)
        self.assertIn("lib/libpna32pack.so", gradle[gradle.index('nxArm32Encoder'):])

    def test_library_marks_an_outdated_build(self):
        src = (UI / 'Library.java').read_text()
        status = body(src, 'int status() {')
        self.assertIn('arm32Outdated', status)
        self.assertLess(status.index('arm32Outdated'), status.index('return READY;'))
        self.assertIn('dev.peanuts.app.Arm32Card.outdated(entry.packDir)', src)
