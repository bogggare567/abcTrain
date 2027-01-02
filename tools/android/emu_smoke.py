#!/usr/bin/env python3
"""Android emulator smoke run for ABC Ear Trainer (stdlib only).

Installs the APK on an already-booted emulator, launches the package's
launcher activity, checks live process, window focus, FATAL EXCEPTION / ANR
and native Fatal signal blocks, and captures up to 4 screenshots. Raw RGBA
screencap avoids slow pure-Python PNG filter reconstruction on 1080x2400
frames; PNGs written via zlib are standard valid PNGs (verified by tests).
Requires >=3 non-uniform screenshots and >=3 distinct md5s with pairwise
visible pixel difference. Pure stdlib, zero pip installs.
"""
import argparse
import hashlib
import json
import math
import re
import struct
import xml.etree.ElementTree as ET
import subprocess
import time
import zlib
from pathlib import Path


def png_chunk(ctype, data):
    return struct.pack(">I", len(data)) + ctype + data + struct.pack(">I", zlib.crc32(ctype + data) & 0xFFFFFFFF)


def encode_png_from_rows(raw_rows, w, h, color_type):
    """Pack contiguous pixel bytes (RGBA or RGB) as a PNG with filter 0 rows."""
    bpp = {2: 3, 6: 4}.get(color_type)
    if bpp is None:
        raise ValueError(f"unsupported output color_type {color_type}")
    scan = bytearray()
    stride = w * bpp
    for y in range(h):
        start = y * stride
        scan.append(0)
        scan.extend(raw_rows[start:start + stride])
    ihdr = struct.pack(">IIBBBBB", w, h, 8, color_type, 0, 0, 0)
    idat = zlib.compress(bytes(scan), 1)
    return b"\x89PNG\r\n\x1a\n" + png_chunk(b"IHDR", ihdr) + png_chunk(b"IDAT", idat) + png_chunk(b"IEND", b"")


def png_decode(data):
    """Full PNG decoder (all filters, color types 0/2/4/6 at 8-bit) - used for validation."""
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
        if ftype == 1:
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
        elif ftype != 0:
            raise ValueError(f"bad PNG filter type {ftype}")
        out[y * stride:(y + 1) * stride] = row
        prev = row
    return width, height, channels, out


def run_adb(serial, args, timeout=30, check=True, binary=False):
    cmd = ["adb", "-s", serial] + list(args)
    r = subprocess.run(cmd, capture_output=True, timeout=timeout)
    if check and r.returncode != 0:
        raise RuntimeError(f"adb failed rc={r.returncode}: {cmd}\n{r.stdout[-300:]!r}\n{r.stderr[-300:]!r}")
    if binary:
        return r.stdout
    return r.stdout.decode("utf-8", errors="replace")


def parse_screencap_raw(raw):
    """Parse raw (non-PNG) `adb exec-out screencap` output -> (w, h, bpp, rgba_or_rgb_bytes, color_type)."""
    if len(raw) < 32:
        raise ValueError(f"screencap raw too short: {len(raw)} bytes")
    w, h, fmt = struct.unpack("<III", raw[:12])
    if not (32 <= w <= 4096 and 32 <= h <= 4096):
        raise ValueError(f"implausible screencap dimensions {w}x{h} from header (len={len(raw)})")
    bpp = 3 if fmt == 3 else 4
    color_type = 2 if bpp == 3 else 6
    for hdr in (12, 16):
        if len(raw) == hdr + w * h * bpp:
            return w, h, bpp, raw[hdr:hdr + w * h * bpp], color_type
    for hdr in (12, 16):
        if len(raw) >= hdr + w * h * bpp:
            return w, h, bpp, raw[hdr:hdr + w * h * bpp], color_type
    raise ValueError(f"raw screencap length {len(raw)} does not match {w}x{h} fmt={fmt}")


def sample_points(buf, w, h, bpp, max_samples=40000):
    total_px = w * h
    step = max(1, total_px // max_samples)
    stride_px = w * bpp
    pts = []
    for idx in range(0, total_px, step):
        y = idx // w
        x = idx - y * w
        o = y * stride_px + x * bpp
        r, g, b = int(buf[o]), int(buf[o + 1]), int(buf[o + 2])
        pts.append((r, g, b))
    return pts


def pts_luma_stats(pts):
    vals = [(r * 299 + g * 587 + b * 114) // 1000 for (r, g, b) in pts]
    n = max(1, len(vals))
    mean = sum(vals) / float(n)
    var = sum((v - mean) ** 2 for v in vals) / float(n)
    return mean, math.sqrt(var)


def pts_diff_ratio(a, b):
    n = min(len(a), len(b))
    if n <= 0:
        return 0.0
    changed = 0
    for i in range(n):
        ra, ga, ba = a[i]
        rb, gb, bb = b[i]
        if max(abs(ra - rb), abs(ga - gb), abs(ba - bb)) > 24:
            changed += 1
    return changed / float(n)


def row_hotspots(buf, w, h, bpp):
    """Pick tap fractions on rows with high luma variance (text/buttons/cards, not empty bg)."""
    cols = 120
    x_step = max(1, w // cols)
    y_step = max(1, h // 140)
    stride_px = w * bpp
    rows = []
    for yy in range(int(h * 0.14), int(h * 0.84), y_step):
        vals = []
        base = yy * stride_px
        for xx in range(0, w, x_step):
            o = base + xx * bpp
            vals.append((int(buf[o]) * 299 + int(buf[o + 1]) * 587 + int(buf[o + 2]) * 114) // 1000)
        if not vals:
            continue
        m = sum(vals) / float(len(vals))
        var = sum((v - m) ** 2 for v in vals) / float(len(vals))
        rows.append((var, yy))
    rows.sort(reverse=True)
    picked = []
    min_sep = max(30, h // 16)
    for _, yy in rows:
        if all(abs(yy - py) > min_sep for py in picked):
            picked.append(yy)
        if len(picked) >= 3:
            break
    out = []
    for yy in picked:
        fy = yy / float(max(1, h))
        for fx in (0.3, 0.5, 0.7):
            out.append((fx, round(fy, 3)))
    return out[:9]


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
    t_start = time.time()
    state = {"fatalNative": 0, "fatalJava": 0, "anr": 0}
    saved = []
    accepted_samples = []

    install_out = run_adb(args.serial, ["install", "-r", args.apk], timeout=300)
    if "Success" not in install_out:
        raise RuntimeError(f"adb install did not report Success: {install_out}")
    print(f"APK installed in {time.time() - t_start:.1f}s", flush=True)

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

    def foreground_and_pid():
        # Single adb round-trip for pid + window focus lines
        out = run_adb(args.serial, ["shell", f"pidof {args.package}; echo __FOCUS_SPLIT__; dumpsys window"], timeout=25, check=False)
        if "__FOCUS_SPLIT__" in out:
            pid_part, win_part = out.split("__FOCUS_SPLIT__", 1)
        else:
            pid_part, win_part = out, ""
        pid = pid_part.strip().split()[0] if pid_part.strip() else ""
        cur_lines = [ln.strip() for ln in win_part.splitlines() if "mCurrentFocus" in ln]
        cur_txt = cur_lines[0] if cur_lines else ""
        in_app = (" u0 " in cur_txt or " u0a" in cur_txt) and "null" not in cur_txt and args.package in cur_txt
        return pid, in_app, cur_txt[:180]

    def ok_button_point_from_uiautomator():
        try:
            xml_txt = run_adb(args.serial, ["shell", "uiautomator dump /sdcard/abc_ui.xml >/dev/null 2>&1; cat /sdcard/abc_ui.xml"], timeout=25, check=False)
            start = xml_txt.find("<hierarchy")
            if start < 0:
                return None
            root = ET.fromstring(xml_txt[start:])
            nodes = list(root.iter("node"))
            # Prefer explicit OK button inside systemui package, then android:id/button1
            preferred = []
            fallback = []
            for el in nodes:
                pkg_n = (el.attrib.get("package") or "").lower()
                txt_n = (el.attrib.get("text") or "").strip().upper()
                rid_n = (el.attrib.get("resource-id") or "").lower()
                clickable_n = (el.attrib.get("clickable") or "") == "true"
                b = el.attrib.get("bounds") or ""
                m = re.match(r"^\[(\d+),(\d+)\]\[(\d+),(\d+)\]$", b)
                if not m:
                    continue
                x1, y1, x2, y2 = (int(v) for v in m.groups())
                if x2 <= x1 or y2 <= y1:
                    continue
                cx, cy = (x1 + x2) // 2, (y1 + y2) // 2
                if txt_n in ("OK", "ОК", "GOT IT") or rid_n.endswith(("button1", ":id/ok", "/ok")):
                    preferred.append((cx, cy))
                elif clickable_n and ("ok" in txt_n or "confirm" in txt_n):
                    fallback.append((cx, cy))
            if preferred or fallback:
                return (preferred or fallback)[0]
        except Exception as e:
            print(f"uiautomator parse issue: {e}", flush=True)
        return None

    def dismiss_immersive_dialog(tag):
        # Android's ImmersiveModeConfirmation ignores 'am start' and often plain BACK.
        # 1) Confirm via documented Global setting (SettingsObserver hides dialog).
        # 2) Otherwise tap the dialog's real OK button from uiautomator bounds.
        # 3) Fallback KEYCODE_BACK.
        run_adb(args.serial, ["shell", "settings", "put", "global", "immersive_mode_confirmations", args.package], timeout=15, check=False)
        time.sleep(2)
        _, in_app_now, cur_txt = foreground_and_pid()
        if in_app_now or "ImmersiveModeConfirmation" not in cur_txt:
            print(f"{tag}: ImmersiveModeConfirmation cleared via settings key", flush=True)
            return

        pt = ok_button_point_from_uiautomator()
        if pt is not None:
            print(f"{tag}: tapping ImmersiveModeConfirmation OK button at {pt}", flush=True)
            run_adb(args.serial, ["shell", "input", "tap", str(pt[0]), str(pt[1])], timeout=20, check=False)
            time.sleep(2)
            _, in_app_now, cur_txt = foreground_and_pid()
            if in_app_now or "ImmersiveModeConfirmation" not in cur_txt:
                return

        print(f"{tag}: fallback KEYCODE_BACK for ImmersiveModeConfirmation", flush=True)
        run_adb(args.serial, ["shell", "input", "keyevent", "KEYCODE_BACK"], timeout=20, check=False)
        time.sleep(2)

    def ensure_foreground(tag):
        pid, in_app, cur_txt = foreground_and_pid()
        if not in_app and "ImmersiveModeConfirmation" in cur_txt:
            dismiss_immersive_dialog(tag)
            pid, in_app, cur_txt = foreground_and_pid()
        if not in_app:
            print(f"{tag}: app not current focus ({cur_txt}), bringing app to front", flush=True)
            run_adb(args.serial, ["shell", "am", "start", "-n", activity], timeout=30, check=False)
            time.sleep(5)
            pid, in_app, cur_txt = foreground_and_pid()
            print(f"{tag}: after relaunch focus={cur_txt} pid={pid!r}", flush=True)
        return pid

    def scan_crash_logs(tag, tail_only=True):
        flag_args = ["-d", "-v", "brief"] + (["-t", "2500"] if tail_only else [])
        logs = run_adb(args.serial, ["shell", "logcat", *flag_args], timeout=30, check=False)
        lines = logs.splitlines()
        fatal_java = 0
        for i, ln in enumerate(lines):
            if "FATAL EXCEPTION" in ln:
                win = "\n".join(lines[max(0, i - 2):min(len(lines), i + 25)])
                if args.package in win:
                    fatal_java += 1
        anr = sum(1 for ln in lines if "ANR in" in ln and args.package in ln)
        native = 0
        for i, ln in enumerate(lines):
            if "Fatal signal" in ln:
                win = "\n".join(lines[i:min(len(lines), i + 35)])
                if f">>> {args.package} <<<" in win or f"Cmdline: {args.package}" in win or args.package in ln:
                    native += 1
        # Avoid double counting same crash lines on repeated scans: store max observed
        state["fatalJava"] = max(state["fatalJava"], fatal_java)
        state["anr"] = max(state["anr"], anr)
        state["fatalNative"] = max(state["fatalNative"], native)
        if state["fatalJava"] or state["anr"] or state["fatalNative"]:
            raise RuntimeError(f"{tag}: FATAL JAVA={state['fatalJava']}, ANR={state['anr']}, native Fatal signal={state['fatalNative']}")

    def assert_healthy(tag, full=False):
        pid, in_app, cur_txt = foreground_and_pid()
        if not pid:
            # One explicit clean relaunch attempt if no native/java crash logged; then strict re-check
            scan_crash_logs(tag + " pre-relaunch", tail_only=True)
            run_adb(args.serial, ["shell", "am", "start", "-n", activity], timeout=30)
            time.sleep(8)
            pid, in_app, cur_txt = foreground_and_pid()
        if not pid:
            scan_crash_logs(tag + " no-pid", tail_only=False)
            raise RuntimeError(f"package {args.package} process not running at {tag} (focus={cur_txt})")
        scan_crash_logs(tag, tail_only=not full)
        return pid

    for perm in (
        "android.permission.POST_NOTIFICATIONS",
        "android.permission.READ_MEDIA_AUDIO",
        "android.permission.READ_MEDIA_IMAGES",
        "android.permission.READ_MEDIA_VIDEO",
        "android.permission.READ_EXTERNAL_STORAGE",
    ):
        run_adb(args.serial, ["shell", "pm", "grant", args.package, perm], timeout=15, check=False)

    run_adb(args.serial, ["shell", "settings", "put", "global", "immersive_mode_confirmations", args.package], timeout=15, check=False)
    run_adb(args.serial, ["shell", "am", "force-stop", args.package], timeout=20, check=False)
    run_adb(args.serial, ["shell", "logcat", "-c"], timeout=20, check=False)
    run_adb(args.serial, ["shell", "am", "start", "-n", activity], timeout=30)

    def capture_screen():
        raw = run_adb(args.serial, ["exec-out", "screencap"], timeout=30, binary=True)
        return parse_screencap_raw(raw)

    # Cold start settle and first screenshot (retry up to 3 times for slow first frame)
    first_body = first_meta = None
    for attempt in range(3):
        time.sleep(10 if attempt == 0 else 6)
        ensure_foreground(f"first-capture-{attempt}")
        w, h, bpp, body, ctype = capture_screen()
        pts = sample_points(body, w, h, bpp, 25000)
        m, sd = pts_luma_stats(pts)
        pid, in_app, _ = foreground_and_pid()
        print(f"first capture attempt {attempt}: pid={pid!r} inFocus={in_app} size={w}x{h} lumaStd={sd:.2f} elapsed={time.time() - t_start:.1f}s", flush=True)
        if pid and sd > 5.0:
            first_body, first_meta = (body, ctype), (w, h, bpp)
            break

    if first_body is None:
        raise RuntimeError("failed to get non-uniform first screenshot after 3 attempts")

    w, h = first_meta[0], first_meta[1]
    labels = ["start", "after-tap", "round", "answer-or-result"]

    def try_save(body, ctype, label, action_desc):
        pts = sample_points(body, w, h, 3 if ctype == 2 else 4, 25000)
        mean, std = pts_luma_stats(pts)
        if mean < 3.0 and std < 8.0:
            print(f"skip ({action_desc}): near-black (std={std:.2f})", flush=True)
            return False
        min_diff = 1.0
        for prev in accepted_samples:
            min_diff = min(min_diff, pts_diff_ratio(pts, prev))
        if std <= 5.0 or min_diff < 0.01:
            print(f"skip ({action_desc}): std={std:.2f} minDiff={min_diff:.4f}", flush=True)
            return False
        raw_len = w * h * (3 if ctype == 2 else 4)
        png_bytes = encode_png_from_rows(body[:raw_len], w, h, ctype)
        md5 = hashlib.md5(png_bytes).hexdigest()
        if any(md5 == r["md5"] for r in saved):
            print(f"skip ({action_desc}): md5 duplicate", flush=True)
            return False
        fname = f"{len(saved) + 1:02d}-{label}.png"
        (out_dir / fname).write_bytes(png_bytes)
        rec = {
            "file": fname,
            "label": label,
            "action": action_desc,
            "width": w,
            "height": h,
            "md5": md5,
            "lumaMean": round(mean, 2),
            "lumaStdDev": round(std, 2),
            "minDiffRatioFromAllSaved": round(min_diff, 4),
            "bytes": len(png_bytes),
        }
        saved.append(rec)
        accepted_samples.append(pts)
        print(f"ACCEPTED {fname} ({w}x{h}, {len(png_bytes)} B) std={std:.2f} minDiff={min_diff:.4f} action={action_desc} t={time.time() - t_start:.1f}s", flush=True)
        return True

    try:
        try_save(first_body[0], first_body[1], labels[0], "cold launch settle")
    except Exception:
        first_body = None
        raise

    assert_healthy("after first screenshot")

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
    actions_done = 0

    def perform_and_capture(desc, kind, a=0.5, b=0.5, c=0.5, d=0.5):
        nonlocal actions_done
        actions_done += 1
        assert_healthy(f"before action {actions_done} ({kind})")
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
        time.sleep(4)
        _, in_app_now, cur_txt_now = foreground_and_pid()
        if not in_app_now:
            ensure_foreground(f"post-{actions_done}")
            desc += " (re-ensured app foreground)"
        _, _, _, body, ctype = capture_screen()
        return try_save(body, ctype, labels[min(len(saved), len(labels) - 1)], desc)

    budget_deadline = time.time() + 270

    for spec in curated:
        if len(saved) >= 4 or time.time() > budget_deadline:
            break
        perform_and_capture("curated", spec[0], *spec[1:])

    extra = 0
    while len(saved) < 3 and extra < 14 and time.time() < budget_deadline:
        extra += 1
        _, _, _, body, ctype = capture_screen()
        spots = row_hotspots(body, w, h, 3 if ctype == 2 else 4)
        for fx, fy in spots:
            if len(saved) >= 4 or time.time() > budget_deadline:
                break
            if perform_and_capture(f"hotspot-{extra}", "tap", fx, fy):
                break
        if len(saved) >= 3 or time.time() > budget_deadline:
            break
        if perform_and_capture(f"back-nav-{extra}", "back"):
            continue
        if extra in (3, 7, 11):
            run_adb(args.serial, ["shell", "am", "force-stop", args.package], timeout=20, check=False)
            run_adb(args.serial, ["shell", "am", "start", "-n", activity], timeout=30)
            time.sleep(8)
            ensure_foreground(f"relaunch-{extra}")
            _, _, _, body, ctype = capture_screen()
            try_save(body, ctype, "relaunch", f"clean am start relaunch #{extra}")

    pid_final = assert_healthy("after all screenshots", full=True)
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
        "pidAfterLaunch": pid_final,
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
    print(f"ANDROID EMULATOR SMOKE OK in {time.time() - t_start:.1f}s:", json.dumps({"distinctMd5": distinct_md5, "count": len(saved), "activity": activity}), flush=True)


if __name__ == "__main__":
    try:
        main()
    except Exception as exc:
        import sys as _sys
        import traceback
        argv = _sys.argv[1:]

        def arg_val(flag, default):
            if flag in argv:
                i = argv.index(flag)
                if i + 1 < len(argv):
                    return argv[i + 1]
            return default

        out_d = Path(arg_val("--out-dir", "emu-shots"))
        ser = arg_val("--serial", "emulator-5554")
        pkg = arg_val("--package", "ru.soundkorb.abctrain")
        lc_tail = ""
        try:
            lc_tail = run_adb(ser, ["shell", "logcat", "-d", "-v", "brief"], timeout=25, check=False)[-60000:]
        except Exception:
            pass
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
