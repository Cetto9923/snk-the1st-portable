#!/usr/bin/env python3
"""Walk the Honor QA package from the intro into 3D with visual checkpoints."""
import json
from pathlib import Path
import subprocess
import tempfile
import time

DEVICE = "A42BBB5109000333"
PACKAGE = "org.snk.the1st.dailyqa"
ROOT = Path(__file__).resolve().parents[1]


def adb(*args):
    return subprocess.check_output(["adb", "-s", DEVICE, *args])


def main():
    if adb("shell", "getprop", "ro.serialno").decode().strip() != DEVICE:
        raise SystemExit("荣耀设备序列号不符")
    directory = ROOT / ".local/intro-to-3d"
    directory.mkdir(parents=True, exist_ok=True)
    run = Path(tempfile.mkdtemp(dir=directory))
    print(f"证据目录 {run}")
    with (run / "events.jsonl").open("w") as events:
        for index in range(1000):
            pid = adb("shell", "pidof", PACKAGE).decode().strip()
            focus = adb("shell", "dumpsys window | grep mCurrentFocus").decode()
            if PACKAGE + "/" not in focus:
                raise SystemExit("请先在荣耀隔离包打开目标画面")
            frame = run / f"{index:04d}.png"
            frame.write_bytes(adb("exec-out", "screencap", "-p"))
            print(frame)
            action = input("核对截图后输入 a 确认、r 重新截图、q 结束采集：").strip()
            events.write(json.dumps(dict(time=time.time(), pid=pid, image=frame.name,
                                         action=action)) + "\n")
            events.flush()
            if action == "q":
                break
            if action == "a":
                adb("shell", "input", "gamepad", "keyevent", "KEYCODE_BUTTON_A")
                time.sleep(1)


if __name__ == "__main__":
    main()
