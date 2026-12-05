#!/usr/bin/env python3
"""Build the complete, integrated release package for Sora no Kiseki the 1st (Honor GT Pro).
Merges base game data, v1.0.7 resource update, 6,611 shaders, and 98 DLC packages into
a single unified SNK-data.zip (ZIP_STORED) and organizes the 3 core release deliverables:
1. 数据包: SNK-data.zip (+ .sha256)
2. 安装包: snk-the1st-1.0.4-preview-arm64.apk
3. 安装说明文档: 安装说明.md
"""
import hashlib
import json
import os
from pathlib import Path
import shutil
import sys
import time
import zipfile

PROJECT_ROOT = Path(__file__).resolve().parent.parent.parent
NAS_UPLOAD = PROJECT_ROOT / '.local/nas-upload'
BASE_ZIP = NAS_UPLOAD / 'SNK-data.zip'
PATCH_DIR = NAS_UPLOAD / 'SNK-patch-20261116'
PATCH_ZIP = PATCH_DIR / 'SNK-v1.0.7-resource-dlc-patch.zip'
APK_SOURCE = PATCH_DIR / 'snk-the1st-1.0.4-preview-arm64.apk'

OUT_DIR = NAS_UPLOAD / 'SNK-release-20261116-full'
TEMP_ZIP = NAS_UPLOAD / 'SNK-data-full.tmp.zip'
FINAL_ZIP = OUT_DIR / 'SNK-data.zip'

EXCLUDED_FROM_BASE = {
    'SNK/romfs/system_nx/nx_icon.bmp',
    'SNK/romfs/system_nx/nx_icon_en.bmp',
}

REQUIRED_NSOS = [
    'SNK/main.nso',
    'SNK/sdk.nso',
    'SNK/subsdk0.nso',
    'SNK/rtld.nso',
]


def hash_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open('rb') as f:
        while True:
            chunk = f.read(4 * 1024 * 1024)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def main():
    print("=" * 60)
    print("Building Sora no Kiseki the 1st Full Integrated Release Pack")
    print("=" * 60)

    assert BASE_ZIP.is_file(), f"Base zip not found: {BASE_ZIP}"
    assert PATCH_ZIP.is_file(), f"Patch zip not found: {PATCH_ZIP}"
    assert APK_SOURCE.is_file(), f"APK source not found: {APK_SOURCE}"

    OUT_DIR.mkdir(parents=True, exist_ok=True)

    if TEMP_ZIP.exists():
        print(f"Removing leftover temp file: {TEMP_ZIP}")
        TEMP_ZIP.unlink()

    t0 = time.time()
    print(f"Opening base archive: {BASE_ZIP} ({BASE_ZIP.stat().st_size / (1024**3):.2f} GiB)")
    print(f"Opening patch archive: {PATCH_ZIP} ({PATCH_ZIP.stat().st_size / (1024**2):.2f} MiB)")

    with zipfile.ZipFile(BASE_ZIP, 'r') as b_zip, zipfile.ZipFile(PATCH_ZIP, 'r') as p_zip:
        b_names = set(b_zip.namelist())
        p_names = set(n for n in p_zip.namelist() if n.startswith('SNK/'))

        # Build order list:
        # 1. 4 NSO executables
        for nso in REQUIRED_NSOS:
            assert nso in b_names, f"Missing {nso} in base zip"

        # 2. Shaders: union of shaders in patch and base
        b_shaders = set(n for n in b_names if n.startswith('SNK/shaders/'))
        p_shaders = set(n for n in p_names if n.startswith('SNK/shaders/'))
        all_shaders = sorted(b_shaders | p_shaders)
        assert len(all_shaders) == 6611, f"Expected 6611 shaders, got {len(all_shaders)}"

        # 3. RomFS: union of romfs in patch and base (minus excluded)
        b_romfs = set(n for n in b_names if n.startswith('SNK/romfs/')) - EXCLUDED_FROM_BASE
        p_romfs = set(n for n in p_names if n.startswith('SNK/romfs/'))
        all_romfs = sorted(b_romfs | p_romfs)
        assert len(all_romfs) == 72360, f"Expected 72360 romfs files, got {len(all_romfs)}"

        # 4. AOC: from patch
        all_aoc = sorted(n for n in p_names if n.startswith('SNK/aoc/'))
        assert len(all_aoc) == 294, f"Expected 294 AOC files, got {len(all_aoc)}"

        ordered_entries = REQUIRED_NSOS + all_shaders + all_romfs + all_aoc
        total_count = len(ordered_entries)
        assert total_count == 79269, f"Expected 79269 total entries, got {total_count}"
        print(f"Target catalog verified: {total_count} files (4 NSO, {len(all_shaders)} shaders, {len(all_romfs)} romfs, {len(all_aoc)} AOC)")

        manifest_rows = []
        total_uncompressed = 0

        print(f"Streaming files into {TEMP_ZIP.name} (ZIP_STORED, ZIP64)...")
        with zipfile.ZipFile(TEMP_ZIP, 'w', compression=zipfile.ZIP_STORED, allowZip64=True) as out_zip:
            for idx, arcname in enumerate(ordered_entries):
                if arcname in p_names:
                    source_zip = p_zip
                else:
                    source_zip = b_zip

                file_hash = hashlib.sha256()
                file_size = 0
                with source_zip.open(arcname) as src, out_zip.open(arcname, 'w', force_zip64=True) as dst:
                    while True:
                        chunk = src.read(4 * 1024 * 1024)
                        if not chunk:
                            break
                        file_hash.update(chunk)
                        dst.write(chunk)
                        file_size += len(chunk)

                total_uncompressed += file_size
                manifest_rows.append({
                    'path': arcname,
                    'bytes': file_size,
                    'sha256': file_hash.hexdigest(),
                })

                if (idx + 1) % 5000 == 0 or (idx + 1) == total_count:
                    elapsed = time.time() - t0
                    speed_mb = (total_uncompressed / (1024 * 1024)) / elapsed if elapsed > 0 else 0
                    print(f"  [{idx + 1:>5}/{total_count}] {arcname[:55]:<55} ({speed_mb:.1f} MB/s)", flush=True)

    print(f"\nArchive written in {time.time() - t0:.1f}s. Total payload size: {total_uncompressed / (1024**3):.2f} GiB")
    zip_bytes = TEMP_ZIP.stat().st_size
    print(f"Archive file size: {zip_bytes / (1024**3):.2f} GiB ({zip_bytes} bytes)")

    print("\nVerifying archive integrity with testzip()...")
    with zipfile.ZipFile(TEMP_ZIP, 'r') as check_zip:
        corrupted = check_zip.testzip()
        assert corrupted is None, f"Corrupted file found in archive: {corrupted}"
        written_names = check_zip.namelist()
        assert len(written_names) == total_count, f"Entry count mismatch: {len(written_names)} vs {total_count}"
        assert written_names == ordered_entries, "Catalog order mismatch"
    print("Archive integrity verified 100% OK.")

    print("\nComputing full archive SHA-256...")
    t_hash = time.time()
    archive_sha256 = hash_file(TEMP_ZIP)
    print(f"Archive SHA-256: {archive_sha256} (computed in {time.time() - t_hash:.1f}s)")

    # Move to final location
    if FINAL_ZIP.exists():
        FINAL_ZIP.unlink()
    TEMP_ZIP.replace(FINAL_ZIP)
    print(f"Moved archive to: {FINAL_ZIP}")

    # Write data checksum file
    sha256_file = OUT_DIR / 'SNK-data.zip.sha256'
    sha256_file.write_text(f"{archive_sha256}  SNK-data.zip\n")

    # Write manifest
    manifest_data = {
        'format': 'snk-complete-data-v1',
        'game_title': '空之轨迹 the 1st / Sora no Kiseki the 1st',
        'target_version': '1.0.7',
        'target_device': 'HONOR ROD2-W69 / SM8635 / Adreno 735 / Android 16',
        'file_count': len(manifest_rows),
        'payload_bytes': total_uncompressed,
        'zip_bytes': zip_bytes,
        'zip_sha256': archive_sha256,
        'counts': {
            'nso': len(REQUIRED_NSOS),
            'shaders': len(all_shaders),
            'romfs': len(all_romfs),
            'aoc_dlc': len(all_aoc),
        },
        'files': manifest_rows,
    }
    manifest_file = OUT_DIR / 'data-manifest.json'
    manifest_file.write_text(json.dumps(manifest_data, indent=2, ensure_ascii=False) + '\n')
    print(f"Wrote data manifest: {manifest_file}")

    # Copy / hardlink APK
    dest_apk = OUT_DIR / APK_SOURCE.name
    if dest_apk.exists():
        dest_apk.unlink()
    os.link(APK_SOURCE, dest_apk)
    apk_sha256 = hash_file(dest_apk)
    print(f"Linked APK: {dest_apk} (SHA-256: {apk_sha256})")

    # Write 3-step installation guide
    guide_text = """# 《空之轨迹 the 1st》· 完整包安装说明

本项目为《空之轨迹 the 1st / Sora no Kiseki the 1st》（Falcom 原生 ARM64）移植运行程序。
本数据包为**整合完整版**，已包含本体、v1.0.7 升级资源、6,611 个全量预编译着色器及 98 项 DLC，无需繁琐补丁覆盖。

只需以下三步即可开始游玩：

---

### 第一步：放数据
1. 解压 `SNK-data.zip`，得到名为 `SNK` 的文件夹。
2. 将整个 `SNK` 文件夹复制到设备**内部存储根目录**（即 `/sdcard/SNK`，与 `Download`、`Android`、`DCIM` 同级）。
   > **注意**：请确保结构为 `内部存储/SNK/main.nso`，避免多套一层文件夹（如 `内部存储/SNK/SNK/`）。

### 第二步：装应用
1. 安装 `snk-the1st-1.0.4-preview-arm64.apk`，系统提示未知来源权限时选择允许。
2. 已有旧版的用户可直接覆盖安装（覆盖前建议先备份个人存档）。

### 第三步：授权启动
1. 打开应用，首次启动会提示“需要所有文件访问权限”，点击授权并勾选允许，返回应用。
2. 保持应用在前台，加载完成后即可畅玩！

---

### 提示与说明
- **按键与手柄**：点击屏幕 `PAD` 按钮可显示/隐藏虚拟触控按键；支持蓝牙与 Type-C 手柄即插即玩。
- **DLC 领取**：进入游戏后，在营地主菜单选择 `Item（道具）→ DLC`，选中对应项目按“使用”即可领取。
- **游戏进度**：进度由游戏内原生存档系统保存。
- **免责声明**：本程序仅供学习交流与原生移植技术验证，游戏数据与 DLC 资产由用户自行提取与提供。
"""
    guide_file = OUT_DIR / '安装说明.md'
    guide_file.write_text(guide_text, encoding='utf-8')
    print(f"Wrote install guide: {guide_file}")

    # Write SHA256SUMS.txt for the release folder
    sums = []
    for item in sorted(OUT_DIR.iterdir()):
        if item.is_file() and item.name != 'SHA256SUMS.txt':
            sums.append(f"{hash_file(item)}  {item.name}")
    sums_file = OUT_DIR / 'SHA256SUMS.txt'
    sums_file.write_text('\n'.join(sums) + '\n')
    print(f"Wrote SHA256SUMS.txt: {sums_file}")

    print("\n" + "=" * 60)
    print("Full Release Package Complete!")
    print(f"Location: {OUT_DIR}")
    print("Files:")
    for f in sorted(OUT_DIR.iterdir()):
        size_str = f"{f.stat().st_size / (1024**3):.2f} GiB" if f.stat().st_size > 1024**3 else f"{f.stat().st_size / 1024:.1f} KiB"
        print(f"  - {f.name:<35} ({size_str})")
    print("=" * 60)


if __name__ == '__main__':
    main()
