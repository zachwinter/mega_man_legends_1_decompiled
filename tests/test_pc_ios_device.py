"""iOS device signing/packaging workflow (issue #30): tools/pc/ios_device.py's profile parsing, entitlements, command
generation, dry-run CLI, IPA packaging and secret hygiene. Uses synthetic profiles/bundles only; no real Apple IDs,
certificates, provisioning profiles, devices or game data."""
import datetime as dt
import hashlib
import plistlib
import struct
import sys
import zipfile
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools" / "pc"))
sys.path.insert(0, str(ROOT / "tools"))
import ios_app  # noqa: E402
import ios_device  # noqa: E402
import check_hygiene  # noqa: E402

APP_NAME, APP_ID = ios_app.app_identity()
TEAM = "TEAM123456"


def fake_macho(cpu=ios_app.CPU_ARM64, filetype=ios_app.MH_EXECUTE, platform=2, minos=(16, 0, 0)):
    packed = (minos[0] << 16) | (minos[1] << 8) | minos[2]
    load = struct.pack("<IIIIII", ios_app.LC_BUILD_VERSION, 24, platform, packed, 0, 0)
    return ios_app.MH_MAGIC_64 + struct.pack("<IIIII", cpu, 0, filetype, 1, len(load)) + b"\0" * 8 + load


def make_profile_data(kind="development", team=TEAM, app_id=f"{TEAM}.{APP_ID}", days=30, now=None):
    now = now or dt.datetime.now(dt.timezone.utc)
    ent = {"application-identifier": app_id, "com.apple.developer.team-identifier": team,
           "get-task-allow": kind == "development"}
    if kind == "app-store":
        ent["beta-reports-active"] = True
    data = {
        "UUID": "11111111-2222-3333-4444-555555555555",
        "Name": f"Synthetic {kind} profile",
        "TeamIdentifier": [team],
        "Entitlements": ent,
        "ExpirationDate": now + dt.timedelta(days=days),
    }
    if kind in ("development", "ad-hoc"):
        data["ProvisionedDevices"] = ["00008110-000000000000001E"]
    if kind == "enterprise":
        data["ProvisionsAllDevices"] = True
    return data


def make_fake_device_bundle(tmp_path, bundle_id=APP_ID):
    program = tmp_path / "pc_game"
    program.write_bytes(fake_macho(platform=2))
    metallibs = tmp_path / "metallibs"
    metallibs.mkdir()
    for name in ios_app.METALLIBS:
        (metallibs / name).write_bytes(b"MTLB" + name.encode())
    out = tmp_path / "bundle"
    assert ios_app.main(["--program", str(program), "--out", str(out), "--platform", "device",
                         "--metallib-dir", str(metallibs), "--no-sign", "--bundle-id", bundle_id]) == 0
    return out / f"{APP_NAME}.app"


def test_identity_team_method_and_bundle_id_validation():
    assert ios_device.validate_identity("Apple Development: User (TEAM123456)") == \
        "Apple Development: User (TEAM123456)"
    for bad in ("", "-", "a\nb"):
        with pytest.raises(ios_device.DeviceError):
            ios_device.validate_identity(bad)
    assert ios_device.validate_team(TEAM) == TEAM
    for bad in ("short", "team123456", "TEAM-12345", "TOOLONG12345"):
        with pytest.raises(ios_device.DeviceError):
            ios_device.validate_team(bad)
    for method in ios_device.PROFILE_KINDS:
        assert ios_device.validate_method(method) == method
    with pytest.raises(ios_device.DeviceError):
        ios_device.validate_method("distribution")
    assert ios_app.validate_bundle_id("com.example.mml-test") == "com.example.mml-test"
    with pytest.raises(ios_app.BuildError):
        ios_app.validate_bundle_id("nodots")


def test_profile_parsing_classifies_kinds_expiry_and_personal_hint():
    now = dt.datetime(2026, 12, 15, tzinfo=dt.timezone.utc)
    expected = {"development": "development", "ad-hoc": "ad-hoc", "app-store": "app-store",
                "enterprise": "enterprise"}
    for source_kind, kind in expected.items():
        info = ios_device.parse_profile_plist(make_profile_data(source_kind, now=now), now=now)
        assert info["kind"] == kind
        assert info["team_ids"] == [TEAM]
        assert info["app_id_pattern"] == f"{TEAM}.{APP_ID}"
        assert info["expired"] is False and info["days_left"] == 30
        assert info["get_task_allow"] == (kind == "development")
        assert info["personal_team_hint"] is False
        assert info["entitlements"]["com.apple.developer.team-identifier"] == TEAM
    personal = ios_device.parse_profile_plist(make_profile_data("development", days=6, now=now), now=now)
    assert personal["kind"] == "development" and personal["personal_team_hint"] is True
    expired = ios_device.parse_profile_plist(make_profile_data("development", days=-1, now=now), now=now)
    assert expired["expired"] is True and expired["days_left"] < 0
    broken = make_profile_data("development", now=now)
    del broken["UUID"]
    with pytest.raises(ios_device.DeviceError, match="UUID"):
        ios_device.parse_profile_plist(broken, now=now)


def test_profile_application_id_matching_and_entitlements():
    assert ios_device.profile_application_id_matches(f"{TEAM}.*", "com.example.mml", [TEAM])
    assert ios_device.profile_application_id_matches(f"{TEAM}.com.example.*", "com.example.mml", [TEAM])
    assert ios_device.profile_application_id_matches(f"{TEAM}.com.example.mml", "com.example.mml", [TEAM])
    assert not ios_device.profile_application_id_matches(f"{TEAM}.com.example.mml", "com.example.other", [TEAM])
    assert not ios_device.profile_application_id_matches("OTHERTEAM1.*", "com.example.mml", [TEAM])
    profile = ios_device.parse_profile_plist(make_profile_data("app-store"))
    ent = ios_device.make_entitlements(TEAM, "com.example.mml", profile["entitlements"])
    assert ent["application-identifier"] == f"{TEAM}.com.example.mml"
    assert ent["com.apple.developer.team-identifier"] == TEAM
    assert ent["get-task-allow"] is False
    assert ent["beta-reports-active"] is True
    with pytest.raises(ios_device.DeviceError):
        ios_device.make_entitlements("bad", "com.example.mml")


def test_signing_devicectl_and_verify_command_generation():
    dev = ios_device.signing_command("/tmp/X.app", "Apple Development: A (TEAM123456)", "/tmp/X.entitlements",
                                     timestamp=False)
    assert dev[:3] == ["codesign", "--force", "--sign"]
    assert "--timestamp=none" in dev and "--generate-entitlement-der" in dev
    assert "--entitlements" in dev and dev[-1] == "/tmp/X.app"
    dist = ios_device.signing_command("/tmp/X.app", "Apple Distribution: A (TEAM123456)", "/tmp/X.entitlements",
                                      timestamp=True)
    assert "--timestamp" in dist and "--timestamp=none" not in dist
    assert ios_device.verify_codesign_command("/tmp/X.app") == [
        "codesign", "--verify", "--deep", "--strict", "--verbose=2", "/tmp/X.app"]
    assert ios_device.devicectl_install_command("UDID", "/tmp/X.app") == [
        "xcrun", "devicectl", "device", "install", "app", "--device", "UDID", "/tmp/X.app"]
    launch = ios_device.devicectl_launch_command("UDID", "org.mml1.MegaManLegends",
                                                 env={"MML_IOS_FRAMES": "300"}, console=True)
    assert launch[:6] == ["xcrun", "devicectl", "device", "process", "launch", "--device"]
    assert "--console" in launch and "--environment" in launch
    assert '"MML_IOS_FRAMES": "300"' in launch[-2] and launch[-1] == "org.mml1.MegaManLegends"


def test_find_profile_by_uuid_and_list_profiles(tmp_path):
    profiles = tmp_path / "profiles"
    profiles.mkdir()
    one = make_profile_data("development")
    two = make_profile_data("app-store", app_id=f"{TEAM}.com.example.other")
    two["UUID"] = "AAAAAAAA-BBBB-CCCC-DDDD-EEEEEEEEEEEE"
    (profiles / "one.mobileprovision").write_bytes(plistlib.dumps(one))
    (profiles / "two.mobileprovision").write_bytes(plistlib.dumps(two))
    (profiles / "junk.mobileprovision").write_bytes(b"not a plist")
    path, info = ios_device.find_profile_by_uuid("aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee", dirs=[profiles])
    assert path.name == "two.mobileprovision" and info["kind"] == "app-store"
    with pytest.raises(ios_device.DeviceError):
        ios_device.find_profile_by_uuid("does-not-exist", dirs=[profiles])
    rows = ios_device.list_profiles([profiles])
    kinds = {row.get("kind"): row for row in rows if "kind" in row}
    assert set(kinds) == {"development", "app-store"}
    assert "entitlements" not in kinds["development"]
    assert kinds["development"]["device_count"] == 1
    assert any("error" in row for row in rows)


def test_ios_device_cli_dry_run_sign_and_ipa_packaging(tmp_path, capsys):
    bundle = make_fake_device_bundle(tmp_path)
    profile = tmp_path / "synthetic.mobileprovision"
    profile.write_bytes(plistlib.dumps(make_profile_data("development")))
    out = tmp_path / "signed"
    rc = ios_device.main(["sign", "--app", str(bundle), "--out", str(out),
                          "--identity", "Apple Development: Test (TEAM123456)",
                          "--profile", str(profile), "--dry-run"])
    assert rc == 0, capsys.readouterr().err
    printed = capsys.readouterr().out
    assert "dry run: development team=TEAM123456" in printed
    assert "codesign --force --sign Apple Development: Test (TEAM123456)" in printed
    assert "--timestamp=none" in printed
    assert not out.exists()                       # dry run writes nothing
    # bundle-id not covered by the profile is refused
    assert ios_device.main(["sign", "--app", str(bundle), "--out", str(out),
                            "--identity", "Apple Development: Test (TEAM123456)",
                            "--profile", str(profile), "--bundle-id", "com.example.other",
                            "--dry-run"]) == 1
    assert "not covered by provisioning profile" in capsys.readouterr().err
    # wrong asserted method is refused
    assert ios_device.main(["sign", "--app", str(bundle), "--out", str(out),
                            "--identity", "Apple Development: Test (TEAM123456)",
                            "--profile", str(profile), "--method", "app-store", "--dry-run"]) == 1
    assert "is a development profile, not app-store" in capsys.readouterr().err
    # the signed copy may not replace or nest inside the unsigned input bundle
    assert ios_device.main(["sign", "--app", str(bundle), "--out", str(tmp_path / "bundle"),
                            "--identity", "Apple Development: Test (TEAM123456)",
                            "--profile", str(profile), "--dry-run"]) == 1
    assert "signed output must be separate" in capsys.readouterr().err
    assert ios_device.main(["sign", "--app", str(bundle), "--out", str(bundle / "inner"),
                            "--identity", "Apple Development: Test (TEAM123456)",
                            "--profile", str(profile), "--dry-run"]) == 1
    assert "signed output must be separate" in capsys.readouterr().err
    # expired profile refused unless --allow-expired
    expired = tmp_path / "expired.mobileprovision"
    expired.write_bytes(plistlib.dumps(make_profile_data("development", days=-1)))
    assert ios_device.main(["sign", "--app", str(bundle), "--out", str(out),
                            "--identity", "Apple Development: Test (TEAM123456)",
                            "--profile", str(expired), "--dry-run"]) == 1
    assert "expired" in capsys.readouterr().err

    # IPA packaging preserves Payload/<app>.app layout and executable mode.
    import shutil
    signed = tmp_path / "signed-app" / bundle.name
    shutil.copytree(bundle, signed)
    shutil.copyfile(profile, signed / "embedded.mobileprovision")
    info = ios_device.check_device_bundle(signed, require_profile=True, require_signature=False)
    assert info["CFBundleIdentifier"] == APP_ID
    ipa = tmp_path / "out.ipa"
    sha = ios_device.package_ipa(signed, ipa)
    assert sha == hashlib.sha256(ipa.read_bytes()).hexdigest()
    with zipfile.ZipFile(ipa) as z:
        names = z.namelist()
        assert f"Payload/{bundle.name}/Info.plist" in names
        assert f"Payload/{bundle.name}/pc_game" in names
        exe = z.getinfo(f"Payload/{bundle.name}/pc_game")
        assert (exe.external_attr >> 16) & 0o111
        assert z.read(f"Payload/{bundle.name}/embedded.mobileprovision") == profile.read_bytes()


def test_check_device_bundle_rejects_missing_wrong_or_expired_profile(tmp_path):
    bundle = make_fake_device_bundle(tmp_path)
    with pytest.raises(ios_device.DeviceError, match="missing embedded provisioning profile"):
        ios_device.check_device_bundle(bundle, require_signature=False)
    bad = tmp_path / "other.mobileprovision"
    bad.write_bytes(plistlib.dumps(make_profile_data("development", app_id=f"{TEAM}.com.example.other")))
    (bundle / "embedded.mobileprovision").write_bytes(bad.read_bytes())
    with pytest.raises(ios_device.DeviceError, match="does not cover"):
        ios_device.check_device_bundle(bundle, require_signature=False)
    expired = tmp_path / "expired.mobileprovision"
    expired.write_bytes(plistlib.dumps(make_profile_data("development", days=-1)))
    (bundle / "embedded.mobileprovision").write_bytes(expired.read_bytes())
    with pytest.raises(ios_device.DeviceError, match="expired"):
        ios_device.check_device_bundle(bundle, require_signature=False)
    # A simulator bundle is refused as a device app.
    program = tmp_path / "sim_game"
    program.write_bytes(fake_macho(platform=7))
    out = tmp_path / "sim"
    assert ios_app.main(["--program", str(program), "--out", str(out), "--platform", "simulator",
                         "--metallib-dir", str(tmp_path / "metallibs"), "--no-sign"]) == 0
    with pytest.raises(ios_device.DeviceError, match="not a device"):
        ios_device.check_device_bundle(out / f"{APP_NAME}.app", require_signature=False, require_profile=False)


def test_secret_and_artifact_extensions_are_ignored_and_forbidden_in_repo():
    text = (ROOT / ".gitignore").read_text()
    for pattern in ("*.mobileprovision", "*.provisionprofile", "*.p12", "*.cer", "*.ipa"):
        assert pattern in text
    for ext in (".mobileprovision", ".provisionprofile", ".p12", ".cer", ".p8", ".ipa", ".xcarchive"):
        assert ext in check_hygiene.FORBIDDEN_EXTS
    # No tracked file has a signing secret/packaged-app extension.
    import subprocess
    listed = subprocess.run(["git", "ls-files"], cwd=ROOT, capture_output=True, text=True, check=True).stdout
    assert not [p for p in listed.splitlines() if Path(p).suffix.lower() in
                {".mobileprovision", ".provisionprofile", ".p12", ".cer", ".p8", ".ipa", ".xcarchive"}]


def test_hygiene_rejects_files_inside_xcarchive_bundles(tmp_path):
    import subprocess
    def git(*args):
        subprocess.run(["git", "-C", str(tmp_path), *args], check=True, capture_output=True)
    git("init", "-q")
    git("config", "user.name", "Synthetic")
    git("config", "user.email", "synthetic@example.invalid")
    artifact = tmp_path / "Build.xcarchive" / "Info.plist"
    artifact.parent.mkdir()
    artifact.write_text("synthetic\n")
    git("add", "Build.xcarchive/Info.plist")
    res = subprocess.run([sys.executable, str(ROOT / "tools/check_hygiene.py"), "--staged"],
                         cwd=tmp_path, capture_output=True, text=True)
    assert res.returncode == 1
    assert "forbidden artifact folder (Build.xcarchive)" in res.stderr
