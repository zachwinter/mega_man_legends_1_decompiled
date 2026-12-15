#!/usr/bin/env python3
"""Device packaging/signing/install workflow for the iOS app (issue #30).

    .venv/bin/python tools/pc/ios_device.py sign [--app APP] [--out DIR|APP] --identity IDENTITY
        (--profile PATH | --profile-uuid UUID) [--team TEAMID] [--bundle-id ID]
        [--method development|ad-hoc|app-store|enterprise] [--ipa FILE] [--dry-run]
    .venv/bin/python tools/pc/ios_device.py check APP
    .venv/bin/python tools/pc/ios_device.py profiles [--dir DIR ...]
    .venv/bin/python tools/pc/ios_device.py install --device UDID|NAME --app APP [--launch] [--dry-run]
    .venv/bin/python tools/pc/ios_device.py devices

Uses the user's own Apple development team, signing identity and provisioning profile; none of them are committed or
copied into the repository (profiles/certs are read from where Xcode/Apple put them, outputs stay under build/ by
default). Build/validate the unsigned iphoneos bundle first with `make ios-device-app`, then sign:

  1. Personal/free Apple ID team (7-day development profile): Xcode -> Settings -> Accounts adds the Apple ID and a
     personal team; create/let Xcode manage a development profile for the app's bundle id (or pass a downloaded
     `.mobileprovision`). Sign with that development profile, then install with `install --device ...`.
  2. Paid team: a development or ad-hoc profile works the same way; a distribution profile (kind app-store) signs the
     bundle and packages a distribution `.ipa` for TestFlight/App Store Connect (upload it with Apple's Transporter app
     or `xcrun altool --upload-app --type ios -f FILE.ipa --apiKey KEY --apiIssuer ISSUER`). A development/ad-hoc IPA can
     still be installed on registered devices (e.g. Apple Configurator or Xcode).

The signer embeds `<app>/embedded.mobileprovision`, writes the app's entitlements next to the signed bundle, signs with
`codesign --force --sign ID --entitlements FILE --generate-entitlement-der [--timestamp|--timestamp=none]`, verifies
the signature/bundle with tools/pc/ios_app.py's validator and optionally packs `Payload/<app>.ipa`.
"""
import argparse
import datetime as dt
import json
import os
import plistlib
import re
import shutil
import subprocess
import sys
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(Path(__file__).resolve().parent))
import ios_app  # noqa: E402

DEFAULT_APP = ROOT / "build/ios-device/Mega Man Legends.app"
DEFAULT_SIGNED_DIR = ROOT / "build/ios-device/signed"
PROFILE_SUFFIXES = (".mobileprovision", ".provisionprofile")
PROFILE_DIRS = (
    Path.home() / "Library/MobileDevice/Provisioning Profiles",
    Path.home() / "Library/Developer/Xcode/UserData/Provisioning Profiles",
)
PROFILE_KINDS = ("development", "ad-hoc", "app-store", "enterprise")
TEAM_ID_RE = re.compile(r"^[A-Z0-9]{10}$")
IDENTITY_MAX = 200


class DeviceError(Exception):
    """A signing/packaging error (exit status 1)."""


def validate_identity(identity):
    text = str(identity).strip()
    if not text or text == "-":
        raise DeviceError("a device signing identity is required (for example 'Apple Development: Name (TEAMID)'); "
                          "ad-hoc signatures cannot be installed on a physical iPhone")
    if len(text) > IDENTITY_MAX or any(ord(ch) < 32 or ord(ch) == 127 for ch in text):
        raise DeviceError(f"invalid codesign identity {identity!r}")
    return text


def validate_team(team):
    text = str(team).strip()
    if not TEAM_ID_RE.fullmatch(text):
        raise DeviceError(f"team id {team!r}: expected 10 uppercase letters/digits (your Apple Developer Team ID)")
    return text


def validate_method(method):
    if method not in PROFILE_KINDS:
        raise DeviceError(f"unknown signing method {method!r} (expected {'|'.join(PROFILE_KINDS)})")
    return method


def _as_utc(value):
    if not isinstance(value, dt.datetime):
        return None
    if value.tzinfo is None:
        return value.replace(tzinfo=dt.timezone.utc)
    return value.astimezone(dt.timezone.utc)


def parse_profile_plist(plist, now=None):
    """Normalize a decoded .mobileprovision plist (no secrets printed); raises DeviceError when unusable."""
    if not isinstance(plist, dict):
        raise DeviceError("provisioning profile is not a dictionary")
    uuid = str(plist.get("UUID", "")).strip()
    name = str(plist.get("Name", "")).strip()
    team_ids = [str(t) for t in (plist.get("TeamIdentifier") or []) if str(t).strip()]
    entitlements = plist.get("Entitlements") or {}
    if not isinstance(entitlements, dict):
        raise DeviceError("provisioning profile has no Entitlements dictionary")
    app_id = str(entitlements.get("application-identifier", "")).strip()
    if not uuid or not name or not team_ids or not app_id:
        raise DeviceError("provisioning profile is missing UUID, Name, TeamIdentifier or application-identifier")
    for team in team_ids:
        validate_team(team)
    get_task_allow = bool(entitlements.get("get-task-allow", plist.get("get-task-allow", False)))
    devices = [str(d) for d in (plist.get("ProvisionedDevices") or [])]
    all_devices = bool(plist.get("ProvisionsAllDevices", False))
    expiration = _as_utc(plist.get("ExpirationDate"))
    if now is None:
        now = dt.datetime.now(dt.timezone.utc)
    elif now.tzinfo is None:
        now = now.replace(tzinfo=dt.timezone.utc)
    if all_devices:
        kind = "enterprise"
    elif devices and get_task_allow:
        kind = "development"
    elif devices:
        kind = "ad-hoc"
    else:
        kind = "app-store"
    days_left = None
    expired = False
    if expiration is not None:
        expired = expiration <= now
        days_left = int((expiration - now).total_seconds() // 86400)
    return {
        "uuid": uuid,
        "name": name,
        "team_ids": team_ids,
        "app_id_pattern": app_id,
        "kind": kind,
        "get_task_allow": get_task_allow,
        "provisioned_devices": devices,
        "provisions_all_devices": all_devices,
        "expiration": expiration.isoformat() if expiration else "",
        "days_left": days_left,
        "expired": expired,
        "entitlements": dict(entitlements),
        "personal_team_hint": kind == "development" and days_left is not None and days_left <= 8,
    }


def decode_profile_bytes(data, source="<profile>"):
    """Decode a plain XML plist or a CMS-signed .mobileprovision with Apple's security tool."""
    if data.lstrip().startswith((b"<?xml", b"<plist", b"bplist")):
        try:
            return plistlib.loads(data)
        except Exception as e:
            raise DeviceError(f"{source}: cannot parse provisioning profile plist: {e}")
    security = shutil.which("security")
    if security is None:
        raise DeviceError(f"{source}: CMS provisioning profile needs macOS's `security cms -D`")
    r = subprocess.run([security, "cms", "-D", "-i", source], capture_output=True, timeout=60)
    if r.returncode != 0:
        raise DeviceError(f"{source}: cannot decode provisioning profile: "
                          f"{(r.stderr or r.stdout).decode(errors='replace').strip()}")
    try:
        return plistlib.loads(r.stdout)
    except Exception as e:
        raise DeviceError(f"{source}: decoded provisioning profile is not a plist: {e}")


def load_profile(path, now=None):
    path = Path(path)
    if not path.is_file():
        raise DeviceError(f"provisioning profile not found: {path}")
    return parse_profile_plist(decode_profile_bytes(path.read_bytes(), str(path)), now)


def find_profile_by_uuid(uuid, dirs=None, now=None, loader=load_profile):
    wanted = str(uuid).strip().lower()
    if not wanted:
        raise DeviceError("empty provisioning profile UUID")
    matches = []
    for directory in (dirs if dirs is not None else PROFILE_DIRS):
        directory = Path(directory)
        if not directory.is_dir():
            continue
        for path in sorted(directory.iterdir()):
            if not path.is_file() or path.suffix not in PROFILE_SUFFIXES:
                continue
            try:
                info = loader(path, now=now)
            except (DeviceError, OSError):
                continue
            if info["uuid"].lower() == wanted:
                matches.append((path, info))
    if not matches:
        raise DeviceError(f"no provisioning profile with UUID {uuid} in "
                          f"{', '.join(str(p) for p in (dirs if dirs is not None else PROFILE_DIRS))}")
    matches.sort(key=lambda item: not item[1]["expired"])
    return matches[0]


def profile_application_id_matches(pattern, bundle_id, team_ids):
    """Whether an application-identifier pattern (TEAMID.* or TEAMID.com.example.app) covers bundle_id."""
    if not pattern or "." not in pattern:
        return False
    team, rest = pattern.split(".", 1)
    if team not in team_ids:
        return False
    if rest == "*":
        return True
    if rest.endswith(".*"):
        return bundle_id.startswith(rest[:-1])
    return bundle_id == rest


def make_entitlements(team_id, bundle_id, profile_entitlements=None):
    """The entitlements plist signed into the app: the profile's entitlements with the concrete app id/team."""
    validate_team(team_id)
    ios_app.validate_bundle_id(bundle_id)
    ent = dict(profile_entitlements or {})
    ent["application-identifier"] = f"{team_id}.{bundle_id}"
    ent["com.apple.developer.team-identifier"] = team_id
    ent["get-task-allow"] = bool(ent.get("get-task-allow", False))
    return ent


def signing_command(bundle, identity, entitlements_path, timestamp=False, tool="codesign"):
    cmd = [tool, "--force", "--sign", validate_identity(identity), "--entitlements", str(entitlements_path),
           "--generate-entitlement-der"]
    cmd += ["--timestamp"] if timestamp else ["--timestamp=none"]
    cmd.append(str(bundle))
    return cmd


def verify_codesign_command(bundle, tool="codesign"):
    return [tool, "--verify", "--deep", "--strict", "--verbose=2", str(bundle)]


def devicectl_install_command(device, app, tool="xcrun"):
    return [tool, "devicectl", "device", "install", "app", "--device", str(device), str(app)]


def devicectl_launch_command(device, bundle_id, env=None, console=False, tool="xcrun"):
    cmd = [tool, "devicectl", "device", "process", "launch", "--device", str(device), "--terminate-existing"]
    if console:
        cmd.append("--console")
    if env:
        cmd += ["--environment", json.dumps(env, sort_keys=True)]
    cmd.append(str(bundle_id))
    return cmd


def identity_available(identity, run=subprocess.run):
    """Check `security find-identity -v -p codesigning` for the requested identity (skipped without security)."""
    security = shutil.which("security")
    if security is None:
        return True
    r = run([security, "find-identity", "-v", "-p", "codesigning"], capture_output=True, text=True)
    if r.returncode != 0:
        raise DeviceError(f"security find-identity failed: {r.stderr.strip() or r.stdout.strip()}")
    text = r.stdout + r.stderr
    if identity in text:
        return True
    hexes = re.findall(r"\b[0-9A-Fa-f]{40}\b", text)
    if any(identity.upper().startswith(h.upper()) or h.upper().startswith(identity.upper()) for h in hexes):
        return True
    available = [line.strip() for line in text.splitlines() if re.search(r"\b[0-9A-Fa-f]{40}\b", line)]
    raise DeviceError("codesign identity not found in the keychain: " + identity
                      + (" (available: " + "; ".join(available) + ")" if available else ""))


def sign_plan(app, info, profile_path, identity, team=None, bundle_id=None, method=None, out=None, ipa=None,
              now=None, allow_expired=False):
    """Validate signing inputs and compute the output bundle/entitlements/IPA paths (no files changed)."""
    app = Path(app)
    base_info = ios_app.verify_bundle(app)
    identity = validate_identity(identity)
    if info.get("expired") and not allow_expired:
        raise DeviceError(f"provisioning profile {info['uuid']} ({info['name']}) expired at {info['expiration']}")
    teams = info["team_ids"]
    team = validate_team(team) if team else teams[0]
    if team not in teams:
        raise DeviceError(f"team {team} is not in provisioning profile {info['uuid']} (profile teams: "
                          f"{', '.join(teams)})")
    bundle_id = ios_app.validate_bundle_id(bundle_id if bundle_id else base_info["CFBundleIdentifier"])
    if not profile_application_id_matches(info["app_id_pattern"], bundle_id, teams):
        raise DeviceError(f"bundle id {bundle_id} is not covered by provisioning profile {info['uuid']} "
                          f"({info['app_id_pattern']}); use --bundle-id matching the profile")
    if method:
        validate_method(method)
        if method != info["kind"]:
            raise DeviceError(f"profile {info['uuid']} is a {info['kind']} profile, not {method}")
    target = Path(out) if out is not None else DEFAULT_SIGNED_DIR
    signed_app = target if target.suffix == ".app" else target / app.name
    app_resolved, signed_resolved = app.resolve(), signed_app.resolve()
    if signed_resolved == app_resolved or signed_resolved.is_relative_to(app_resolved) \
            or app_resolved.is_relative_to(signed_resolved):
        raise DeviceError("signed output must be separate from the unsigned input bundle (use --out DIR|APP)")
    entitlements = signed_app.parent / (app.stem + ".entitlements")
    distribution = info["kind"] in ("app-store", "enterprise")
    ent = make_entitlements(team, bundle_id, info.get("entitlements"))
    if info["kind"] == "development":
        ent["get-task-allow"] = True
    elif distribution or info["kind"] == "ad-hoc":
        ent["get-task-allow"] = False
    timestamp = info["kind"] == "app-store"
    return {
        "app": app,
        "signed_app": signed_app,
        "profile_path": Path(profile_path),
        "profile": info,
        "identity": identity,
        "team": team,
        "bundle_id": bundle_id,
        "method": info["kind"],
        "entitlements": ent,
        "entitlements_path": entitlements,
        "timestamp": timestamp,
        "sign_command": signing_command(signed_app, identity, entitlements, timestamp=timestamp),
        "verify_command": verify_codesign_command(signed_app),
        "ipa": Path(ipa) if ipa else None,
        "distribution": distribution,
    }


def copy_bundle(source, target):
    source, target = Path(source), Path(target)
    if target.is_symlink() or (target.exists() and not target.is_dir()):
        raise DeviceError(f"{target}: exists and is not a plain folder")
    if target.exists():
        shutil.rmtree(target)
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copytree(source, target, symlinks=True)
    return target


def write_entitlements(path, entitlements):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(plistlib.dumps(entitlements, fmt=plistlib.FMT_XML, sort_keys=True) + b"\n")
    if shutil.which("plutil"):
        r = subprocess.run(["plutil", "-lint", str(path)], capture_output=True, text=True)
        if r.returncode != 0:
            raise DeviceError(f"plutil -lint failed for {path}: {r.stderr.strip() or r.stdout.strip()}")


def package_ipa(bundle, out):
    """Write Payload/<bundle>.app as a zip (IPA) with executable modes preserved; returns SHA-256 hex."""
    import hashlib
    bundle, out = Path(bundle), Path(out)
    if out.suffix != ".ipa":
        out = out.with_suffix(".ipa")
    if out.resolve().is_relative_to(bundle.resolve()):
        raise DeviceError("the IPA cannot be inside the app bundle")
    out.parent.mkdir(parents=True, exist_ok=True)
    tmp = out.with_name(out.name + ".tmp")
    try:
        with zipfile.ZipFile(tmp, "w", zipfile.ZIP_DEFLATED, compresslevel=6) as z:
            for path in sorted(bundle.rglob("*")):
                rel = path.relative_to(bundle).as_posix()
                arc = f"Payload/{bundle.name}/{rel}"
                info = zipfile.ZipInfo(arc, date_time=(2020, 1, 1, 0, 0, 0))
                if path.is_symlink():
                    info.external_attr = (0o120777 << 16)
                    z.writestr(info, os.readlink(path))
                elif path.is_dir():
                    info.external_attr = (0o040755 << 16)
                    info.filename = arc + "/"
                    z.writestr(info, b"")
                else:
                    mode = path.stat().st_mode & 0o777
                    info.external_attr = ((0o100000 | mode) << 16)
                    info.compress_type = zipfile.ZIP_DEFLATED
                    z.writestr(info, path.read_bytes())
        os.replace(tmp, out)
    finally:
        try:
            tmp.unlink()
        except FileNotFoundError:
            pass
    return hashlib.sha256(out.read_bytes()).hexdigest()


def check_device_bundle(bundle, require_profile=True, require_signature=True):
    """Validate a signed device app bundle; returns plist info."""
    bundle = Path(bundle)
    info = ios_app.verify_bundle(bundle)
    if "iPhoneOS" not in (info.get("CFBundleSupportedPlatforms") or []):
        raise DeviceError(f"{bundle}: not a device (iphoneos) bundle; build it with make ios-device-app")
    profile_path = bundle / "embedded.mobileprovision"
    if require_profile and not profile_path.is_file():
        raise DeviceError(f"{profile_path}: missing embedded provisioning profile (sign with tools/pc/ios_device.py)")
    if profile_path.is_file():
        prof = load_profile(profile_path)
        team = prof["team_ids"][0]
        if not profile_application_id_matches(prof["app_id_pattern"], info["CFBundleIdentifier"], prof["team_ids"]):
            raise DeviceError(f"{profile_path}: profile {prof['uuid']} does not cover {info['CFBundleIdentifier']}")
        if prof["expired"]:
            raise DeviceError(f"{profile_path}: provisioning profile {prof['uuid']} is expired ({prof['expiration']})")
        profile_team = str(prof.get("entitlements", {}).get("com.apple.developer.team-identifier", team))
        if profile_team not in prof["team_ids"]:
            raise DeviceError(f"{profile_path}: profile entitlement team {profile_team} does not match TeamIdentifier")
    sig_dir = bundle / "_CodeSignature"
    if require_signature and shutil.which("codesign") and not sig_dir.is_dir():
        raise DeviceError(f"{bundle}: not signed (missing _CodeSignature); sign with tools/pc/ios_device.py sign")
    if shutil.which("codesign") and sig_dir.is_dir():
        r = subprocess.run(verify_codesign_command(bundle), capture_output=True, text=True)
        if r.returncode != 0:
            raise DeviceError(f"codesign --verify failed: {r.stderr.strip() or r.stdout.strip()}")
    return info


def sign_app(app, identity, profile_path, team=None, bundle_id=None, method=None, out=None, ipa=None,
             dry_run=False, allow_expired=False, run=subprocess.run):
    info = load_profile(profile_path)
    plan = sign_plan(app, info, profile_path, identity, team=team, bundle_id=bundle_id, method=method, out=out,
                     ipa=ipa, allow_expired=allow_expired)
    if dry_run:
        return plan
    if not identity_available(plan["identity"], run=run):
        raise DeviceError("signing identity unavailable")
    target = copy_bundle(plan["app"], plan["signed_app"])
    base = ios_app.verify_bundle(target)
    if base["CFBundleIdentifier"] != plan["bundle_id"]:
        base["CFBundleIdentifier"] = plan["bundle_id"]
        (target / "Info.plist").write_bytes(plistlib.dumps(base, fmt=plistlib.FMT_XML, sort_keys=True) + b"\n")
    write_entitlements(plan["entitlements_path"], plan["entitlements"])
    shutil.copyfile(plan["profile_path"], target / "embedded.mobileprovision")
    os.chmod(target / "embedded.mobileprovision", 0o644)
    r = run(plan["sign_command"], capture_output=True, text=True)
    if r.returncode != 0:
        raise DeviceError(f"codesign failed: {(r.stderr or r.stdout).strip()}")
    r = run(plan["verify_command"], capture_output=True, text=True)
    if r.returncode != 0:
        raise DeviceError(f"codesign verify failed: {(r.stderr or r.stdout).strip()}")
    ios_app.verify_bundle(target)
    check_device_bundle(target)
    plan["signed"] = True
    if plan["ipa"]:
        plan["ipa_sha256"] = package_ipa(target, plan["ipa"])
    return plan


def list_profiles(dirs=None, now=None):
    rows = []
    for directory in (dirs if dirs is not None else PROFILE_DIRS):
        directory = Path(directory)
        if not directory.is_dir():
            continue
        for path in sorted(directory.iterdir()):
            if not path.is_file() or path.suffix not in PROFILE_SUFFIXES:
                continue
            try:
                info = load_profile(path, now=now)
            except DeviceError as e:
                rows.append({"path": str(path), "error": str(e)})
                continue
            row = {k: v for k, v in info.items() if k != "entitlements"}
            row.pop("provisioned_devices", None)
            row["device_count"] = len(info["provisioned_devices"])
            row["path"] = str(path)
            rows.append(row)
    return rows


def _clean_metadata(value):
    """Profile/identity fields are printed: collapse control characters so a profile name cannot forge log lines."""
    return re.sub(r"[\x00-\x1f\x7f]+", " ", str(value)).strip()


def _print_profile(info, prefix="ios_device"):
    print(f"{prefix}: profile {_clean_metadata(info['uuid'])} ({_clean_metadata(info['name'])}) "
          f"kind={info['kind']} team={','.join(info['team_ids'])} "
          f"app_id={_clean_metadata(info['app_id_pattern'])} devices={len(info['provisioned_devices'])} "
          f"expires={info['expiration']} days_left={info['days_left']}")
    if info["expired"]:
        print(f"{prefix}: warning: profile is expired")
    if info["personal_team_hint"]:
        print(f"{prefix}: note: this development profile expires soon (personal/free teams use 7-day profiles)")


def _add_sign_arguments(ap):
    ap.add_argument("--app", type=Path, default=DEFAULT_APP,
                    help="validated unsigned iphoneos bundle (default build/ios-device/Mega Man Legends.app)")
    ap.add_argument("--out", type=Path, default=None,
                    help="signed output folder or .app path (default build/ios-device/signed)")
    ap.add_argument("--identity", required=True, help="codesign identity, e.g. 'Apple Development: Name (TEAMID)'")
    group = ap.add_mutually_exclusive_group(required=True)
    group.add_argument("--profile", type=Path, help="path to a .mobileprovision/.provisionprofile file")
    group.add_argument("--profile-uuid", help="UUID of an installed provisioning profile")
    ap.add_argument("--team", help="Apple team ID (default: the profile's team)")
    ap.add_argument("--bundle-id", help="CFBundleIdentifier override (default: the bundle's current id)")
    ap.add_argument("--method", choices=PROFILE_KINDS,
                    help="assert the expected profile kind (development/ad-hoc/app-store/enterprise)")
    ap.add_argument("--ipa", type=Path, help="also package the signed app as this .ipa")
    ap.add_argument("--dry-run", action="store_true", help="validate inputs and print the signing commands only")
    ap.add_argument("--allow-expired", action="store_true", help="allow an expired profile (testing only)")


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = ap.add_subparsers(dest="command", required=True)
    sign = sub.add_parser("sign", help="embed profile/entitlements and codesign the device app")
    _add_sign_arguments(sign)
    check = sub.add_parser("check", help="validate a device app bundle (profile, entitlements, signature)")
    check.add_argument("app", type=Path)
    check.add_argument("--unsigned", action="store_true", help="allow a bundle without embedded profile")
    pack = sub.add_parser("ipa", help="package an already-signed app bundle as a Payload .ipa")
    pack.add_argument("app", type=Path)
    pack.add_argument("--out", type=Path, required=True, help="output .ipa path")
    prof = sub.add_parser("profiles", help="list installed provisioning profiles (metadata only)")
    prof.add_argument("--dir", type=Path, action="append", help="profile directory (repeatable)")
    inst = sub.add_parser("install", help="install a signed device app with xcrun devicectl")
    inst.add_argument("--device", required=True, help="device UDID, ECID, serial or name")
    inst.add_argument("--app", type=Path, default=DEFAULT_SIGNED_DIR / "Mega Man Legends.app")
    inst.add_argument("--launch", action="store_true", help="launch the app after installing")
    inst.add_argument("--bundle-id", help="bundle id to launch (default from Info.plist)")
    inst.add_argument("--dry-run", action="store_true", help="print the devicectl commands only")
    sub.add_parser("devices", help="list devices known to devicectl")
    args = ap.parse_args(argv)
    try:
        if args.command == "sign":
            if args.profile_uuid:
                profile_path, info = find_profile_by_uuid(args.profile_uuid)
            else:
                profile_path, info = args.profile, load_profile(args.profile)
            _print_profile(info)
            if args.dry_run:
                plan = sign_plan(args.app, info, profile_path, args.identity, team=args.team,
                                 bundle_id=args.bundle_id, method=args.method, out=args.out, ipa=args.ipa,
                                 allow_expired=args.allow_expired)
                print(f"ios_device: dry run: {plan['method']} team={plan['team']} bundle_id={plan['bundle_id']}")
                print(f"ios_device: entitlements -> {plan['entitlements_path']}")
                print("ios_device: " + " ".join(plan["sign_command"]))
                print("ios_device: " + " ".join(plan["verify_command"]))
                if plan["ipa"]:
                    print(f"ios_device: would package {plan['ipa']}")
                return 0
            plan = sign_app(args.app, args.identity, profile_path, team=args.team, bundle_id=args.bundle_id,
                            method=args.method, out=args.out, ipa=args.ipa, allow_expired=args.allow_expired)
            print(f"ios_device: signed {plan['signed_app']} ({plan['method']}, team {plan['team']}, "
                  f"id {plan['bundle_id']}) with entitlements {plan['entitlements_path']}")
            if plan["ipa"]:
                print(f"ios_device: wrote {plan['ipa']} sha256={plan['ipa_sha256']}")
            if plan["profile"]["personal_team_hint"]:
                print("ios_device: personal/free-team profile expires in a few days; re-sign/reinstall after expiry")
            return 0
        if args.command == "check":
            info = check_device_bundle(args.app, require_profile=not args.unsigned,
                                       require_signature=not args.unsigned)
            print(f"ios_device: OK {args.app} ({info.get('CFBundleIdentifier')}, "
                  f"iOS {info.get('MinimumOSVersion')})")
            return 0
        if args.command == "ipa":
            check_device_bundle(args.app)
            sha = package_ipa(args.app, args.out)
            out = args.out if args.out.suffix == ".ipa" else args.out.with_suffix(".ipa")
            print(f"ios_device: wrote {out} sha256={sha}")
            return 0
        if args.command == "profiles":
            rows = list_profiles(args.dir)
            for row in rows:
                if "error" in row:
                    print(f"ios_device: profile {row['path']}: {row['error']}")
                else:
                    print(f"{_clean_metadata(row['uuid'])}\t{row['kind']}\t{','.join(row['team_ids'])}\t"
                          f"{_clean_metadata(row['app_id_pattern'])}\t{row['days_left']}d\t{row['device_count']} devices\t"
                          f"{_clean_metadata(row['name'])}\t{_clean_metadata(row['path'])}")
            return 0
        if args.command == "install":
            if not args.dry_run:
                check_device_bundle(args.app)
            cmd = devicectl_install_command(args.device, args.app)
            print("ios_device: " + " ".join(cmd))
            if args.dry_run:
                if args.launch:
                    print("ios_device: " + " ".join(devicectl_launch_command(args.device, args.bundle_id or "<id>")))
                return 0
            if shutil.which("xcrun") is None:
                raise DeviceError("xcrun not found: install Xcode command-line tools")
            r = subprocess.run(cmd)
            if r.returncode != 0:
                raise DeviceError("devicectl install failed (is the iPhone unlocked, trusted and in Developer Mode?)")
            if args.launch:
                bid = args.bundle_id or ios_app.verify_bundle(args.app)["CFBundleIdentifier"]
                r = subprocess.run(devicectl_launch_command(args.device, bid, console=True))
                if r.returncode != 0:
                    raise DeviceError("devicectl launch failed")
            return 0
        if args.command == "devices":
            if shutil.which("xcrun") is None:
                raise DeviceError("xcrun not found: install Xcode command-line tools")
            return subprocess.run(["xcrun", "devicectl", "list", "devices"]).returncode
    except DeviceError as e:
        print(f"ios_device: {e}", file=sys.stderr)
        return 1
    return 2


if __name__ == "__main__":
    sys.exit(main())
