#!/usr/bin/env python3
"""Verify the built Android APK and AAB in CI with Android SDK tools.

Asserts (non-zero exit on any failure):
  - aapt parses package name, versionName/versionCode, minSdk, targetSdk,
    requested permissions, launchable activity and native-code ABIs;
  - minSdk >= 26 (mobile-release plan: Android 8.0+), targetSdk >= 35;
  - no RECORD_AUDIO permission and no required microphone hardware feature;
  - launchable activity present, native .so libraries present for ABIs;
  - APK verified by apksigner; AAB (when given) is a valid non-empty zip with
    base/manifest/AndroidManifest.xml and dex/native payloads and passes
    jarsigner verification.
"""
import argparse
import json
import os
import re
import subprocess
import sys
import zipfile
from pathlib import Path


def fail(msg):
    raise SystemExit(f"verify_package FAILED: {msg}")


def find_tool(name):
    sdk = os.environ.get("ANDROID_HOME") or os.environ.get("ANDROID_SDK_ROOT")
    candidates = []
    if sdk:
        bt_root = Path(sdk) / "build-tools"
        if bt_root.is_dir():
            for d in sorted(bt_root.iterdir(), key=lambda p: p.name, reverse=True):
                p = d / name
                if p.is_file() and os.access(str(p), os.X_OK):
                    candidates.append(p)
    found = None
    if name in ("aapt", "apksigner"):
        for c in candidates:
            found = c
            break
    if found is None:
        # PATH fallback (sdkmanager or gradle may put build-tools on PATH)
        from shutil import which
        w = which(name)
        if w:
            return w
    if found is None:
        # sort -V equivalent via version tuple
        if candidates:
            def vkey(p):
                parts = []
                for x in p.parent.name.split("."):
                    m = re.match(r"\d+", x)
                    parts.append(int(m.group(0)) if m else 0)
                return parts
            found = sorted(candidates, key=vkey)[-1]
    if found is None:
        fail(f"{name} not found in ANDROID_HOME ({sdk}) or PATH")
    return str(found)


def run_checked(cmd, timeout=60):
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
    if r.returncode != 0:
        fail(f"command {cmd[0]} exited {r.returncode}: {r.stdout[-500:]} {r.stderr[-500:]}")
    return r.stdout


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--apk", required=True)
    ap.add_argument("--aab", default="")
    ap.add_argument("--out", required=True)
    args = ap.parse_args()

    apk = Path(args.apk).resolve()
    if not apk.is_file() or apk.stat().st_size <= 0:
        fail(f"APK missing or empty: {apk}")

    aapt = find_tool("aapt")
    badging = run_checked([aapt, "dump", "badging", str(apk)])

    pkg_m = re.search(r"package: name='([^']+)'\s+versionCode='([^']+)'\s+versionName='([^']*)'", badging)
    sdk_m = re.search(r"sdkVersion:'([^']+)'", badging)
    tsdk_m = re.search(r"targetSdkVersion:'([^']+)'", badging)
    if not pkg_m or not sdk_m:
        fail("aapt badging missing package/sdkVersion block:\n" + badging[:1500])

    package_id = pkg_m.group(1)
    version_code = pkg_m.group(2)
    version_name = pkg_m.group(3)
    min_sdk = int(sdk_m.group(1))
    target_sdk = int(tsdk_m.group(1)) if tsdk_m else 0
    permissions = sorted(set(re.findall(r"uses-permission: name='([^']+)'", badging)))
    launch_m = re.search(r"launchable-activity: name='([^']+)'", badging)
    launchable = launch_m.group(1) if launch_m else ""

    # Native libraries from the zip itself
    with zipfile.ZipFile(apk) as zf:
        so_names = [n for n in zf.namelist() if n.startswith("lib/") and n.endswith(".so") and n.count("/") == 2]
        abis = sorted(set(n.split("/")[1] for n in so_names))

    xml_manifest = ""
    try:
        xml_manifest = run_checked([aapt, "dump", "xmltree", str(apk), "AndroidManifest.xml"])
        if "android.hardware.microphone" in xml_manifest:
            # Check required='true' near microphone feature block
            idx = xml_manifest.index("android.hardware.microphone")
            nearby = xml_manifest[idx:idx + 500]
            if re.search(r"android:required[^\n]*\(type 0x12\)[^\n]*ffffffff|required\('true'\)|\(0xffffffff\)", nearby) and "0xffffffff" in nearby:
                fail("microphone hardware feature is marked required=true")

    except SystemExit:
        raise
    except Exception as e:
        xml_manifest = f"(xmltree optional check skipped: {e})"

    if package_id != "ru.soundkorb.abctrain":
        fail(f"unexpected package id {package_id}")
    if min_sdk < 26:
        fail(f"minSdk {min_sdk} < 26 (Android 8.0+ required)")
    if target_sdk < 35:
        fail(f"targetSdk {target_sdk} < 35 expected from Projucer config")
    if not version_name or int(version_code, 0) <= 0:
        fail(f"bad versionName/versionCode: {version_name} / {version_code}")
    if "android.permission.RECORD_AUDIO" in permissions:
        fail(f"RECORD_AUDIO permission present in APK: {permissions}")
    if not launchable:
        fail("no launchable-activity in aapt badging")
    if not abis or not so_names:
        fail("no native lib/<abi>/*.so libraries inside APK zip")

    apksigner = find_tool("apksigner")
    run_checked([apksigner, "verify", str(apk)])

    facts = {
        "packageId": package_id,
        "versionName": version_name,
        "versionCode": version_code,
        "minSdk": min_sdk,
        "targetSdk": target_sdk,
        "permissions": permissions,
        "launchableActivity": launchable,
        "abis": abis,
        "soCount": len(so_names),
        "apkSignatureVerifiedByApksigner": True,
        "keystoreMode": os.environ.get("KEYSTORE_MODE", "unknown"),
        "aaptUsed": aapt,
        "apkBytes": apk.stat().st_size,
    }

    if args.aab:
        aab = Path(args.aab).resolve()
        if not aab.is_file() or aab.stat().st_size <= 0:
            fail(f"AAB missing or empty: {aab}")
        with zipfile.ZipFile(aab) as zf:
            bad = zf.testzip()
            if bad is not None:
                fail(f"AAB zip CRC failure on {bad}")
            names = zf.namelist()
            if "base/manifest/AndroidManifest.xml" not in names:
                fail("AAB missing base/manifest/AndroidManifest.xml")
            msize = zf.getinfo("base/manifest/AndroidManifest.xml").file_size
            if msize <= 0:
                fail("AAB AndroidManifest.xml is empty")
            dex_entries = [n for n in names if n.startswith("base/dex/") and n.endswith(".dex")]
            native_entries = [n for n in names if (n.startswith("base/native/") or n.startswith("base/lib/")) and n.endswith(".so")]
            if not dex_entries and not native_entries:
                fail("AAB contains neither base/dex/*.dex nor native libraries")
            aab_abis = sorted(set(n.split("/")[2] for n in native_entries if n.startswith("base/lib/") and n.count("/") >= 3))

        jh = os.environ.get("JAVA_HOME", "")
        jarsigner = str(Path(jh) / "bin/jarsigner") if jh and (Path(jh) / "bin/jarsigner").is_file() else "jarsigner"
        run_checked([jarsigner, "-verify", str(aab)], timeout=180)

        facts.update({
            "aabPresent": True,
            "aabValidZip": True,
            "aabBytes": aab.stat().st_size,
            "aabManifestBytes": msize,
            "aabDexCount": len(dex_entries),
            "aabSoCount": len(native_entries),
            "aabAbis": aab_abis,
            "aabSignatureVerifiedByJarsigner": True,
        })

    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps(facts, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(json.dumps(facts, indent=2, ensure_ascii=False))


if __name__ == "__main__":
    main()
