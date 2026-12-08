#!/usr/bin/env python3
"""Выпуск прошивки (стандарт { standarts }: VERSIONING §5, §6, §10, §12; PROJECT_FOLDERS §2).

Одна команда из корня SW:
    python scripts/make_release.py

Что делает:
  1. проверяет, что дерево git чистое и на HEAD стоит тег выпуска vX.Y.Z[-d|-a|-b|-r],
     совпадающий с device_card.json (check_tag.py);
  2. собирает приложение и образ файловой системы (PlatformIO, без VS Code) — сборка
     выпуска идёт без сетей WiFi по умолчанию (RELEASE_BUILD=1, см. scripts/secrets.py);
  3. складывает в releases/v.<версия>/:
       <код>-<версия>-<дата>-g<хеш>.bin           — приложение (OTA)
       <код>-<версия>-<дата>-g<хеш>-factory.bin   — полный образ с адреса 0x0 (новое устройство)
       parts/                                      — части полного образа с адресами
       SHA256SUMS, README.md                       — контрольные суммы и как прошивать.
Подпись образов (CRYPTO §2) появится здесь же, когда будут ключи; сейчас схема open.

Ключи: --env <среда PlatformIO> (по умолчанию esp32s3_16mb), --allow-dirty (проверочный
прогон без тега и с незакоммиченными правками; такой выпуск помечается DIRTY и не коммитится).
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
STD = os.path.join(ROOT, "standards", "templates")
sys.path.insert(0, STD)
import git_version as gv  # noqa: E402

MAT_SUFFIX = {0: "d", 1: "a", 2: "b", 3: "r", 4: ""}


def pio_exe():
    # Офлайн-сборка: PlatformIO и платформа из toolchain/pio-core (docs/OFFLINE_BUILD.md), если есть
    off = os.path.join(ROOT, "scripts", "pio_offline.cmd")
    if os.name == "nt" and os.path.exists(os.path.join(ROOT, "toolchain", "pio-core", "python3", "python.exe")):
        return off
    cand = [os.path.join(os.path.expanduser("~"), ".platformio", "penv", "Scripts", "pio.exe"),
            os.path.join(os.path.expanduser("~"), ".platformio", "penv", "bin", "pio")]
    for c in cand:
        if os.path.exists(c):
            return c
    return shutil.which("pio") or sys.exit("make_release: PlatformIO (pio) не найден")


def run(cmd, env=None, capture=False):
    print("  $ " + " ".join(cmd))
    e = dict(os.environ, PYTHONIOENCODING="utf-8", PYTHONUTF8="1")
    if env:
        e.update(env)
    if capture:
        return subprocess.run(cmd, cwd=ROOT, env=e, check=True, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT).stdout.decode("utf-8", "replace")
    subprocess.run(cmd, cwd=ROOT, env=e, check=True)
    return ""


def git(*args):
    return subprocess.check_output(["git"] + list(args), cwd=ROOT).decode("utf-8").strip()


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 16), b""):
            h.update(chunk)
    return h.hexdigest()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--env", default="esp32s3_16mb")
    ap.add_argument("--allow-dirty", action="store_true")
    a = ap.parse_args()

    # 1. Проверки: чистое дерево, тег = карточка
    cfg_path = os.path.join(ROOT, "include", "version_config.h")
    cfg = gv.parse_config(cfg_path)
    m = re.search(r"#\s*define\s+CFG_CONTRACT_VERSION\s+(0[xX][0-9A-Fa-f]+)", open(cfg_path, encoding="utf-8").read())
    contract_u16 = int(m.group(1), 16) if m else 0
    core = "%d.%d.%d" % (cfg["major"], cfg["minor"], cfg["patch"])
    suffix = MAT_SUFFIX.get(cfg["maturity"], "")
    narrow = core + ("-" + suffix if suffix else "")
    want_tag = "v" + narrow
    dirty = bool(git("status", "--porcelain"))
    try:
        tag = git("describe", "--tags", "--exact-match")
    except subprocess.CalledProcessError:
        tag = ""
    print("Выпуск %s (карточка), тег на HEAD: %s, дерево: %s"
          % (narrow, tag or "нет", "ГРЯЗНОЕ" if dirty else "чистое"))
    if not a.allow_dirty:
        if dirty:
            sys.exit("make_release: есть незакоммиченные изменения — сначала коммит")
        if tag != want_tag:
            sys.exit("make_release: на HEAD нужен тег %s (git tag -a %s -m \"...\")" % (want_tag, want_tag))
        run([sys.executable, os.path.join(STD, "check_tag.py"), "--config",
             os.path.join(ROOT, "include", "version_config.h")])

    # 2. Сборка (без сетей WiFi по умолчанию)
    pio = pio_exe()
    benv = {"RELEASE_BUILD": "1"}
    run([pio, "run", "-e", a.env], env=benv)
    run([pio, "run", "-e", a.env, "-t", "buildfs"], env=benv)
    meta_out = run([pio, "project", "metadata", "-e", a.env, "--json-output"], env=benv, capture=True)
    meta = json.loads(meta_out[meta_out.rfind('{"' + a.env + '"'):])[a.env]
    build = os.path.join(ROOT, ".pio", "build", a.env)
    ver = json.load(open(os.path.join(build, "generated", "version.json"), encoding="utf-8"))
    base = ver["filename"] + ("-DIRTY" if dirty else "")

    # Части полного образа: загрузчик, таблица разделов, boot_app0, приложение, файловая система
    parts = [(int(img["offset"], 16), img["path"]) for img in meta["extra"]["flash_images"]]
    app = os.path.join(build, ver["filename"] + ".bin")
    parts.append((int(meta["extra"]["application_offset"], 16), app))
    fs_offset = None
    for line in open(os.path.join(ROOT, "partitions_ota.csv"), encoding="utf-8"):
        cols = [c.strip() for c in line.split(",")]
        if len(cols) >= 4 and cols[2] in ("spiffs", "littlefs"):
            fs_offset = int(cols[3], 16)
    fs_img = os.path.join(build, "spiffs.bin")
    if fs_offset is not None and os.path.exists(fs_img):
        parts.append((fs_offset, fs_img))
    parts.sort()

    # 3. Папка выпуска
    out = os.path.join(ROOT, "releases", "v." + narrow + ("-DIRTY" if dirty else ""))
    if os.path.exists(out):
        sys.exit("make_release: %s уже есть — выпущенная версия не перезаписывается" % out)
    os.makedirs(os.path.join(out, "parts"))
    shutil.copy2(app, os.path.join(out, base + ".bin"))
    part_rows = []
    for off, path in parts:
        name = os.path.basename(path)
        if path == app:
            name = base + ".bin"
        shutil.copy2(path, os.path.join(out, "parts", name))
        part_rows.append((off, name))

    factory = os.path.join(out, base + "-factory.bin")
    core = os.path.join(ROOT, "toolchain", "pio-core")
    if not os.path.isdir(core):
        core = os.path.join(os.path.expanduser("~"), ".platformio")
    esptool = os.path.join(core, "packages", "tool-esptoolpy", "esptool.py")
    merge = [sys.executable, esptool, "--chip", "esp32s3", "merge_bin", "-o", factory,
             "--flash_mode", "keep", "--flash_freq", "keep", "--flash_size", "16MB"]
    for off, name in part_rows:
        merge += ["0x%x" % off, os.path.join(out, "parts", name)]
    run(merge)

    files = [base + ".bin", base + "-factory.bin"] + ["parts/" + n for _, n in part_rows]
    with open(os.path.join(out, "SHA256SUMS"), "w", encoding="utf-8", newline="\n") as fh:
        for f in files:
            fh.write("%s  %s\n" % (sha256(os.path.join(out, f)), f))

    rows = "\n".join("| `0x%x` | `parts/%s` |" % (off, n) for off, n in part_rows)
    readme = """# Выпуск {narrow}

- Сборка: `{full}`
- Изделие образа: {code} (PRODUCT_ID 0x{pid:04X}); контракт {contract}
- Коммит: `{commit}`{dirty_note}
- Профили: см. `device_card.json` на этом коммите. Подпись: нет (схема open, ключей пока нет);
  целостность — `SHA256SUMS`.
- Сети WiFi по умолчанию в образ не входят: задаются в меню часов после прошивки.

## Файлы

| Файл | Назначение |
| --- | --- |
| `{base}.bin` | приложение — для OTA (`pio run -e esp32s3_16mb_ota -t upload` или загрузка .bin) |
| `{base}-factory.bin` | полный образ с адреса `0x0` — для нового устройства |
| `parts/` | части полного образа (таблица ниже) |

| Адрес | Часть |
| --- | --- |
{rows}

## Прошивка нового устройства по USB (без VS Code и PlatformIO)

1. Зажать BOOT, подключить USB (или нажать RESET при зажатом BOOT) — в режиме загрузчика
   номер COM-порта меняется, посмотреть его в диспетчере устройств.
2. Выполнить (Python + `pip install esptool`, или esptool из PlatformIO):

```
python -m esptool --chip esp32s3 --port COMx --baud 921600 write_flash 0x0 {base}-factory.bin
```

3. После прошивки записать идентичность по кабелю: `em` → `1` → `set <изделие> <плата> <механика> [PIN]`.

Полный образ пишет всё с адреса 0x0 до конца файловой системы: пользовательские настройки в
основном NVS сбрасываются, раздел `cfg_nvs` (идентичность) не затрагивается. Для обновления уже
работающих часов используйте `{base}.bin` (OTA).
""".format(narrow=narrow, full=ver["full"], code=ver["product_code"], pid=ver["product_id"],
           contract="%d.%d" % ((contract_u16 >> 8) & 0xFF, contract_u16 & 0xFF),
           commit=git("rev-parse", "HEAD"), dirty_note=" — **DIRTY: не выпуск, проверочный прогон**" if dirty else "",
           base=base, rows=rows)
    with open(os.path.join(out, "README.md"), "w", encoding="utf-8", newline="\n") as fh:
        fh.write(readme)

    print("\nГотово: %s" % out)
    for f in files:
        print("  " + f)
    return 0


if __name__ == "__main__":
    sys.exit(main())
