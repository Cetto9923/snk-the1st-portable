"""即时存档（Instant Save）的契约。

它不碰游戏自己的存盘：先在游戏内存一次档，之后每个槽位都把整个存档目录
快照下来，读的时候整份放回去。这样可以随时回到某一刻，且与“备份存档”共用
已验证的恢复路径，不新增会破坏游戏内部状态的代码。

这里锁住三件事：
1. 菜单里存在入口，且分派到 quickSlotSave / quickSlotLoad；
2. 恢复走 SaveRestorer.restoreSnapshot，而不是自己另写一套；
3. 失败只提示，不抛出、不退出进程。
"""
import pathlib
import re
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
ACTIVITY = ROOT / "src/android/app/java/org/snk/the1st/GameActivity.java"


class InstantSaveContractTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.text = ACTIVITY.read_text(encoding="utf-8")

    def test_menu_entries_exist_and_dispatch(self):
        self.assertIn('"即时存档"', self.text)
        self.assertIn('"即时读档"', self.text)
        self.assertIn("owner.quickSlotSave();", self.text)
        self.assertIn("owner.quickSlotLoad();", self.text)

    def test_quick_slot_entries_follow_the_display_button(self):
        labels = re.search(r"String\[\] labels = \{(.*?)\};", self.text, re.S)
        self.assertIsNotNone(labels)
        body = labels.group(1)
        # The display button is the last fixed entry before the two new ones; everything after it
        # must stay in dispatch order or tapping a rect would hit the wrong action.
        last = body.rindex('"按键显示设置"')
        tail = body[last:]
        self.assertIn('"即时存档"', tail)
        self.assertIn('"即时读档"', tail)
        self.assertLess(tail.index('"即时存档"'), tail.index('"即时读档"'))
        # One rect per label, or the trailing entries silently have nowhere to draw.
        self.assertIn("new RectF[15]", self.text)

    def test_dispatch_order_matches_label_order(self):
        labels = re.search(r"String\[\] labels = \{(.*?)\};", self.text, re.S).group(1)
        # Conditional entries collapse to one slot each at draw time.
        swaps = {"隐藏虚拟按键": "X", "显示虚拟按键": "X",
                 "关闭帧率显示": "F", "开启帧率显示": "F"}
        fixed = []
        for n in re.findall(r'"([^"]+)"', labels):
            mapped = swaps.get(n, n)
            if mapped == "X" and "X" in fixed:
                continue
            if mapped == "F" and "F" in fixed:
                continue
            fixed.append(mapped)
        self.assertEqual(len(fixed), 15, fixed)
        self.assertEqual(fixed.index("即时存档"), fixed.index("按键显示设置") + 1)
        self.assertEqual(fixed.index("即时读档"), fixed.index("即时存档") + 1)
        dispatch = self.text.split("private void activateMenuItem(int i) {", 1)[1].split(
            "void activateSelectedMenuItem()", 1)[0]
        for name, call in (("按键显示设置", "editVisibility();"),
                           ("即时存档", "owner.quickSlotSave();"),
                           ("即时读档", "owner.quickSlotLoad();")):
            self.assertIn(f"if (i == {fixed.index(name)}) {call}", dispatch, name)

    def test_restore_goes_through_the_proven_restorer(self):
        start = self.text.index("static final class QuickSlot")
        end = self.text.find("File nextSnapshotDir", start)
        end = len(self.text) if end < 0 else end
        body = self.text[start:end]
        self.assertIn("SaveRestorer.restoreSnapshot", self.text)
        self.assertIn('"slot-%02d"', self.text)

    def test_failures_are_reported_not_thrown(self):
        start = self.text.index("private static void run(GameActivity owner, int slot, boolean saving)")
        end = self.text.find("static void deleteTree", start)
        end = len(self.text) if end < 0 else end
        body = self.text[start:end] or self.text
        self.assertIn("catch (Exception e)", body)
        self.assertIn("showFlowMessage", body)
        for forbidden in ("throw new RuntimeException", "System.exit", "killProcess"):
            self.assertNotIn(forbidden, body)


if __name__ == "__main__":
    unittest.main()
