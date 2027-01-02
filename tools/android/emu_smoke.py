#!/usr/bin/env python3
"""Android emulator route smoke run for ABC Ear Trainer (stdlib only).

Installs APK, launches launcher activity, dismisses Android's immersive prompt,
walks the real UI route by reading pixels of each screen:
  onboarding (Step 1) -> NEXT -> Step 2 (Continue without account) ->
  Home exercise list (Trainings) -> first exercise row -> StartSheet Start ->
  Training question screen -> A/B listen toggle action.

Transition honesty: background waves animate continuously on onboarding, so full
PNG md5 is NEVER used to prove navigation. Screen changes are proved by strong
pixel differences in static zones (top header strip and bottom button strip) and
per-screen structural pixel checks (blue primary button geometry, exercise row
text bands, pair button fill change). Any failure to reach list or game exits 1.
"""
import argparse
import hashlib
import json
import math
import re
import struct
import subprocess
import time
import xml.etree.ElementTree as ET
import zlib
from pathlib import Path

TRANSITION_STATIC_DIFF_MIN = 0.03
STATIC_PIXEL_DIFF_THRESHOLD = 50
PAIR_ZONE_DIFF_MIN = 0.04
PAIR_PIXEL_DIFF_THRESHOLD = 35
HOME_TEXT_BANDS_MIN = 7

STATIC_ZONES_DESC = "header x[0.04,0.96] y[0.03,0.18] and bottomButtons x[0.04,0.96] y[0.91,0.99], channel max-abs-diff > 50"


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
        elif ctype == b"IDAT":
            idat.extend(chunk)
        elif ctype == b"IEND":
            break
    if bit_depth != 8 or interlace != 0:
        raise ValueError(f"unsupported PNG depth/interlace {bit_depth}/{interlace}")
    channels = {0: 1, 2: 3, 4: 2, 6: 4}.get(color_type)
    raw = zlib.decompress(bytes(idat))
    stride = width * channels
    out = bytearray(stride * height)
    prev = bytearray(stride)
    for y in range(height):
        rs = y * (stride + 1)
        ft = raw[rs]
        row = bytearray(raw[rs + 1:rs + 1 + stride])
        if ft == 1:
            for x in range(channels, stride):
                row[x] = (row[x] + row[x - channels]) & 0xFF
        elif ft == 2:
            for x in range(stride):
                row[x] = (row[x] + prev[x]) & 0xFF
        elif ft == 3:
            for x in range(stride):
                left = row[x - channels] if x >= channels else 0
                row[x] = (row[x] + ((left + prev[x]) >> 1)) & 0xFF
        elif ft == 4:
            for x in range(stride):
                a = row[x - channels] if x >= channels else 0
                b = prev[x]
                c = prev[x - channels] if x >= channels else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                row[x] = (row[x] + pr) & 0xFF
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
    if len(raw) < 32:
        raise ValueError(f"screencap raw too short: {len(raw)} bytes")
    w, h, fmt = struct.unpack("<III", raw[:12])
    if not (32 <= w <= 4096 and 32 <= h <= 4096):
        raise ValueError(f"implausible screencap dimensions {w}x{h} (len={len(raw)})")
    bpp = 3 if fmt == 3 else 4
    color_type = 2 if bpp == 3 else 6
    for hdr in (12, 16):
        if len(raw) == hdr + w * h * bpp:
            return w, h, bpp, raw[hdr:hdr + w * h * bpp], color_type
    for hdr in (12, 16):
        if len(raw) >= hdr + w * h * bpp:
            return w, h, bpp, raw[hdr:hdr + w * h * bpp], color_type
    raise ValueError(f"raw screencap length {len(raw)} does not match {w}x{h} fmt={fmt}")


def luma_stats_sample(buf, w, h, bpp, max_samples=25000):
    total_px = w * h
    step = max(1, total_px // max_samples)
    stride = w * bpp
    vals = []
    for idx in range(0, total_px, step):
        y = idx // w
        x = idx - y * w
        o = y * stride + x * bpp
        vals.append((int(buf[o]) * 299 + int(buf[o + 1]) * 587 + int(buf[o + 2]) * 114) // 1000)
    n = max(1, len(vals))
    mean = sum(vals) / float(n)
    var = sum((v - mean) ** 2 for v in vals) / float(n)
    return mean, math.sqrt(var)


def find_blue_blocks(buf, w, h, bpp, y_min_frac=0.40):
    """Largest solid blue primary button rects; bridges text gaps along rows."""
    stride = w * bpp
    min_span = int(w * 0.15)
    max_bridge_x = max(32, int(w * 0.06))
    blocks = []
    cur = None
    y = int(h * y_min_frac)
    while y < h:
        xs = []
        base = y * stride
        for x in range(0, w, 2):
            o = base + x * bpp
            r, g, b = int(buf[o]), int(buf[o + 1]), int(buf[o + 2])
            if r < 130 and g > 110 and b > 155 and (b - r) > 65 and (b - g) > 25:
                xs.append(x)
        best_x0 = best_x1 = 0
        best_span = 0
        i = 0
        n = len(xs)
        while i < n:
            sx = xs[i]
            last = sx
            j = i + 1
            while j < n and xs[j] - last <= max_bridge_x:
                last = xs[j]
                j += 1
            span = last - sx
            if span > best_span:
                best_span = span
                best_x0 = sx
                best_x1 = last
            i = j
        if best_span >= min_span:
            if cur is not None and (y - cur["last_row"]) <= 9 and abs(best_x0 - cur["x0"]) <= 28 and abs(best_x1 - cur["x1"]) <= 28:
                cur["y1"] = y
                cur["last_row"] = y
                cur["x0"] = min(cur["x0"], best_x0)
                cur["x1"] = max(cur["x1"], best_x1)
            else:
                if cur is not None:
                    blocks.append(cur)
                cur = {"x0": best_x0, "y0": y, "x1": best_x1, "y1": y, "last_row": y}
        else:
            if cur is not None and (y - cur["last_row"]) <= 12:
                pass
            elif cur is not None:
                blocks.append(cur)
                cur = None
        y += 3
    if cur is not None:
        blocks.append(cur)
    return [b for b in blocks if (b["y1"] - b["y0"]) >= max(28, int(h * 0.018)) and (b["x1"] - b["x0"]) >= min_span]


def find_dark_button_right(blue_b, buf, w, h, bpp):
    """Find dark NEXT button to the right of blue button on same horizontal row."""
    stride = w * bpp
    cy = (blue_b["y0"] + blue_b["y1"]) // 2
    xs = []
    for x in range(blue_b["x1"] + 4, w - 8, 2):
        o = cy * stride + x * bpp
        r, g, b = int(buf[o]), int(buf[o + 1]), int(buf[o + 2])
        l = (r * 299 + g * 587 + b * 114) // 1000
        if 38 <= l <= 75 and (b - r) < 60:
            xs.append(x)
    best_span = best_x0 = best_x1 = 0
    i = 0
    n = len(xs)
    while i < n:
        sx = xs[i]
        last = sx
        j = i + 1
        while j < n and xs[j] - last <= 48:
            last = xs[j]
            j += 1
        if last - sx > best_span:
            best_span = last - sx
            best_x0, best_x1 = sx, last
        i = j
    if best_span >= int(w * 0.15):
        return {"x0": best_x0, "x1": best_x1, "cx": (best_x0 + best_x1) // 2, "cy": cy}
    mx = blue_b["x0"]
    nx0 = blue_b["x1"] + max(12, mx // 2)
    nx1 = w - mx
    return {"x0": nx0, "x1": nx1, "cx": (nx0 + nx1) // 2, "cy": cy}


def zone_diff_fraction(bufA, wA, hA, bppA, bufB, wB, hB, bppB, xf0, yf0, xf1, yf1, thr=STATIC_PIXEL_DIFF_THRESHOLD, max_samples=12000):
    x0a, x1a = int(xf0 * wA), max(int(xf0 * wA) + 1, int(xf1 * wA))
    y0a, y1a = int(yf0 * hA), max(int(yf0 * hA) + 1, int(yf1 * hA))
    span_px = max(1, (x1a - x0a) * (y1a - y0a))
    step = max(1, int(math.sqrt(span_px / float(max_samples))))
    strideA = wA * bppA
    strideB = wB * bppB
    changed = tot = 0
    for yy in range(y0a, y1a, step):
        yb = min(hB - 1, int(yy * hB / float(hA)))
        rowa = yy * strideA
        rowb = yb * strideB
        for xx in range(x0a, x1a, step):
            xb = min(wB - 1, int(xx * wB / float(wA)))
            oa = rowa + xx * bppA
            ob = rowb + xb * bppB
            dr = abs(bufA[oa] - bufB[ob])
            dg = abs(bufA[oa + 1] - bufB[ob + 1])
            db = abs(bufA[oa + 2] - bufB[ob + 2])
            m = dr if dr > dg else dg
            if db > m:
                m = db
            tot += 1
            if m > thr:
                changed += 1
    return changed / float(max(1, tot)), tot


def static_zone_diff(a, b):
    # a, b are (w, h, bpp, body) tuples
    wA, hA, bppA, bufA = a
    wB, hB, bppB, bufB = b
    h_diff, n1 = zone_diff_fraction(bufA, wA, hA, bppA, bufB, wB, hB, bppB, 0.04, 0.03, 0.96, 0.18, STATIC_PIXEL_DIFF_THRESHOLD)
    b_diff, n2 = zone_diff_fraction(bufA, wA, hA, bppA, bufB, wB, hB, bppB, 0.04, 0.91, 0.96, 0.99, STATIC_PIXEL_DIFF_THRESHOLD)
    comb = (h_diff * n1 + b_diff * n2) / float(max(1, n1 + n2))
    return {
        "headerDiffFraction": round(h_diff, 5),
        "bottomBarDiffFraction": round(b_diff, 5),
        "combinedStaticDiffFraction": round(comb, 5),
    }


def row_text_bands(buf, w, h, bpp, yf0=0.22, yf1=0.86):
    nb = 36
    y0 = int(yf0 * h)
    y1 = int(yf1 * h)
    step_y = max(1, (y1 - y0) // nb)
    stride = w * bpp
    vals = []
    for yy in range(y0, max(y0 + 1, y1 - step_y + 1), max(1, step_y // 2)):
        bright = tot = 0
        for y2 in range(yy, yy + step_y, 2):
            base = y2 * stride
            for xx in range(int(0.16 * w), int(0.92 * w), 4):
                o = base + xx * bpp
                l = (int(buf[o]) * 299 + int(buf[o + 1]) * 587 + int(buf[o + 2]) * 114) // 1000
                tot += 1
                if l > 135:
                    bright += 1
        vals.append(bright / float(max(1, tot)))
    in_band = False
    peaks = 0
    for v in vals:
        if v >= 0.03:
            if not in_band:
                in_band = True
                peaks += 1
        elif v < 0.022:
            in_band = False
    return peaks


def box_mean_rgb(buf, w, h, bpp, xf0, yf0, xf1, yf1):
    x0, x1 = max(0, int(xf0 * w)), min(w, max(int(xf0 * w) + 1, int(xf1 * w)))
    y0, y1 = max(0, int(yf0 * h)), min(h, max(int(yf0 * h) + 1, int(yf1 * h)))
    stride = w * bpp
    sr = sg = sb = n = 0
    for yy in range(y0, y1, max(1, (y1 - y0) // 12)):
        for xx in range(x0, x1, max(1, (x1 - x0) // 16)):
            o = yy * stride + xx * bpp
            sr += int(buf[o])
            sg += int(buf[o + 1])
            sb += int(buf[o + 2])
            n += 1
    n = max(1, n)
    return {"r": round(sr / n, 1), "g": round(sg / n, 1), "b": round(sb / n, 1), "bMinusR": round((sb - sr) / n, 1)}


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
    saved = []
    proofs = {"stages": {}}
    state = {"fatalNative": 0, "fatalJava": 0, "anr": 0}

    def foreground_and_pid():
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
            preferred, fallback = [], []
            for el in root.iter("node"):
                txt_n = (el.attrib.get("text") or "").strip().upper()
                rid_n = (el.attrib.get("resource-id") or "").lower()
                clickable_n = (el.attrib.get("clickable") or "") == "true"
                m = re.match(r"^\[(\d+),(\d+)\]\[(\d+),(\d+)\]$", el.attrib.get("bounds") or "")
                if not m:
                    continue
                x1, y1, x2, y2 = (int(v) for v in m.groups())
                if x2 <= x1 or y2 <= y1:
                    continue
                pt = ((x1 + x2) // 2, (y1 + y2) // 2)
                if txt_n in ("OK", "ОК", "GOT IT") or rid_n.endswith(("button1", ":id/ok", "/ok")):
                    preferred.append(pt)
                elif clickable_n and ("ok" in txt_n or "confirm" in txt_n):
                    fallback.append(pt)
            if preferred or fallback:
                return (preferred or fallback)[0]
        except Exception as e:
            print(f"uiautomator parse issue: {e}", flush=True)
        return None

    def dismiss_immersive_dialog(tag):
        run_adb(args.serial, ["shell", "settings", "put", "global", "immersive_mode_confirmations", args.package], timeout=15, check=False)
        time.sleep(1.5)
        _, in_app_now, cur_txt = foreground_and_pid()
        if in_app_now or "ImmersiveModeConfirmation" not in cur_txt:
            print(f"{tag}: ImmersiveModeConfirmation cleared via settings", flush=True)
            return
        pt = ok_button_point_from_uiautomator()
        if pt is not None:
            print(f"{tag}: tapping ImmersiveModeConfirmation OK button at {pt}", flush=True)
            run_adb(args.serial, ["shell", "input", "tap", str(pt[0]), str(pt[1])], timeout=20, check=False)
            time.sleep(1.5)
            _, in_app_now, cur_txt = foreground_and_pid()
            if in_app_now or "ImmersiveModeConfirmation" not in cur_txt:
                return
        run_adb(args.serial, ["shell", "input", "keyevent", "KEYCODE_BACK"], timeout=20, check=False)
        time.sleep(1.5)

    def ensure_foreground(tag):
        pid, in_app, cur_txt = foreground_and_pid()
        if not in_app and "ImmersiveModeConfirmation" in cur_txt:
            dismiss_immersive_dialog(tag)
            pid, in_app, cur_txt = foreground_and_pid()
        if not in_app:
            print(f"{tag}: app not current focus ({cur_txt}), bringing app to front", flush=True)
            run_adb(args.serial, ["shell", "am", "start", "-n", activity], timeout=30, check=False)
            time.sleep(4)
            pid, in_app, cur_txt = foreground_and_pid()
            if not in_app and "ImmersiveModeConfirmation" in cur_txt:
                dismiss_immersive_dialog(tag + " post-am-start")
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
        state["fatalJava"] = max(state["fatalJava"], fatal_java)
        state["anr"] = max(state["anr"], anr)
        state["fatalNative"] = max(state["fatalNative"], native)
        if state["fatalJava"] or state["anr"] or state["fatalNative"]:
            raise RuntimeError(f"{tag}: FATAL JAVA={state['fatalJava']}, ANR={state['anr']}, native Fatal signal={state['fatalNative']}")

    def assert_healthy(tag, full=False):
        pid, in_app, cur_txt = foreground_and_pid()
        if not pid:
            raise RuntimeError(f"package {args.package} process not running at {tag} (focus={cur_txt})")
        scan_crash_logs(tag, tail_only=not full)
        return pid

    def capture_tuple():
        raw = run_adb(args.serial, ["exec-out", "screencap"], timeout=30, binary=True)
        w, h, bpp, body, ctype = parse_screencap_raw(raw)
        return (w, h, bpp, body, ctype)

    def frame4(t):
        return (t[0], t[1], t[2], t[3])

    def save_png(fname, label, stage, t, action_desc):
        w, h, bpp, body, ctype = t
        raw_len = w * h * bpp
        png_bytes = encode_png_from_rows(body[:raw_len], w, h, ctype)
        (out_dir / fname).write_bytes(png_bytes)
        mean, std = luma_stats_sample(body, w, h, bpp)
        rec = {
            "file": fname,
            "label": label,
            "stage": stage,
            "action": action_desc,
            "width": w,
            "height": h,
            "md5": hashlib.md5(png_bytes).hexdigest(),
            "lumaMean": round(mean, 2),
            "lumaStdDev": round(std, 2),
            "bytes": len(png_bytes),
        }
        saved.append(rec)
        print(f"SAVED STAGE PNG {fname} stage={stage} label={label} std={std:.2f} ({len(png_bytes)} B) t={time.time() - t_start:.1f}s", flush=True)
        return rec

    def press_hold(x, y, ms=160):
        # Coordinator rule: hold-press via zero-move swipe 120-200 ms (JUCE ignores zero-duration taps)
        run_adb(args.serial, ["shell", "input", "swipe", str(int(x)), str(int(y)), str(int(x)), str(int(y)), str(int(ms))], timeout=20)

    def bottom_blue_blocks(t):
        w, h, bpp = t[0], t[1], t[2]
        return find_blue_blocks(t[3], w, h, bpp, y_min_frac=0.80)

    def press_and_verify(desc, xy_fn, check_fn):
        # Initial hold-press; if criterion not met within settle, ONE retry after 0.8 s (coordinator rule)
        for attempt in (1, 2):
            ensure_foreground(f"{desc} pre-attempt-{attempt}")
            x, y = xy_fn()
            press_hold(x, y, 160)
            time.sleep(4.0)
            t_after = capture_tuple()
            ok, detail = check_fn(t_after)
            print(f"{desc} attempt {attempt} at ({int(x)},{int(y)}) ok={ok} detail={detail}", flush=True)
            if ok:
                return t_after, detail
            if attempt == 1:
                time.sleep(0.8)
        raise RuntimeError(f"{desc} failed after initial hold-press and retry after 0.8s (last detail={detail})")

    # ---- Install & permissions ----
    install_out = run_adb(args.serial, ["install", "-r", args.apk], timeout=300)
    if "Success" not in install_out:
        raise RuntimeError(f"adb install did not report Success: {install_out}")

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

    run_adb(args.serial, ["shell", "settings", "put", "global", "immersive_mode_confirmations", args.package], timeout=15, check=False)
    run_adb(args.serial, ["shell", "am", "force-stop", args.package], timeout=20, check=False)
    run_adb(args.serial, ["shell", "logcat", "-c"], timeout=20, check=False)
    run_adb(args.serial, ["shell", "am", "start", "-n", activity], timeout=30)

    # ---- 1. Reach onboarding (blue bottom primary button) and save Stage A ----
    onb_t = None
    deadline = time.time() + 75
    while time.time() < deadline:
        time.sleep(4)
        ensure_foreground("wait-onboarding")
        cand = capture_tuple()
        assert_healthy("while waiting onboarding")
        w, h = cand[0], cand[1]
        _, sd = luma_stats_sample(cand[3], w, h, cand[2])
        blks = bottom_blue_blocks(cand)
        print(f"wait-onboarding t={time.time() - t_start:.1f}s lumaStd={sd:.2f} bottomBlueBlocks={len(blks)}", flush=True)
        if blks and sd > 5.0:
            time.sleep(3)
            onb_t = capture_tuple()
            assert_healthy("onboarding ready")
            break
    if onb_t is None:
        raise RuntimeError("did not reach onboarding blue-button screen within 75s")

    step0_blue = bottom_blue_blocks(onb_t)
    if not step0_blue:
        raise RuntimeError("expected bottom blue button on onboarding screen")
    b0 = max(step0_blue, key=lambda b: (b["x1"] - b["x0"]) * (b["y1"] - b["y0"]))
    w0, h0 = onb_t[0], onb_t[1]
    b0_cx_frac = (b0["x0"] + b0["x1"]) / (2.0 * w0)
    b0_w_frac = (b0["x1"] - b0["x0"]) / float(w0)
    proofs["stages"]["onboarding"] = {"blueButtonRect": [b0["x0"], b0["y0"], b0["x1"], b0["y1"]],
                                      "blueCxFrac": round(b0_cx_frac, 3), "blueWFrac": round(b0_w_frac, 3)}
    if b0_cx_frac > 0.42:
        raise RuntimeError(f"expected onboarding Step 1 with left SHOW ME button; got blue cx_frac={b0_cx_frac:.3f} (not Step 1)")
    save_png("01-onboarding.png", "onboarding-welcome-step1", "onboarding", onb_t, "onboarding Step 1 reached after splash (SHOW ME left blue, NEXT right)")

    # ---- 2. NEXT -> Step 2 (continue) ----
    next_pt = find_dark_button_right(b0, onb_t[3], onb_t[0], onb_t[1], onb_t[2])
    proofs["stages"]["onboardingNextButton"] = {"cx": next_pt["cx"], "cy": next_pt["cy"]}

    def on_step1_check(t_after):
        d = static_zone_diff(frame4(onb_t), frame4(t_after))
        blks = bottom_blue_blocks(t_after)
        # Step 2 Continue is wide blue button on right (or any bottom blue block after real transition)
        w = t_after[0]
        wide = [b for b in blks if (b["x1"] - b["x0"]) / float(w) >= 0.45]
        ok = d["combinedStaticDiffFraction"] >= TRANSITION_STATIC_DIFF_MIN and len(wide) >= 1
        d["bottomBlueBlocks"] = len(blks)
        return ok, d

    step1_t, step1_detail = press_and_verify(
        "NEXT to Step 2",
        lambda: (next_pt["cx"], next_pt["cy"]),
        on_step1_check,
    )
    proofs["stages"]["onboardingToStep2"] = step1_detail

    # ---- 3. Continue without account -> Home exercise list ----
    s1_blks = bottom_blue_blocks(step1_t)
    cont_b = max(s1_blks, key=lambda b: (b["x1"] - b["x0"]) * (b["y1"] - b["y0"]))

    def home_list_check(t_after):
        d = static_zone_diff(frame4(step1_t), frame4(t_after))
        bb = bottom_blue_blocks(t_after)
        w, h, bpp, body = t_after[0], t_after[1], t_after[2], t_after[3]
        bands = row_text_bands(body, w, h, bpp)
        _, sd = luma_stats_sample(body, w, h, bpp)
        d.update({"bottomBlueBlocks": len(bb), "rowTextBands": bands, "lumaStdDev": round(sd, 2)})
        ok = (d["combinedStaticDiffFraction"] >= TRANSITION_STATIC_DIFF_MIN
              and len(bb) == 0 and bands >= HOME_TEXT_BANDS_MIN and sd > 5.0)
        return ok, d

    home_t, home_detail = press_and_verify(
        "Continue to Home exercise list",
        lambda: ((cont_b["x0"] + cont_b["x1"]) // 2, (cont_b["y0"] + cont_b["y1"]) // 2),
        home_list_check,
    )
    assert_healthy("at Home exercise list", full=True)
    save_png("02-exercise-list.png", "exercise-list-trainings", "exercise-list", home_t, "Home (Trainings) exercise rows list after Continue without account")
    proofs["stages"]["exerciseList"] = home_detail
    proofs["stages"]["exerciseList"]["criteria"] = f"combinedStaticDiff>={TRANSITION_STATIC_DIFF_MIN}, bottomBlue==0, rowTextBands>={HOME_TEXT_BANDS_MIN}"

    # ---- 4. First exercise row -> StartSheet ----
    density_txt = run_adb(args.serial, ["shell", "wm", "density"], timeout=15, check=False)
    m_den = re.search(r"density:\s*(\d+)", density_txt)
    dpi = int(m_den.group(1)) if m_den else 420
    scale = max(1.0, dpi / 160.0)
    w_h, h_h = home_t[0], home_t[1]
    H_log = h_h / scale
    W_log = w_h / scale
    t_inset_log = 24.0
    # row0 centre = homeScreenTop(t+186) + headerHeight(30) + rowHeight(70)/2 = t + 251
    row0_cy_frac = (t_inset_log + 251.0) / H_log
    row_x_frac = 0.55   # away from left starHitBox (x_frac < 0.15)
    proofs["stages"]["firstRowTapPlan"] = {"scale": round(scale, 3), "W_log": round(W_log, 1), "H_log": round(H_log, 1),
                                          "rowXCxFrac": row_x_frac, "row0CyFrac": round(row0_cy_frac, 4)}

    def start_sheet_check(t_after):
        d = static_zone_diff(frame4(home_t), frame4(t_after))
        blks = bottom_blue_blocks(t_after)
        d["bottomBlueBlocks"] = len(blks)
        ok = d["combinedStaticDiffFraction"] >= TRANSITION_STATIC_DIFF_MIN and len(blks) >= 1
        return ok, d

    sheet_t, sheet_detail = press_and_verify(
        "First exercise row to StartSheet",
        lambda: (int(row_x_frac * w_h), int(row0_cy_frac * h_h)),
        start_sheet_check,
    )
    assert_healthy("at StartSheet")
    save_png("03-start-sheet.png", "start-sheet-mode-select", "start-sheet", sheet_t, "StartSheet mode picker with blue Start button after tapping first exercise row")
    proofs["stages"]["startSheet"] = sheet_detail

    # ---- 5. Start -> Training game question screen ----
    sh_blks = bottom_blue_blocks(sheet_t)
    start_btn = max(sh_blks, key=lambda b: (b["x1"] - b["x0"]) * (b["y1"] - b["y0"]))

    def game_question_check(t_after):
        d = static_zone_diff(frame4(sheet_t), frame4(t_after))
        bb = bottom_blue_blocks(t_after)
        w, h, bpp, body = t_after[0], t_after[1], t_after[2], t_after[3]
        _, sd = luma_stats_sample(body, w, h, bpp)
        d.update({"bottomBlueBlocks": len(bb), "lumaStdDev": round(sd, 2)})
        # Game screen proved by real static transition away from StartSheet, non-black UI and live process
        ok = d["combinedStaticDiffFraction"] >= TRANSITION_STATIC_DIFF_MIN and sd > 5.0
        return ok, d

    game_t, game_detail = press_and_verify(
        "Start to Training question screen",
        lambda: ((start_btn["x0"] + start_btn["x1"]) // 2, (start_btn["y0"] + start_btn["y1"]) // 2),
        game_question_check,
    )
    # Let first round sound/question settle and verify process + crash logcat strictly
    time.sleep(5.0)
    pid_game = assert_healthy("in game question", full=True)
    game_t = capture_tuple()
    game_confirm = static_zone_diff(frame4(sheet_t), frame4(game_t))
    if game_confirm["combinedStaticDiffFraction"] < TRANSITION_STATIC_DIFF_MIN:
        raise RuntimeError(f"game question screen did not stay distinct from start sheet after settle: {game_confirm}")
    save_png("04-game-question.png", "game-question-screen", "game-question", game_t, "Training exercise question screen after Start (round live)")
    game_detail["afterSettleStaticDiff"] = game_confirm
    game_detail["pidAlive"] = pid_game
    proofs["stages"]["gameQuestion"] = game_detail

    # ---- 6. In-game A/B listen toggle -> action frame ----
    # Exact layout chain from layoutTraining phone + layoutThumbRows:
    # contentBottom = H_log - b_inset - compactHeight(56); area reduced(12) bottom -12;
    # controlBar height = 46+44+(50+8)+24 = 172; rows reduced(0,8); pairHeight = 46.
    b_inset_log = 20.0
    content_bottom_log = H_log - b_inset_log - 56.0
    area_bottom_log = content_bottom_log - 12.0
    control_bar_top_log = area_bottom_log - 172.0
    rows_top_log = control_bar_top_log + 8.0
    pair_y0_frac = rows_top_log / H_log
    pair_y1_frac = (rows_top_log + 46.0) / H_log
    pair_cy_frac = (rows_top_log + 23.0) / H_log
    third_log = (W_log - 24.0 - 4.0) / 3.0
    before_x0_log = 12.0
    after_x0_log = 12.0 + third_log + 2.0
    before_cx_frac = (before_x0_log + third_log / 2.0) / W_log
    after_cx_frac = (after_x0_log + third_log / 2.0) / W_log

    # Choose currently UNLIT side (smaller bMinusR blue accent) so pressing it flips colour
    b_stats = box_mean_rgb(game_t[3], w_h, h_h, game_t[2], before_x0_log / W_log + 0.01, pair_y0_frac + 0.005,
                           (before_x0_log + third_log) / W_log - 0.01, pair_y1_frac - 0.005)
    a_stats = box_mean_rgb(game_t[3], w_h, h_h, game_t[2], after_x0_log / W_log + 0.01, pair_y0_frac + 0.005,
                           (after_x0_log + third_log) / W_log - 0.01, pair_y1_frac - 0.005)
    press_after_side = a_stats["bMinusR"] < b_stats["bMinusR"]
    target_x_frac = after_cx_frac if press_after_side else before_cx_frac
    target_name = "afterButton" if press_after_side else "beforeButton"

    proofs["stages"]["inGameActionPlan"] = {
        "pairYFracRange": [round(pair_y0_frac, 4), round(pair_y1_frac, 4)],
        "beforeMeanRgb": b_stats, "afterMeanRgb": a_stats,
        "pressedButton": target_name, "pressedXFrac": round(target_x_frac, 4),
    }

    pair_zone_x0 = before_x0_log / W_log - 0.01
    pair_zone_x1 = (after_x0_log + third_log) / W_log + 0.01

    def ab_action_check(t_after):
        # Diff only inside A/B solid button rectangles band (no background waves inside solid button fill)
        bw, bh, bbpp, bbody = w_h, h_h, game_t[2], game_t[3]
        aw, ah, abpp, abody = t_after[0], t_after[1], t_after[2], t_after[3]
        frac, ns = zone_diff_fraction(bbody, bw, bh, bbpp, abody, aw, ah, abpp,
                                      max(0.0, pair_zone_x0), pair_y0_frac, min(1.0, pair_zone_x1), pair_y1_frac,
                                      thr=PAIR_PIXEL_DIFF_THRESHOLD, max_samples=10000)
        _, sd2 = luma_stats_sample(abody, aw, ah, abpp)
        return (frac >= PAIR_ZONE_DIFF_MIN and sd2 > 5.0), {"pairButtonsZoneDiffFraction": round(frac, 5), "samples": ns, "lumaStdDev": round(sd2, 2)}

    game_after_t, action_detail = press_and_verify(
        f"In-game {target_name} A/B action",
        lambda: (target_x_frac * w_h, pair_cy_frac * h_h),
        ab_action_check,
    )
    pid_after = assert_healthy("after in-game A/B action", full=True)
    action_detail["pidAlive"] = pid_after
    save_png("05-game-after-ab.png", "game-after-ab-action", "game-after-action", game_after_t, f"Training screen after tapping {target_name} (A/B listen side toggled)")
    proofs["stages"]["gameAfterAction"] = action_detail

    # Final verification: distinct md5s and counts
    distinct_md5 = len(set(r["md5"] for r in saved))
    if len(saved) < 4 or distinct_md5 != len(saved):
        raise RuntimeError(f"saved frames count={len(saved)} distinctMd5={distinct_md5} invalid")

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
        "pidAfterLaunch": pid_after,
        "screenWidth": w_h,
        "screenHeight": h_h,
        "emulatorModel": model,
        "androidRelease": rel,
        "emulatorAbiList": abis_prop,
        "apkAbiChecked": args.abi,
        "fatalExceptionBlocks": state["fatalJava"],
        "anrBlocks": state["anr"],
        "nativeFatalSignalBlocks": state["fatalNative"],
        "screenshotCount": len(saved),
        "distinctMd5Count": distinct_md5,
        "screenshots": saved,
        "proofCriteria": {
            "fullMd5NotUsedForTransitions": True,
            "staticZones": STATIC_ZONES_DESC,
            "transitionStaticDiffMin": TRANSITION_STATIC_DIFF_MIN,
            "staticPixelDiffThreshold": STATIC_PIXEL_DIFF_THRESHOLD,
            "homeTextBandsMin": HOME_TEXT_BANDS_MIN,
            "pairButtonsZoneDiffMin": PAIR_ZONE_DIFF_MIN,
            "pairPixelDiffThreshold": PAIR_PIXEL_DIFF_THRESHOLD,
        },
        "stageProofs": proofs["stages"],
        "packageFacts": facts,
    }
    (out_dir / "android-emu-report.json").write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(f"ANDROID EMULATOR ROUTE SMOKE OK in {time.time() - t_start:.1f}s: stages={len(saved)}", flush=True)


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
