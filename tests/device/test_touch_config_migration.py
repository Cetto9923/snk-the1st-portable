import pathlib
import subprocess
import tempfile
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[2]


class TouchConfigMigrationTests(unittest.TestCase):
    def test_legacy_and_invalid_config_restore_defaults_but_current_config_survives(self):
        source = (ROOT / 'src/android/app/java/org/snk/the1st/GameActivity.java').read_text()
        start = source.index('        private void loadConfig() {')
        end = source.index('\n        private void resetDefaults()', start)
        program = r'''
import java.io.*;
import java.nio.charset.StandardCharsets;
public class TouchConfigTest {
    static final int LEGACY_LAYOUT = 0, COMPACT_LAYOUT = 2, PHONE_LAYOUT = 3, CFG_VERSION = 2;
    static final String TAG = "test";
    static class Log { static void w(String tag, String msg) {} }
    static class Metrics { float density = 1; }
    static class Resources { Metrics getDisplayMetrics() { return new Metrics(); } }
    static class Ctl { String name = "A"; float fx, fy, scale; boolean visible; }
    Ctl[] ctls = {new Ctl()};
    boolean hasCustomLayout;
    float opacity;
    int controlLayout;
    File path;
    File cfgFile() { return path; }
    Resources getResources() { return new Resources(); }
    void applyControlLayout(float d, boolean reset) {}
    void defaults() { ctls[0].fx = .8f; ctls[0].fy = .7f; ctls[0].scale = 1; ctls[0].visible = true; opacity = 1; controlLayout = PHONE_LAYOUT; }
''' + source[start:end] + r'''
    static void check(boolean ok) { if (!ok) throw new AssertionError(); }
    public static void main(String[] args) throws Exception {
        TouchConfigTest p = new TouchConfigTest(); p.path = new File(args[0]);
        p.defaults();
        try (FileWriter f = new FileWriter(p.path)) { f.write("A 0.1 0.2 1.5 0\n"); }
        p.loadConfig(); check(!p.hasCustomLayout && p.ctls[0].fx == .8f && p.ctls[0].visible);
        try (FileWriter f = new FileWriter(p.path)) { f.write("cfg-version 2\ntouch-layout 3\nA 0.2 0.3 1.2 0\n"); }
        p.loadConfig(); check(p.hasCustomLayout && p.ctls[0].fx == .2f && !p.ctls[0].visible);
        try (FileWriter f = new FileWriter(p.path)) { f.write("cfg-version 2\nA 0.1 broken 1\n"); }
        p.loadConfig(); check(!p.hasCustomLayout && p.ctls[0].fx == .8f && p.ctls[0].visible);
    }
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory)
            (path / 'TouchConfigTest.java').write_text(program)
            subprocess.run(['javac', '--release', '8', '-d', directory,
                            str(path / 'TouchConfigTest.java')], check=True)
            subprocess.run(['java', '-ea', '-cp', directory, 'TouchConfigTest',
                            str(path / 'touch-pad.cfg')], check=True)


if __name__ == '__main__':
    unittest.main()
