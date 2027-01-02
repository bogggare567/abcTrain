#!/usr/bin/env python3
"""Android emulator smoke run for ABC Ear Trainer (stdlib only).

Installs the APK on an already-booted emulator, launches the package's
launcher activity, asserts no FATAL EXCEPTION / ANR and a live process,
and takes 4 screenshots that must be non-uniform (pixel stddev > 5.0) and
pairwise visually distinct (>= 1% of pixels changed by >24/255, >= 3
distinct md5s). Pure Python PNG decoder (zlib + struct), zero pip installs.
"""
import argparse
import hashlib
import json
import math
import os
import struct
import subprocess
import time
import zlib
from pathlib import Path


def png_decode(data):
    """Decode 8-bit non-interlaced RGB/RGBA/gray PNG bytes to (w, h, ch, bytearray pixels)."""
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("not a PNG (bad signature)")
    pos = 8
    width = height = bit_depth = color_type = interlace = 0
    idat = bytearray()
    while pos + 8 <= len(data):
        length = struct.unpack(">I", data[pos:pos + 4])[0]
        ctype = data[pos + 4:pos + 8]
        chunk = data[pos + 8:pos + 8 + length]
        pos += 12 + length
        if ctype == b"IHDR":
            width, height, bit_depth, color_type, comp, filt, interlace = struct.unpack(">IIBBBBB", chunk)
            if comp != 0 or filt != 0:
                raise ValueError("unsupported PNG compression/filter method")
        elif ctype == b"IDAT":
            idat.extend(chunk)
        elif ctype == b"IEND":
            break

    if bit_depth != 8 or interlace != 0:
        raise ValueError(f"unsupported PNG depth/interlace: {bit_depth}/{interlace}")
    channels = {0: 1, 2: 3, 4: 2, 6: 4}.get(color_type)
    if channels is None:
        raise ValueError(f"unsupported PNG color type {color_type}")

    raw = zlib.decompress(bytes(idat))
    stride = width * channels
    expected = (stride + 1) * height
    if len(raw) < expected:
        raise ValueError(f"PNG raw data too short: {len(raw)} < {expected}")

    out = bytearray(stride * height)
    prev = bytearray(stride)
    for y in range(height):
        row_start = y * (stride + 1)
        ftype = raw[row_start]
        row = bytearray(raw[row_start + 1:row_start + 1 + stride])
        if ftype == 0:
            pass
        elif ftype == 1:
            for x in range(channels, stride):
                row[x] = (row[x] + row[x - channels]) & 0xFF
        elif ftype == 2:
            for x in range(stride):
                row[x] = (row[x] + prev[x]) & 0xFF
        elif ftype == 3:
            for x in range(stride):
                left = row[x - channels] if x >= channels else 0
                row[x] = (row[x] + ((left + prev[x]) >> 1)) & 0xFF
        elif ftype == 4:
            for x in range(stride):
                a = row[x - channels] if x >= channels else 0
                b = prev[x]
                c = prev[x - channels] if x >= channels else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                row[x] = (row[x] + pr) & 0xFF
        else:
            raise ValueError(f"bad PNG filter type {ftype}")
        out[y * stride:(y + 1) * stride] = row
        prev = row
    return width, height, channels, out


def luma_stats(pixels, channels):
    # Subsample at most ~200k pixels for speed
    total_px = len(pixels) // channels
    step = max(1, total_px // 200000)
    vals = []
    for idx in range(0, total_px, step):
        o = idx * channels
        if channels >= 3:
            l = (int(pixels[o]) * 299 + int(pixels[o + 1]) * 587 + int(pixels[o + 2]) * 114) // 1000
        else:
            l = int(pixels[o])
        vals.append(l)
    n = len(vals)
    mean = sum(vals) / float(n)
    var = sum((v - mean) ** 2 for v in vals) / float(n)
    return mean, math.sqrt(var)


def diff_ratio(a, b, channels):
    # Compare subsampled pixels at stride up to 64 px steps for fast pairwise check
    pa = len(a) // channels
    pb = len(b) // channels
    n = min(pa, pb)
    step = max(1, n // 50000)
    checked = changed = 0
    for idx in range(0, n, step):
        o = idx * channels
        d = max(abs(int(a[o + c]) - int(b[o + c])) for c in range(min(3, channels)))
        if d > 24:
            changed += 1
        checked += 1
    return changed / float(max(1, checked))


def run_adb(serial, args, timeout=40, check=True, binary=False):
    cmd = ["adb", "-s", serial] + list(args)
    r = subprocess.run(cmd, capture_output=True, timeout=timeout)
    if check and r.returncode != 0:
        raise RuntimeError(f"adb failed rc={r.returncode}: {cmd}\n{r.stdout[-300:]}\n{r.stderr[-300:]}")
    if binary:
        return r.stdout
    return r.stdout.decode("utf-8", errors="replace")


def screencap(serial):
    raw = run_adb(serial, ["exec-out", "screencap", "-p"], timeout=40, binary=True)
    return raw, png_decode(raw)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--apk", required=True)
    ap.add_argument("--out-dir", required=True)
    ap.add_argument("--serial", default="emulator-5554")
    ap.add_argument("--package", default="ru.soundkorb.abctrain")
    ap.add_argument("--facts-json", default="")
    ap.add_argument("--abi", default="")
    args = ap.parse_args()

    out_dir = Path(args.out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)

    install_out = run_adb(args.serial, ["install", "-r", args.apk], timeout=240)
    if "Success" not in install_out:
        raise RuntimeError(f"adb install did not report Success: {install_out}")

    # Resolve launchable activity via package manager on device
    resolve = run_adb(args.serial, ["shell", "cmd", "package", "resolve-activity", "--brief",
                                    "-c", "android.intent.category.LAUNCHER", args.package], timeout=30)
    activity = ""
    for line in resolve.splitlines():
        line = line.strip()
        if "/" in line and not line.startswith("priority="):
            activity = line
    if not activity:
        activity = f"{args.package}/.MainActivity"
    print(f"launcher activity resolved: {activity}", flush=True)

    for perm in (
        "android.permission.POST_NOTIFICATIONS",
        "android.permission.READ_MEDIA_AUDIO",
        "android.permission.READ_MEDIA_IMAGES",
        "android.permission.READ_MEDIA_VIDEO",
        "android.permission.READ_EXTERNAL_STORAGE",
    ):
        run_adb(args.serial, ["shell", "pm", "grant", args.package, perm], timeout=15, check=False)

    run_adb(args.serial, ["shell", "am", "force-stop", args.package], timeout=20, check=False)
    run_adb(args.serial, ["shell", "logcat", "-c"], timeout=20, check=False)
    run_adb(args.serial, ["shell", "am", "start", "-n", activity], timeout=30)

    def foreground_info():
        focus = run_adb(args.serial, ["shell", "dumpsys", "window"], timeout=25, check=False)
        cur_lines = [ln.strip() for ln in focus.splitlines() if "mCurrentFocus" in ln]
        app_lines = [ln.strip() for ln in focus.splitlines() if "mFocusedApp" in ln]
        cur_txt = cur_lines[0] if cur_lines else ""
        # A real focused window line names package/Activity or System UI dialog
        has_window_focus = (" u0 " in cur_txt or " u0a" in cur_txt) and "null" not in cur_txt
        in_app = has_window_focus and (args.package in cur_txt)
        return in_app, (cur_txt + " | " + (app_lines[0] if app_lines else ""))[:260]

    def ensure_foreground(tag):
        in_app, txt = foreground_info()
        if not in_app:
            print(f"{tag}: app not current focus ({txt}), bringing app to front", flush=True)
            run_adb(args.serial, ["shell", "am", "start", "-n", activity], timeout=30, check=False)
            time.sleep(6)
            _, txt2 = foreground_info()
            print(f"{tag}: focus after relaunch: {txt2}", flush=True)

    # Screen size from first capture (retry up to 3 times on slow cold start)
    first_bytes = first_png = None
    for attempt in range(3):
        time.sleep(12 if attempt == 0 else 8)
        ensure_foreground(f"first-capture-{attempt}")
        time.sleep(2)
        first_bytes, first_png = screencap(args.serial)
        w, h, ch, first_pixels = first_png
        _m, sd = luma_stats(first_pixels, ch)
        pid_now = run_adb(args.serial, ["shell", "pidof", args.package], timeout=15, check=False).strip()
        print(f"first capture attempt {attempt}: pid={pid_now!r} lumaStd={sd:.2f}", flush=True)
        if pid_now and sd > 5.0:
            break

    def assert_healthy(tag):
        pid = run_adb(args.serial, ["shell", "pidof", args.package], timeout=15, check=False).strip()
        if not pid:
            raise RuntimeError(f"package {args.package} process not running at {tag}")
        logs = run_adb(args.serial, ["shell", "logcat", "-d", "-v", "brief"], timeout=40, check=False)
        pkg_logs = [ln for ln in logs.splitlines() if args.package in ln or "FATAL EXCEPTION" in ln or "ANR in" in ln]
        # Strict check: FATAL EXCEPTION block followed by our package, or ANR in our package
        lines = logs.splitlines()
        fatal_blocks = 0
        for i, ln in enumerate(lines):
            if "FATAL EXCEPTION" in ln:
                window = "\n".join(lines[max(0, i - 2):min(len(lines), i + 25)])
                if args.package in window:
                    fatal_blocks += 1
        anr_blocks = sum(1 for ln in lines if "ANR in" in ln and args.package in ln)
        native_fatal = 0
        for i, ln in enumerate(lines):
            if "Fatal signal" in ln and ("F/libc" in ln or "DEBUG" in ln):
                window = "\n".join(lines[i:min(len(lines), i + 14)])
                if f">>> {args.package} <<<" in window or args.package in ln:
                    native_fatal += 1
        state["fatalNative"] = native_fatal
        state["fatalJava"] = fatal_blocks
        state["anr"] = anr_blocks
        if fatal_blocks or anr_blocks or native_fatal:
            raise RuntimeError(f"{tag}: FATAL EXCEPTION blocks={fatal_blocks}, ANR blocks={anr_blocks}, native Fatal signal={native_fatal}\n" + "\n".join(pkg_logs[-30:]))
        return pid

    state = {"fatalNative": 0, "fatalJava": 0, "anr": 0}
    pid0 = assert_healthy("after launch")
    m0, sd0 = luma_stats(first_pixels, ch)
    if sd0 <= 5.0:
        raise RuntimeError(f"first screenshot too uniform (black/solid screen?): stddev={sd0:.2f}")

    saved = []
    accepted_pixels = []

    def try_save(png_bytes, decoded, label, action_desc):
        ww, hh, cc, px = decoded
        mean, std = luma_stats(px, cc)
        md5 = hashlib.md5(png_bytes).hexdigest()
        min_diff = 1.0
        for prev_px, prev_cc in accepted_pixels:
            dr = diff_ratio(px, prev_px, cc)
            min_diff = min(min_diff, dr)
        if mean < 3.0 and std < 8.0:
            print(f"skip candidate ({action_desc}): near-black uniform (std={std:.2f})", flush=True)
            return False
        if std <= 5.0 or min_diff < 0.01:
            print(f"skip candidate ({action_desc}): std={std:.2f}, minDiffRatio={min_diff:.4f}", flush=True)
            return False
        fname = f"{len(saved) + 1:02d}-{label}.png"
        (out_dir / fname).write_bytes(png_bytes)
        rec = {
            "file": fname,
            "label": label,
            "action": action_desc,
            "width": ww,
            "height": hh,
            "md5": md5,
            "lumaMean": round(mean, 2),
            "lumaStdDev": round(std, 2),
            "minDiffRatioFromAllSaved": round(min_diff, 4),
            "bytes": len(png_bytes),
        }
        saved.append(rec)
        accepted_pixels.append((px, cc))
        print(f"ACCEPTED {fname} action={action_desc} std={std:.2f} minDiff={min_diff:.4f}", flush=True)
        return True

    # Screenshot 1 (start screen, checked above) + up to 9 interactive steps to collect 4 distinct screens
    labels = ["start", "after-tap", "round", "answer-or-result"]
    try_save(first_bytes, first_png, labels[0], "cold launch + 14s settle")

    # Curated points matching real layout fractions (Welcome next/continue row ~0.90,
    # primary buttons ~0.75-0.80 right, card rows in upper-middle grid).
    curated = [
        ("tap", 0.78, 0.90),
        ("tap", 0.65, 0.90),
        ("tap", 0.50, 0.35),
        ("tap", 0.30, 0.42),
        ("tap", 0.70, 0.42),
        ("tap", 0.50, 0.58),
        ("tap", 0.28, 0.58),
        ("tap", 0.72, 0.58),
        ("tap", 0.50, 0.72),
        ("tap", 0.75, 0.86),
    ]

    def row_hotspots(px, ch, ww, hh):
        # Rows with high local luma variance in middle band contain text/buttons/cards
        # rather than flat background. Pure Python subsampled scan (<= 160 cols).
        cols = min(160, max(16, ww // 6))
        x_step = max(1, (ww * ch) // cols)
        stride = ww * ch
        candidates = []
        y0, y1 = int(hh * 0.14), int(hh * 0.84)
        y_step = max(1, hh // 160)
        for yy in range(y0, y1, y_step):
            base = yy * stride
            vals = []
            for xx in range(0, stride, x_step):
                o = base + xx
                l = (int(px[o]) * 299 + int(px[o + 1]) * 587 + int(px[o + 2]) * 114) // 1000 if ch >= 3 else int(px[o])
                vals.append(l)
            if not vals:
                continue
            m = sum(vals) / float(len(vals))
            var = sum((v - m) ** 2 for v in vals) / float(len(vals))
            candidates.append((var, yy))
        candidates.sort(reverse=True)
        picked = []
        for _, yy in candidates:
            if all(abs(yy - py) > max(28, hh // 18) for _, py in picked):
                frac_y = yy / float(max(1, hh))
                for fx in (0.32, 0.5, 0.68):
                    picked.append((fx, round(frac_y, 3)))
            if len(picked) >= 9:
                break
        return picked[:9]

    actions_done = 0

    def perform_and_capture(desc, kind, a=0.5, b=0.5, c=0.5, d=0.5):
        nonlocal actions_done
        actions_done += 1
        assert_healthy(f"before action {actions_done} ({desc})")
        in_app, _ = foreground_info()
        if not in_app:
            ensure_foreground(f"pre-{actions_done}")
        if kind == "tap":
            x, y = int(w * a), int(h * b)
            run_adb(args.serial, ["shell", "input", "tap", str(x), str(y)], timeout=20)
            desc = f"{desc}: tap ({x},{y}) fraction ({a:.2f},{b:.2f})"
        elif kind == "swipe":
            x1, y1, x2, y2 = int(w * a), int(h * b), int(w * c), int(h * d)
            run_adb(args.serial, ["shell", "input", "swipe", str(x1), str(y1), str(x2), str(y2), "350"], timeout=20)
            desc = f"{desc}: swipe ({x1},{y1})->({x2},{y2})"
        elif kind == "back":
            run_adb(args.serial, ["shell", "input", "keyevent", "KEYCODE_BACK"], timeout=20)
            desc = f"{desc}: KEYCODE_BACK"
        time.sleep(5)
        # If a Back or tap exited our app to launcher, bring our app back (relaunch counts as app navigation, not crash)
        in_app_now, focus_now = foreground_info()
        if not in_app_now:
            run_adb(args.serial, ["shell", "am", "start", "-n", activity], timeout=30)
            time.sleep(6)
            desc += " (brought app back to foreground)"
        png_bytes, decoded = screencap(args.serial)
        return try_save(png_bytes, decoded, labels[min(len(saved), len(labels) - 1)], desc)

    for spec in curated:
        if len(saved) >= 4:
            break
        perform_and_capture("curated", spec[0], *spec[1:])

    # Adaptive second pass: use current screen variance hotspots, and alternate BACK
    # (returns to a previously visited screen) with fresh hotspot taps to collect >=3.
    extra = 0
    while len(saved) < 3 and extra < 16:
        extra += 1
        png_bytes, decoded = screencap(args.serial)
        ww, hh, cc, cur_px = decoded
        spots = row_hotspots(cur_px, cc, ww, hh)
        added_this_round = False
        for fx, fy in spots:
            if len(saved) >= 4:
                break
            if perform_and_capture(f"hotspot-{extra}", "tap", fx, fy):
                added_this_round = True
                break
        if len(saved) >= 3:
            break
        # BACK then screenshot: prior screen differs from current screen
        if perform_and_capture(f"back-nav-{extra}", "back"):
            continue
        if not added_this_round and extra in (3, 8, 12):
            # Fresh relaunch (cold-start root screen) gives a distinct baseline vs current
            run_adb(args.serial, ["shell", "am", "force-stop", args.package], timeout=20, check=False)
            run_adb(args.serial, ["shell", "am", "start", "-n", activity], timeout=30)
            time.sleep(10)
            ensure_foreground(f"cold-relaunch-{extra}")
            png_b, dec_b = screencap(args.serial)
            try_save(png_b, dec_b, "relaunch", f"clean relaunch #{extra} (no force-crash, normal am start)")

    assert_healthy("after all screenshots")

    distinct_md5 = len(set(r["md5"] for r in saved))
    if distinct_md5 < 3 or len(saved) < 3:
        raise RuntimeError(f"need >=3 distinct screenshots, got count={len(saved)} distinctMd5={distinct_md5}")

    facts = {}
    if args.facts_json and Path(args.facts_json).is_file():
        facts = json.loads(Path(args.facts_json).read_text(encoding="utf-8"))

    model = run_adb(args.serial, ["shell", "getprop", "ro.product.model"], timeout=15, check=False).strip()
    rel = run_adb(args.serial, ["shell", "getprop", "ro.build.version.release"], timeout=15, check=False).strip()
    abis_prop = run_adb(args.serial, ["shell", "getprop", "ro.product.cpu.abilist"], timeout=15, check=False).strip()

    report = {
        "ok": True,
        "packageId": args.package,
        "activity": activity,
        "pidAfterLaunch": pid0,
        "screenWidth": w,
        "screenHeight": h,
        "emulatorModel": model,
        "androidRelease": rel,
        "emulatorAbiList": abis_prop,
        "apkAbiChecked": args.abi,
        "fatalExceptionBlocks": state["fatalJava"],
        "anrBlocks": state["anr"],
        "nativeFatalSignalBlocks": state["fatalNative"],
        "actionsPerformed": actions_done,
        "screenshotCount": len(saved),
        "distinctMd5Count": distinct_md5,
        "screenshots": saved,
        "packageFacts": facts,
    }
    (out_dir / "android-emu-report.json").write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print("ANDROID EMULATOR SMOKE OK:", json.dumps({"distinctMd5": distinct_md5, "count": len(saved), "activity": activity}), flush=True)


if __name__ == "__main__":
    try:
        main()
    except Exception as exc:
        import sys as _sys
        import traceback
        out_d = None
        argv = _sys.argv[1:]
        if "--out-dir" in argv:
            try:
                out_d = Path(argv[argv.index("--out-dir") + 1])
            except Exception:
                out_d = None
        ser = "emulator-5554"
        if "--serial" in argv:
            ser = argv[argv.index("--serial") + 1]
        pkg = "ru.soundkorb.abctrain"
        if "--package" in argv:
            pkg = argv[argv.index("--package") + 1]
        lc_tail = ""
        try:
            lc_tail = run_adb(ser, ["shell", "logcat", "-d", "-v", "brief"], timeout=30, check=False)[-60000:]
        except Exception:
            pass
        if out_d is not None:
            try:
                out_d.mkdir(parents=True, exist_ok=True)
                shots = sorted(p.name for p in out_d.glob("*.png"))
                rep = {
                    "ok": False,
                    "packageId": pkg,
                    "error": str(exc),
                    "savedPngFiles": shots,
                    "logcatTail": lc_tail[-30000:],
                }
                (out_d / "android-emu-report.json").write_text(json.dumps(rep, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
                (out_d / "logcat-tail.txt").write_text(lc_tail, encoding="utf-8")
            except Exception as werr:
                print("failed to write failure report:", werr, file=_sys.stderr)
        traceback.print_exc()
        _sys.exit(1)
