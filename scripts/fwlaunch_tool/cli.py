"""The fwlaunch command. It needs Python 3.10 and the `cryptography` package, which Zephyr's
and ESP-IDF's environments already have, and esptool to flash Espressif chips."""

from __future__ import annotations

import argparse
import base64
import hashlib
import json
import os
import re
import sys
import tempfile
import urllib.error
import urllib.parse
import urllib.request
import zipfile
from dataclasses import dataclass
from io import BytesIO
from pathlib import Path

HELP = """\
fwlaunch keygen --out my-key.pem
    Makes a signing key. Keep it private, and add the .pub.pem file in the portal.

fwlaunch pack <firmware.fwlaunch.json>... --product <id> --sign-with my-key.pem [--out file]
              [--version 2.1.0] [--sbom file]
    Makes a signed release bundle from the file that the SDK's build writes. Signing happens
    here, and the key is never uploaded. With --version, stops if the build has another one.
    -d <build folder> finds the file in a build. For a product made with several kinds of
    hardware, give each one's build, such as -d build/c3 -d build/c6: one bundle holds them all.
    The bill of materials lists the SDK's own parts unless you give a CycloneDX file.

fwlaunch upload <bundle> --product <id> [--notes "What changed"] [--matter-certified]
    Uploads a bundle and starts it on test devices. With notes, also asks for approval.
    In GitHub Actions no key is needed. Elsewhere set FWLAUNCH_DEVELOPER_UPLOAD_KEY.

fwlaunch factory [<port>...] --product <id> --revision B --brand-key release.pub.pem
                 --firmware <build folder> [--batch name] [--out factory.bin] [--ca file]
    Sets up devices as a factory does. For each serial port: makes the device's own key, gets
    its certificate from the platform, writes its factory data (fwlaunch_zephyr/factory.h in
    the SDK), and flashes it with the firmware as the build's flasher_args.json says. That
    erases the device first, and uses Espressif's esptool. With no ports, writes one device's
    factory data to --out, for your own flashing tool. Each device uses one certificate from
    the factory key in FWLAUNCH_DEVICE_CERTIFICATE_KEY. --ca names the certificate authority
    of a platform of your own.

fwlaunch provision --product <id> --csr device.csr --out <folder> [--revision B] [--batch name]
    Only gets a certificate for a device, with a factory key.

FWLAUNCH_API is the address of the platform: https://api.fwlaunch.com unless you set it.
Keys come from FWLAUNCH_DEVELOPER_UPLOAD_KEY for uploads, FWLAUNCH_DEVICE_CERTIFICATE_KEY for
certificates, or FWLAUNCH_API_KEY for either. --env-file reads them from a file that git
ignores; west fwlaunch reads the workspace's .env by itself.
"""

SDK_ROOT = Path(__file__).resolve().parents[2]


class Problem(Exception):
    """Something the person can fix. Shown without a stack trace."""


def _crypto():
    try:
        from cryptography.hazmat.primitives import hashes, serialization
        from cryptography.hazmat.primitives.asymmetric import ec
        from cryptography.hazmat.primitives.asymmetric.utils import decode_dss_signature
    except ImportError as error:
        raise Problem("Install the cryptography package: pip install cryptography") from error
    return hashes, serialization, ec, decode_dss_signature


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def read_env_file(path: str | os.PathLike[str]) -> None:
    """Sets the variables in a .env file that are not set already. Lines are NAME=value."""
    for line in Path(path).read_text().splitlines():
        line = line.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        name, value = line.split("=", 1)
        name = name.removeprefix("export ").strip()
        value = value.strip()
        if len(value) >= 2 and value[0] == value[-1] and value[0] in "\"'":
            value = value[1:-1]
        os.environ.setdefault(name, value)


# ---------- Keys ----------


def keygen(out: str) -> None:
    _, serialization, ec, _ = _crypto()
    key = ec.generate_private_key(ec.SECP256R1())
    secret = key.private_bytes(
        serialization.Encoding.PEM,
        serialization.PrivateFormat.PKCS8,
        serialization.NoEncryption(),
    )
    public = key.public_key().public_bytes(
        serialization.Encoding.PEM, serialization.PublicFormat.SubjectPublicKeyInfo
    )
    # Never overwrite a key.
    try:
        handle = os.open(out, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    except FileExistsError as error:
        raise Problem(f"{out} already exists. A key is never replaced.") from error
    with os.fdopen(handle, "wb") as file:
        file.write(secret)
    public_path = re.sub(r"\.pem$", "", out) + ".pub.pem"
    Path(public_path).write_bytes(public)
    print(f"Keep {out} private and backed up. Add {public_path} in the portal.")


def point(pem: str | bytes) -> bytes:
    """A P-256 public key as the device keeps it: the byte 4, then X, then Y."""
    _, serialization, ec, _ = _crypto()
    data = pem.encode() if isinstance(pem, str) else pem
    key = serialization.load_pem_public_key(data)
    if not isinstance(key, ec.EllipticCurvePublicKey) or key.curve.name != "secp256r1":
        raise Problem("That is not a P-256 public key.")
    return key.public_bytes(
        serialization.Encoding.X962, serialization.PublicFormat.UncompressedPoint
    )


# ---------- Release bundles ----------

# A fixed date, so the same build gives the same file.
_ZIP_DATE = (1980, 1, 1, 0, 0, 0)


def _zip(files: dict[str, bytes]) -> bytes:
    out = BytesIO()
    with zipfile.ZipFile(out, "w") as archive:
        for name, data in files.items():
            info = zipfile.ZipInfo(name, date_time=_ZIP_DATE)
            info.compress_type = zipfile.ZIP_DEFLATED
            info.create_system = 0
            archive.writestr(info, data)
    return out.getvalue()


_SYMBOL = re.compile(r"^([0-9a-f]+) ([0-9a-f]+) [tTwW] ([^\t]+)(?:\t(.*))?$")


def _symbols(text: str) -> list[dict[str, object]]:
    """Function names and addresses, so crash reports can show them."""
    found: list[dict[str, object]] = []
    for line in text.split("\n"):
        match = _SYMBOL.match(line)
        if not match:
            continue
        symbol: dict[str, object] = {
            "address": int(match[1], 16),
            "size": int(match[2], 16),
            "name": match[3][:300],
        }
        if match[4]:
            symbol["file"] = match[4].split("/")[-1][:300]
        found.append(symbol)
    return found


def _pack_build(
    build: str, product: str, key: str, version: str | None, sbom: str | None
) -> tuple[str, str, dict[str, bytes]]:
    """A signed build: its version, its hardware, and its files in the bundle."""
    hashes, serialization, ec, decode_dss_signature = _crypto()
    build_file = Path(build)
    if not build_file.exists():
        raise Problem(f"{build} does not exist. Build with the SDK first.")
    info = json.loads(build_file.read_text())
    if version and version != info["version"]:
        raise Problem(f"The build says it is {info['version']}, not {version}.")
    if not info.get("revisions"):
        raise Problem("Add REVISIONS to fwlaunch_firmware() in your CMake file.")

    def at(name: str) -> Path:
        return (build_file.parent / name).resolve()

    firmware = at(info["image"]).read_bytes()
    signing = serialization.load_pem_private_key(Path(key).read_bytes(), password=None)
    if not isinstance(signing, ec.EllipticCurvePrivateKey) or signing.curve.name != "secp256r1":
        raise Problem('The signing key must be P-256. Make one with "fwlaunch keygen".')
    digest = sha256(firmware)
    statement = f"fwlaunch-firmware-v1\n{product}\n{info['hardware']}\n{info['version']}\n{digest}\n"
    r, s = decode_dss_signature(signing.sign(statement.encode(), ec.ECDSA(hashes.SHA256())))
    spki = signing.public_key().public_bytes(
        serialization.Encoding.DER, serialization.PublicFormat.SubjectPublicKeyInfo
    )
    manifest: dict[str, object] = {
        "format": 1,
        "product_id": product,
        "version": info["version"],
        "hardware": info["hardware"],
        "revisions": info["revisions"],
        "sha256": digest,
        "signature": base64.b64encode(r.to_bytes(32, "big") + s.to_bytes(32, "big")).decode(),
        "key_fingerprint": sha256(spki),
    }
    if info.get("slotBytes"):
        manifest["slot_size"] = info["slotBytes"]
    symbols = _symbols(at(info["symbols"]).read_text()) if info.get("symbols") else []
    files = {
        "manifest.json": json.dumps(manifest, separators=(",", ":")).encode(),
        "firmware.bin": firmware,
        "tokens.csv": at(info["tokens"]).read_bytes(),
        "sbom.json": Path(sbom or SDK_ROOT / "sbom.json").read_bytes(),
        "symbols.json": json.dumps(symbols, separators=(",", ":")).encode(),
    }
    return info["version"], info["hardware"], files


def pack(
    builds: list[str],
    product: str,
    key: str,
    version: str | None = None,
    sbom: str | None = None,
    out: str | None = None,
) -> tuple[str, str, list[str]]:
    """Writes one bundle, with a build for each kind of hardware. Returns its path, its version
    and the hardware in it."""
    packed: dict[str, dict[str, bytes]] = {}
    sources: dict[str, str] = {}
    release = ""
    for build in builds:
        found, hardware, files = _pack_build(build, product, key, version, sbom)
        if packed and found != release:
            raise Problem(
                f"A bundle is one version, but {builds[0]} is {release} and {build} is {found}."
            )
        if hardware in packed:
            raise Problem(f"{sources[hardware]} and {build} are both for {hardware}.")
        release = found
        packed[hardware] = files
        sources[hardware] = build
    names = sorted(packed)
    if len(names) == 1:
        contents = packed[names[0]]
        target = out or f"{release}-{names[0]}.fwlaunch"
    else:
        # Each build in a folder of its own.
        contents = {f"{kind}/{name}": data for kind in names for name, data in packed[kind].items()}
        target = out or f"{release}.fwlaunch"
    Path(target).write_bytes(_zip(contents))
    return target, release, names


# ---------- The platform ----------

UPLOAD_KEY = "FWLAUNCH_DEVELOPER_UPLOAD_KEY"
CERTIFICATE_KEY = "FWLAUNCH_DEVICE_CERTIFICATE_KEY"


def api_address() -> str:
    return (os.environ.get("FWLAUNCH_API") or "https://api.fwlaunch.com").rstrip("/")


def _credential(product: str, name: str) -> str:
    """An API key if there is one. Otherwise GitHub proves which repository is calling."""
    key = os.environ.get(name) or os.environ.get("FWLAUNCH_API_KEY")
    if key:
        return key
    url = os.environ.get("ACTIONS_ID_TOKEN_REQUEST_URL")
    if not url:
        raise Problem(f'Set {name}. In GitHub Actions, add "id-token: write" under permissions instead.')
    parts = urllib.parse.urlsplit(url)
    query = urllib.parse.parse_qsl(parts.query) + [("audience", f"fwlaunch:{product}")]
    request = urllib.request.Request(
        urllib.parse.urlunsplit(parts._replace(query=urllib.parse.urlencode(query))),
        headers={"authorization": f"Bearer {os.environ.get('ACTIONS_ID_TOKEN_REQUEST_TOKEN', '')}"},
    )
    try:
        with urllib.request.urlopen(request) as response:
            return json.load(response)["value"]
    except urllib.error.HTTPError as error:
        raise Problem(f"GitHub refused an identity token ({error.code}).") from error


def call(path: str, product: str, body: bytes | dict, key: str) -> dict:
    binary = isinstance(body, bytes)
    request = urllib.request.Request(
        f"{api_address()}/v1/products/{product}{path}",
        method="POST",
        data=body if binary else json.dumps(body).encode(),
        headers={
            "authorization": f"Bearer {_credential(product, key)}",
            "content-type": "application/octet-stream" if binary else "application/json",
        },
    )
    try:
        with urllib.request.urlopen(request) as response:
            answer, ok = json.load(response), True
    except urllib.error.HTTPError as error:
        try:
            answer = json.load(error)
        except ValueError:
            answer = {}
        answer.setdefault("error", f"The platform refused this ({error.code}).")
        ok = False
    except urllib.error.URLError as error:
        raise Problem(f"Could not reach {api_address()}: {error.reason}") from error
    checks = answer.get("checks", [])
    several = len({check.get("hardware") for check in checks}) > 1
    for check in checks:
        name = f"{check['hardware']}, {check['name']}" if several else check["name"]
        print(f"{'pass' if check['passed'] else 'FAIL'}  {name}: {check['detail']}")
    if not ok:
        raise Problem(str(answer["error"]))
    return answer


# ---------- Factory ----------

# Each field of fwlaunch_zephyr/factory.h in the SDK, and its room in bytes.
FACTORY_FIELDS = {
    "device_id": 65,
    "product_id": 65,
    "revision": 17,
    "certificate": 2048,
    "private_key": 512,
    "platform_key": 65,
    "brand_key": 65,
    "gateway_host": 128,
    "ca": 1024,
    "time_server": 128,
}
FACTORY_MARK = b"FWLFACT1"


def factory_data(values: dict[str, str | bytes]) -> bytes:
    """The bytes the device reads with fwlaunch::zephyr::ReadFactory()."""
    parts = [FACTORY_MARK]
    for name, room in FACTORY_FIELDS.items():
        value = values[name]
        data = value.encode() if isinstance(value, str) else value
        # Text needs a zero byte at the end.
        if len(data) > room - (1 if isinstance(value, str) else 0):
            raise Problem(f"The factory data has no room for this {name}.")
        parts.append(data.ljust(room, b"\0"))
    return b"".join(parts)


def certificate_request() -> tuple[str, str]:
    """A new P-256 key for a device, and a request for its certificate. Returns both as PEM."""
    hashes, serialization, ec, _ = _crypto()
    from cryptography import x509
    from cryptography.x509.oid import NameOID

    key = ec.generate_private_key(ec.SECP256R1())
    # The platform names the device itself, so the name asked for does not matter.
    name = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, "device")])
    request = x509.CertificateSigningRequestBuilder().subject_name(name).sign(key, hashes.SHA256())
    key_pem = key.private_bytes(
        serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8, serialization.NoEncryption()
    )
    return request.public_bytes(serialization.Encoding.PEM).decode(), key_pem.decode()


@dataclass
class FlashPlan:
    chip: str
    files: list[tuple[str, str]]  # Address, then file.
    factory_at: str


def flash_plan(build: str) -> FlashPlan:
    """What goes where in flash, from the flasher_args.json that the build writes."""
    file = Path(build) / "flasher_args.json"
    if not file.exists():
        raise Problem(f"{file} is missing. Give the build's zephyr folder.")
    plan = json.loads(file.read_text())
    if not plan.get("factory_offset"):
        raise Problem(f"{file} does not say where factory data goes.")
    chip = plan.get("extra_esptool_args", {}).get("chip")
    if not chip:
        raise Problem(f"{file} does not name the chip.")
    files = [(at, str((Path(build) / name).resolve())) for at, name in plan["flash_files"].items()]
    return FlashPlan(chip, files, plan["factory_offset"])


def flash(port: str, plan: FlashPlan, factory: str) -> None:
    try:
        import esptool
    except ImportError as error:
        raise Problem("Install esptool to flash Espressif chips: pip install esptool") from error
    files = [part for pair in [*plan.files, (plan.factory_at, factory)] for part in pair]
    # esptool 4, in older ESP-IDF environments, spells it with an underscore.
    write = "write_flash" if str(getattr(esptool, "__version__", "5")).startswith("4") else "write-flash"
    try:
        esptool.main(["--chip", plan.chip, "--port", port, write, "--erase-all", *files])
    except SystemExit as error:
        if error.code not in (0, None):
            raise Problem(f"Could not flash {port}. See esptool's message above.") from error
    except Exception as error:  # esptool's FatalError, and serial port errors
        raise Problem(f"Could not flash {port}: {error}") from error


def factory(
    ports: list[str],
    product: str,
    revision: str,
    brand_key: str,
    firmware: str | None = None,
    batch: str | None = None,
    out: str | None = None,
    ca: str | None = None,
    time_server: str = "pool.ntp.org",
) -> list[str]:
    if not ports and not out:
        raise Problem("Give the devices' serial ports, or --out.")
    brand = point(Path(brand_key).read_bytes())
    authority = Path(ca).read_text() if ca else ""
    plan = flash_plan(need(firmware, "--firmware")) if ports else None
    gateway = "devices." + re.sub(r"^api\.", "", urllib.parse.urlsplit(api_address()).hostname or "")
    devices = []
    with tempfile.TemporaryDirectory(prefix="fwlaunch-factory-") as work:
        for port in ports or [None]:
            csr, private_key = certificate_request()
            body = {"csr_pem": csr, "revision": revision}
            if batch:
                body["batch"] = batch
            answer = call("/devices", product, body, CERTIFICATE_KEY)
            data = factory_data(
                {
                    "device_id": str(answer["device_id"]),
                    "product_id": product,
                    "revision": revision,
                    "certificate": str(answer["certificate_pem"]),
                    "private_key": private_key,
                    "platform_key": point(str(answer["platform_key_pem"])),
                    "brand_key": brand,
                    "gateway_host": gateway,
                    "ca": authority,
                    "time_server": time_server,
                }
            )
            # It holds the device's private key, so only this user may read it, and only briefly.
            target = os.path.join(work, "factory.bin") if port else need(out, "--out")
            handle = os.open(target, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
            with os.fdopen(handle, "wb") as file:
                file.write(data)
            if port and plan:
                try:
                    flash(port, plan, target)
                except Problem as problem:
                    # The platform already made the device, and counted its certificate.
                    raise Problem(f"{problem} Device {answer['device_id']} was not set up.") from problem
                os.remove(target)
            print(f"{port}: device {answer['device_id']}" if port else f"Device {answer['device_id']}")
            devices.append(str(answer["device_id"]))
    return devices


# ---------- The command ----------


def need(value: str | None, name: str) -> str:
    if not value:
        raise Problem(f'Missing {name}. Run "fwlaunch help" for the options.')
    return value


def parser() -> argparse.ArgumentParser:
    parse = argparse.ArgumentParser(prog="fwlaunch", add_help=False)
    parse.add_argument("command", nargs="?", default="help")
    parse.add_argument("targets", nargs="*")
    for option in [
        "--product",
        "--version",
        "--sign-with",
        "--out",
        "--notes",
        "--csr",
        "--revision",
        "--batch",
        "--sbom",
        "--brand-key",
        "--firmware",
        "--ca",
        "--time-server",
        "--env-file",
    ]:
        parse.add_argument(option)
    parse.add_argument("-d", "--build-dir", action="append")
    parse.add_argument("--security", action="store_true")
    parse.add_argument("--matter-certified", action="store_true")
    parse.add_argument("-h", "--help", action="store_true")
    return parse


def built(build_dir: str, wanted: str) -> Path:
    """The zephyr folder of the app in a build, found by a file it holds, such as
    flasher_args.json. Sysbuild puts each image in a folder of its own."""
    root = Path(build_dir)
    for folder in [root / "zephyr", *sorted(root.glob("*/zephyr"))]:
        if any(folder.glob(wanted)):
            return folder
    raise Problem(f"Found no {wanted} in {build_dir}. Build the firmware first.")


def main(args: list[str]) -> None:
    """Raises Problem for anything the person can fix."""
    values = parser().parse_args(args)
    if values.env_file:
        read_env_file(values.env_file)
    # west fwlaunch gives these from the workspace.
    values.product = values.product or os.environ.get("FWLAUNCH_PRODUCT")
    default_build = os.environ.get("FWLAUNCH_BUILD_DIR")
    build_dirs = values.build_dir or ([default_build] if default_build else [])
    command, targets = values.command, values.targets
    if values.help:
        command = "help"
    if command == "keygen":
        keygen(need(values.out, "--out"))
    elif command == "pack":
        if not targets:
            folders = [built(folder, "*.fwlaunch.json") for folder in build_dirs]
            targets = [str(sorted(folder.glob("*.fwlaunch.json"))[0]) for folder in folders]
        need(targets[0] if targets else None, "the .fwlaunch.json file")
        out, version, hardware = pack(
            builds=targets,
            product=need(values.product, "--product"),
            key=need(values.sign_with, "--sign-with"),
            version=values.version,
            sbom=values.sbom,
            out=values.out,
        )
        print(f"Wrote {out}: {version} for {', '.join(hardware)}")
    elif command == "upload":
        query = {}
        if values.notes:
            query["notes"] = values.notes
        if values.matter_certified:
            query["matter_certified"] = "true"
        if values.security:
            query["security"] = "true"
        bundle = Path(need(targets[0] if targets else None, "the bundle")).read_bytes()
        product = need(values.product, "--product")
        answer = call(f"/releases?{urllib.parse.urlencode(query)}", product, bundle, UPLOAD_KEY)
        if answer.get("on_test_devices"):
            print(f"Uploaded, and started on test devices.\n{answer['url']}")
        else:
            print(f"Uploaded. Start it on test devices in the portal:\n{answer['url']}")
    elif command == "factory":
        if len(build_dirs) > 1:
            raise Problem("Devices are set up with one build. Give -d once.")
        build = built(build_dirs[0], "flasher_args.json") if build_dirs else None
        factory(
            ports=targets,
            product=need(values.product, "--product"),
            revision=need(values.revision, "--revision"),
            brand_key=need(values.brand_key, "--brand-key"),
            firmware=values.firmware or (str(build) if build else None),
            batch=values.batch,
            out=values.out,
            ca=values.ca,
            time_server=values.time_server or "pool.ntp.org",
        )
    elif command == "provision":
        out = Path(need(values.out, "--out"))
        body = {"csr_pem": Path(need(values.csr, "--csr")).read_text()}
        if values.revision:
            body["revision"] = values.revision
        if values.batch:
            body["batch"] = values.batch
        answer = call("/devices", need(values.product, "--product"), body, CERTIFICATE_KEY)
        (out / "device.pem").write_text(str(answer["certificate_pem"]))
        (out / "platform.pub.pem").write_text(str(answer["platform_key_pem"]))
        (out / "device-id").write_text(str(answer["device_id"]))
        print(f"Device {answer['device_id']}")
    else:
        print(HELP)
        if command != "help":
            raise Problem(f'Unknown command "{command}".')


def run(args: list[str]) -> int:
    """For the command line: prints problems without a stack trace."""
    try:
        main(args)
        return 0
    except Problem as problem:
        print(problem, file=sys.stderr)
        return 1
