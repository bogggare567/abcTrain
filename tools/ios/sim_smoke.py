#!/usr/bin/env python3
"""Build product smoke run on iPhone and iPad iOS Simulators (stdlib only).

Creates two fresh simulators on an available iOS runtime, boots, installs
the .app built for iphonesimulator, launches it, checks it is still running
and wrote no crash report, takes two screenshots per device and asserts
portrait size, non-black/non-uniform pixels (luma stddev > 5.0 and many
distinct colours). Always deletes the simulators it created. Writes a
JSON report with results for BOTH devices even if one fails, and exits
non-zero unless both succeeded.
"""
import json
import math
import os
import plistlib
import re
import struct
import subprocess
import sys
import time
import zlib
from pathlib import Path


def png_decode(data):
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("not a PNG")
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
                raise ValueError("bad PNG compression method")
        elif ctype == b"IDAT":
            idat.extend(chunk)
        elif ctype == b"IEND":
            break

    if bit_depth != 8 or interlace != 0:
        raise ValueError(f"unsupported PNG depth/interlace {bit_depth}/{interlace}")
    channels = {0: 1, 2: 3, 4: 2, 6: 4}.get(color_type)
    if channels is None:
        raise ValueError(f"unsupported PNG color type {color_type}")

    raw = zlib.decompress(bytes(idat))
    stride = width * channels
    if len(raw) < (stride + 1) * height:
        raise ValueError("PNG raw data shorter than expected")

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
        elif ft != 0:
            raise ValueError(f"bad PNG filter {ft}")
        out[y * stride:(y + 1) * stride] = row
        prev = row
    return width, height, channels, out


def pixel_stats(px, channels):
    total_px = len(px) // channels
    step = max(1, total_px // 150000)
    vals = []
    colors = set()
    for idx in range(0, total_px, step):
        o = idx * channels
        if channels >= 3:
            r, g, b = int(px[o]), int(px[o + 1]), int(px[o + 2])
            l = (r * 299 + g * 587 + b * 114) // 1000
            colors.add((r, g, b))
        else:
            l = int(px[o])
            colors.add((l, l, l))
        vals.append(l)
    n = max(1, len(vals))
    mean = sum(vals) / float(n)
    var = sum((v - mean) ** 2 for v in vals) / float(n)
    return mean, math.sqrt(var), len(colors)


def run(cmd, timeout=60, check=True):
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
    if check and r.returncode != 0:
        raise RuntimeError(f"command failed rc={r.returncode}: {' '.join(cmd)}\nstdout: {r.stdout[-800:]}\nstderr: {r.stderr[-1200:]}")
    return r


def simctl_json(*args):
    r = run(["xcrun", "simctl", *args, "-j"], timeout=60)
    return json.loads(r.stdout)


def choose_runtime_and_devices():
    rts = simctl_json("list", "runtimes").get("runtimes", [])
    ios_rts = []
    for rt in rts:
        if rt.get("platform") != "iOS":
            continue
        if rt.get("isAvailable") is False or rt.get("availability") in ("unavailable", "(unavailable)"):
            continue
        ver = rt.get("version", "0")
        try:
            vt = tuple(int(x) for x in ver.split("."))
        except ValueError:
            vt = (0,)
        ios_rts.append((vt, rt))
    if not ios_rts:
        raise RuntimeError("no available iOS runtime in xcrun simctl list runtimes")
    ios_rts.sort(key=lambda x: x[0], reverse=True)
    runtime = ios_rts[0][1]

    dts = simctl_json("list", "devicetypes").get("devicetypes", [])

    def pick(names_pref, prefix):
        for want in names_pref:
            for d in dts:
                if d.get("name") == want:
                    return d
        for d in dts:
            if d.get("name", "").startswith(prefix):
                return d
        raise RuntimeError(f"no device type matching {prefix} in simctl devicetypes")

    iphone = pick(["iPhone 16 Pro", "iPhone 16", "iPhone 17", "iPhone 15"], "iPhone")
    ipad = pick(["iPad Pro (11-inch) (M4)", "iPad Air 11-inch (M2)", "iPad (A16)", "iPad (10th generation)"], "iPad")
    return runtime, iphone, ipad


def run_one_device(kind, runtime, device_type, app_path, bundle_id, out_dir, start_wall):
    udid = ""
    shots = []
    rec = {
        "kind": kind,
        "deviceTypeName": device_type["name"],
        "deviceTypeId": device_type["identifier"],
        "runtimeName": runtime["name"],
        "runtimeVersion": runtime.get("version", ""),
        "runtimeIdentifier": runtime["identifier"],
        "bundleId": bundle_id,
        "ok": False,
    }
    try:
        udid = run(["xcrun", "simctl", "create", f"abc-sim-{kind}", device_type["identifier"], runtime["identifier"]], timeout=60).stdout.strip()
        if not re.match(r"^[0-9A-Fa-f-]{36}$", udid):
            raise RuntimeError(f"simctl create returned unexpected UDID: {udid!r}")
        rec["udid"] = udid

        b = subprocess.run(["xcrun", "simctl", "boot", udid], capture_output=True, text=True, timeout=60)
        rec["bootRc"] = b.returncode

        # Poll real device state + guest launchd liveness instead of relying only on
        # blocking 'simctl bootstatus -b' whose XPC notification can hang on CI hosts.
        deadline = time.time() + 300
        booted_ok = False
        last_state = ""
        while time.time() < deadline:
            try:
                r = subprocess.run(["xcrun", "simctl", "list", "devices", "-j"],
                                   capture_output=True, text=True, timeout=25)
                doc = json.loads(r.stdout or "{}")
                state_found = ""
                for devs in (doc.get("devices") or {}).values():
                    for d in devs:
                        if d.get("udid") == udid:
                            state_found = d.get("state", "")
                if state_found:
                    last_state = state_found
                if last_state == "Booted":
                    pr = subprocess.run(["xcrun", "simctl", "spawn", udid, "launchctl", "list"],
                                        capture_output=True, text=True, timeout=25)
                    if pr.returncode == 0:
                        booted_ok = True
                        break
            except subprocess.TimeoutExpired:
                pass
            time.sleep(5)

        rec["bootStateObserved"] = last_state
        rec["booted"] = booted_ok
        if not booted_ok:
            raise RuntimeError(f"simulator did not reach Booted + responsive launchd in 300s (boot rc={b.returncode}, last state={last_state})")

        cs = subprocess.run(["codesign", "--force", "--sign", "-", "--timestamp=none", "--deep", str(app_path)],
                            capture_output=True, text=True, timeout=60)
        rec["codesignAdhocRc"] = cs.returncode
        installed_ok = False
        install_err = ""
        for inst_try in range(2):
            try:
                ir = subprocess.run(["xcrun", "simctl", "install", udid, str(app_path)],
                                    capture_output=True, text=True, timeout=180)
                if ir.returncode == 0:
                    installed_ok = True
                    break
                install_err = (ir.stderr or ir.stdout or "")[-400:]
            except subprocess.TimeoutExpired:
                install_err = f"install attempt {inst_try + 1} timed out after 180s"
            time.sleep(10)
        if not installed_ok:
            raise RuntimeError("simctl install failed twice: " + install_err)
        rec["installed"] = True
        time.sleep(5)

        pid = 0
        launch_attempts = []
        launched_ok = False
        for attempt in range(3):
            try:
                lr = subprocess.run(["xcrun", "simctl", "launch", udid, bundle_id],
                                    capture_output=True, text=True, timeout=150)
                lout = (lr.stdout or "").strip()
                launch_attempts.append(f"attempt{attempt + 1} rc={lr.returncode} out={lout[:120]} err={(lr.stderr or '').strip()[:160]}")
                if lr.returncode == 0:
                    m = re.search(r":\s*(\d+)\s*$", lout)
                    if m:
                        pid = int(m.group(1))
                    launched_ok = True
                    break
            except subprocess.TimeoutExpired:
                launch_attempts.append(f"attempt{attempt + 1} client timeout after 150s")

            # Client timeout or non-zero rc: check whether the app is already alive in launchd anyway
            try:
                lc0 = subprocess.run(["xcrun", "simctl", "spawn", udid, "launchctl", "list"],
                                     capture_output=True, text=True, timeout=45)
                if bundle_id in (lc0.stdout or ""):
                    m0 = re.search(r"(\d+)\s+\d+\s+\S*" + re.escape(bundle_id), lc0.stdout or "")
                    if m0:
                        pid = int(m0.group(1))
                    launch_attempts.append(f"attempt{attempt + 1} found already running via launchctl")
                    launched_ok = True
                    break
            except subprocess.TimeoutExpired:
                launch_attempts.append(f"attempt{attempt + 1} launchctl probe timed out")

            try:
                subprocess.run(["xcrun", "simctl", "terminate", udid, bundle_id], capture_output=True, text=True, timeout=30)
            except subprocess.TimeoutExpired:
                pass
            time.sleep(8)

        rec["launchAttempts"] = launch_attempts
        rec["launchOutput"] = " | ".join(launch_attempts[-2:])
        rec["pid"] = pid
        if not launched_ok:
            raise RuntimeError("simctl launch failed after 3 attempts: " + " || ".join(launch_attempts))

        time.sleep(15)

        lc = ""
        for lc_try in range(3):
            try:
                lc = run(["xcrun", "simctl", "spawn", udid, "launchctl", "list"], timeout=35).stdout
                if lc.strip():
                    break
            except Exception as e:
                print(f"{kind} launchctl list retry {lc_try}: {e}", flush=True)
                time.sleep(3)
        alive = (bundle_id in lc) or (pid > 0 and re.search(rf"\b{pid}\b", lc) is not None)
        if not alive:
            # Fallback liveness probe via ps inside simulator if launchctl XPC stalled
            try:
                ps_out = run(["xcrun", "simctl", "spawn", udid, "ps", "-ax"], timeout=30).stdout
                if pid > 0 and re.search(rf"(^|\s){pid}(\s|$)", ps_out, re.M):
                    alive = True
                    lc = (lc[:200] + " | verified via ps -ax").strip()
            except Exception as e:
                print(f"{kind} ps -ax fallback probe issue: {e}", flush=True)
        rec["aliveAfter15s"] = alive
        if not alive:
            raise RuntimeError(f"app process not alive after launch; launchctl sample: {lc[:600]}")

        def frame_ok(sinfo):
            if sinfo["height"] <= sinfo["width"] or sinfo["height"] <= 0:
                return False
            if sinfo["lumaStdDev"] <= 5.0:
                return False
            return (sinfo["distinctSampledColors"] >= 500
                    or (sinfo["bytes"] > 60000 and sinfo["distinctSampledColors"] >= 150))

        labels = ["start", "after-pause"]
        for idx in range(2):
            if idx == 1:
                time.sleep(6)
            shot_path = out_dir / f"{kind}-{idx + 1}-{labels[idx]}.png"
            best = None
            best_score = -1.0
            last_sinfo = None
            tries_used = 0
            max_tries = 4 if idx == 0 else 2
            for shot_try in range(max_tries):
                tries_used = shot_try + 1
                tmp_path = out_dir / f".tmp-{kind}-{idx}.png"
                run(["xcrun", "simctl", "io", udid, "screenshot", "--type=png", str(tmp_path)], timeout=90)
                raw = tmp_path.read_bytes()
                w, h, ch, px = png_decode(raw)
                mean, std, ncolors = pixel_stats(px, ch)
                sinfo = {
                    "file": shot_path.name,
                    "label": labels[idx],
                    "width": w,
                    "height": h,
                    "bytes": len(raw),
                    "lumaMean": round(mean, 2),
                    "lumaStdDev": round(std, 2),
                    "distinctSampledColors": ncolors,
                }
                last_sinfo = sinfo
                score = ncolors + std * 20.0
                if score > best_score:
                    best_score = score
                    best = (sinfo, raw)
                rich = (std > 9.0 and ncolors >= 500 and w < h)
                print(f"{kind} {labels[idx]} try {shot_try + 1}: std={std:.2f} colors={ncolors} bytes={len(raw)} rich={rich}", flush=True)
                if rich:
                    break
                if shot_try + 1 < max_tries:
                    time.sleep(7)
            best_sinfo, best_raw = best
            shot_path.write_bytes(best_raw)
            try:
                (out_dir / f".tmp-{kind}-{idx}.png").unlink()
            except OSError:
                pass
            best_sinfo["shotAttempts"] = tries_used
            shots.append(best_sinfo)
            if not frame_ok(best_sinfo):
                raise RuntimeError(f"{kind} screenshot looks black/empty or non-portrait after {max_tries} tries: std={best_sinfo['lumaStdDev']}, colors={best_sinfo['distinctSampledColors']}, bytes={best_sinfo['bytes']}")
        rec["screenshots"] = shots

        # Crash report check in host DiagnosticReports for this executable name
        dr = Path.home() / "Library/Logs/DiagnosticReports"
        crashes = []
        if dr.is_dir():
            exe = app_path.stem
            for p in dr.glob("*.ips"):
                try:
                    if p.stat().st_mtime >= start_wall - 5 and (exe in p.name or bundle_id in p.name):
                        crashes.append(p.name)
                except OSError:
                    pass
        rec["newCrashReports"] = crashes
        if crashes:
            raise RuntimeError(f"crash reports found for app: {crashes}")

        rec["ok"] = True
        return rec
    finally:
        if udid:
            for cmd in (["xcrun", "simctl", "shutdown", udid], ["xcrun", "simctl", "delete", udid]):
                try:
                    subprocess.run(cmd, capture_output=True, text=True, timeout=60)
                except Exception:
                    pass


def main():
    import argparse
    ap = argparse.ArgumentParser()
    ap.add_argument("--app", required=True)
    ap.add_argument("--out-dir", required=True)
    ap.add_argument("--source-sha", default="")
    args = ap.parse_args()

    app_path = Path(args.app).resolve()
    out_dir = Path(args.out_dir).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    start_wall = time.time()

    plist_path = app_path / "Info.plist"
    with open(plist_path, "rb") as f:
        info = plistlib.load(f)
    bundle_id = info.get("CFBundleIdentifier", "")
    if not bundle_id or "$" in bundle_id:
        meta0 = {"appPath": str(app_path), "bundleId": bundle_id, "ok": False, "devices": [],
                 "fatalError": f"unresolved or empty CFBundleIdentifier: {bundle_id!r}"}
        (out_dir / "ios-sim-report.json").write_text(json.dumps(meta0, indent=2), encoding="utf-8")
        return 1
    exe_name = info.get("CFBundleExecutable", app_path.stem)
    min_os = info.get("MinimumOSVersion", "")
    platforms = info.get("CFBundleSupportedPlatforms", [])

    file_r = subprocess.run(["file", str(app_path / exe_name)], capture_output=True, text=True, timeout=30)
    file_info = file_r.stdout.strip()

    meta = {
        "appPath": str(app_path),
        "bundleId": bundle_id,
        "minimumOSVersion": min_os,
        "supportedPlatforms": platforms,
        "fileOutput": file_info,
        "sourceSha": args.source_sha,
    }
    print("App metadata:", json.dumps(meta), flush=True)

    if platforms and "iPhoneSimulator" not in platforms:
        meta["fatalError"] = f"CFBundleSupportedPlatforms is not simulator-only: {platforms}"
        (out_dir / "ios-sim-report.json").write_text(json.dumps({**meta, "devices": [], "ok": False}, indent=2), encoding="utf-8")
        return 1

    if "arm64" not in file_info or "Mach-O" not in file_info:
        meta["fatalError"] = "built binary is not arm64 Mach-O for simulator"
        (out_dir / "ios-sim-report.json").write_text(json.dumps({**meta, "devices": [], "ok": False}, indent=2), encoding="utf-8")
        return 1

    devices = []
    try:
        runtime, iphone, ipad = choose_runtime_and_devices()
        meta["chosenRuntime"] = {"name": runtime["name"], "version": runtime.get("version"), "identifier": runtime["identifier"]}
        meta["chosenDevices"] = [iphone["name"], ipad["name"]]
        print("Chosen runtime/devices:", json.dumps(meta["chosenRuntime"]), iphone["name"], ipad["name"], flush=True)
    except Exception as e:
        meta["fatalError"] = f"runtime/device selection failed: {e}"
        (out_dir / "ios-sim-report.json").write_text(json.dumps({**meta, "devices": [], "ok": False}, indent=2), encoding="utf-8")
        return 1

    for kind, dt in (("iphone", iphone), ("ipad", ipad)):
        try:
            rec = run_one_device(kind, runtime, dt, app_path, bundle_id, out_dir, start_wall)
            print(f"{kind} simulator SUCCEEDED", flush=True)
        except Exception as e:
            crash_bits = []
            dr = Path.home() / "Library/Logs/DiagnosticReports"
            exe_stem = app_path.stem
            if dr.is_dir():
                for p in sorted(dr.glob("*.ips"), key=lambda x: x.stat().st_mtime if x.exists() else 0, reverse=True)[:30]:
                    try:
                        if p.stat().st_mtime >= start_wall - 10 and (exe_stem in p.name or bundle_id in p.name):
                            txt = p.read_text(encoding="utf-8", errors="replace")[:4000]
                            (out_dir / f"{kind}-crash-{len(crash_bits)+1}.ips.txt").write_text(txt, encoding="utf-8")
                            crash_bits.append(p.name + ": " + txt[:1800])
                            if len(crash_bits) >= 2:
                                break
                    except Exception:
                        pass
            # Also grab recent simulator log lines for our process on failure (bounded 20 s)
            log_tail = ""
            err_full = str(e) + (" || crash=" + " ; ".join(crash_bits) if crash_bits else "")
            rec = {"kind": kind, "ok": False, "error": err_full[:3800], "deviceTypeName": dt["name"], "bundleId": bundle_id}
            print(f"{kind} simulator FAILED: {err_full[:1200]}", file=sys.stderr, flush=True)
        devices.append(rec)

    all_ok = all(d.get("ok") for d in devices) and len(devices) == 2
    report = {**meta, "devices": devices, "ok": all_ok}
    (out_dir / "ios-sim-report.json").write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print("iOS SIM SUMMARY ok=", all_ok, flush=True)
    return 0 if all_ok else 1


if __name__ == "__main__":
    sys.exit(main())
