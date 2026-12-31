#!/usr/bin/env python3
"""Make signed releases for the NuMC3DS in-game updater.

  make_update.py keygen  --key PATH
      Creates the P-384 signing key (once). Keep PATH offline and backed up, never in a repository. Prints the
      public key for UPDATE_PUBLIC_KEY in update.local.mk.

  make_update.py pubkey  --key PATH
      Prints the public key of an existing signing key.

  make_update.py publish [--build N] [--notes FILE] [--key PATH]
      What make-release.bat runs: a clean build, then a signed release of it with the full zip. Asks for whatever is
      not given.

  make_update.py release --key PATH --tag TAG --build N --notes FILE [--root URL] [--output DIR] [--zip]
      Signs build/out/00040000001B8700 as build N. Writes DIR/TAG/: update-v1.manifest plus one <sha256>.bin per file
      that is not in the channel's latest release. Upload everything in DIR/TAG as the assets of GitHub release TAG and
      mark it as the latest release. The latest release is read from GitHub, so any PC with the key can make the next
      one. A channel without a manifest gets a full release with every file.

The private key is used only through the openssl command line, so it never leaves the key file. Signing needs
openssl (Git for Windows and MSYS2 both have it).
"""
import argparse
import hashlib
import importlib.util
import os
import re
import shutil
import subprocess
import sys
import tempfile
import urllib.error
import urllib.request
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TITLE_ID = "00040000001B8700"
FORMAT = "NUMC3DS_UPDATE_1"
REVISION = "9408"
MANIFEST = "update-v1.manifest"
DEFAULT_KEY = Path.home() / "NuMC3DS-keys" / "update-key.pem"

# limits checked by core/update/update_manifest.cpp
MANIFEST_LIMIT = 96 * 1024
ENTRY_LIMIT = 384
NOTES_LIMIT = 4096
FILE_LIMIT = 128 * 1024 * 1024
SIGNATURE_BYTES = 96
REQUIRED = ("code.ips", "romfs/numc3ds/native.bin")
PATH_CHARS = set("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ-_./")
TAG_CHARS = set("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ-_.")
# DER SubjectPublicKeyInfo header of a P-384 key (id-ecPublicKey, secp384r1), followed by the 97-byte point
SPKI_PREFIX = bytes.fromhex("3076301006072a8648ce3d020106052b81040022036200")


def fail(message):
    sys.exit("error: " + message)


def openssl():
    found = shutil.which("openssl")
    for candidate in (found, r"C:\Program Files\Git\usr\bin\openssl.exe", r"C:\Program Files\Git\mingw64\bin\openssl.exe",
                      r"C:\msys64\ucrt64\bin\openssl.exe", r"C:\msys64\usr\bin\openssl.exe"):
        if candidate and Path(candidate).is_file():
            return candidate
    fail("openssl not found (install Git for Windows or put openssl on PATH)")


def run(*args, data=None):
    result = subprocess.run([openssl(), *args], input=data, capture_output=True)
    if result.returncode:
        fail("openssl " + args[0] + " failed: " + result.stderr.decode(errors="replace").strip())
    return result.stdout


def inside_git_repository(path):
    for parent in [path, *path.parents]:
        if (parent / ".git").exists():
            return parent
    return None


def public_key(key):
    der = run("pkey", "-in", str(key), "-pubout", "-outform", "DER")
    if len(der) != len(SPKI_PREFIX) + 97 or not der.startswith(SPKI_PREFIX):
        fail(str(key) + " is not a P-384 key")
    return der[len(SPKI_PREFIX):]


def show_public_key(point):
    print("Public key (put this in update.local.mk):")
    print()
    print("UPDATE_RELEASE_ROOT := https://github.com/<owner>/<repository>/releases/")
    print("UPDATE_PUBLIC_KEY   := " + point.hex())


def keygen(args):
    key = Path(args.key).resolve()
    if key.exists():
        fail(str(key) + " already exists; refusing to overwrite a signing key")
    repository = inside_git_repository(key.parent)
    if repository:
        fail(str(key) + " is inside the git repository " + str(repository) + "; keep the signing key outside")
    key.parent.mkdir(parents=True, exist_ok=True)
    pem = run("genpkey", "-algorithm", "EC", "-pkeyopt", "ec_paramgen_curve:P-384", "-pkeyopt",
              "ec_param_enc:named_curve")
    descriptor = os.open(key, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    with os.fdopen(descriptor, "wb") as output:
        output.write(pem)
    print("Wrote the signing key to " + str(key))
    print("Back it up offline. Anyone with this file can push code to every player using your channel.")
    print()
    show_public_key(public_key(key))


def der_integer(data, at):
    if data[at] != 0x02:
        fail("unexpected openssl signature encoding")
    length = data[at + 1]
    if length & 0x80:
        fail("unexpected openssl signature encoding")
    value = int.from_bytes(data[at + 2:at + 2 + length], "big")
    return value, at + 2 + length


def raw_signature(der):
    """openssl writes ECDSA-Sig-Value (DER); the client's BearSSL verifier takes r || s, 48 bytes each"""
    if der[0] != 0x30:
        fail("unexpected openssl signature encoding")
    at = 3 if der[1] & 0x80 else 2
    r, at = der_integer(der, at)
    s, at = der_integer(der, at)
    if at != len(der):
        fail("unexpected openssl signature encoding")
    return r.to_bytes(48, "big") + s.to_bytes(48, "big")


def der_signature(raw):
    def integer(value):
        body = value.to_bytes(48, "big").lstrip(b"\0") or b"\0"
        if body[0] & 0x80:
            body = b"\0" + body
        return bytes((0x02, len(body))) + body
    body = integer(int.from_bytes(raw[:48], "big")) + integer(int.from_bytes(raw[48:], "big"))
    return bytes((0x30, len(body))) + body


def sign(key, content):
    with tempfile.TemporaryDirectory() as work:
        message = Path(work) / "manifest"
        message.write_bytes(content)
        signature = raw_signature(run("dgst", "-sha384", "-sign", str(key), str(message)))
    # check it the way the client will: the public key alone, over the same bytes
    verify(public_key(key), content, signature)
    return signature


def verify(point, content, signature):
    with tempfile.TemporaryDirectory() as work:
        message = Path(work) / "manifest"
        message.write_bytes(content)
        public = Path(work) / "public.der"
        public.write_bytes(SPKI_PREFIX + point)
        encoded = Path(work) / "signature.der"
        encoded.write_bytes(der_signature(signature))
        run("dgst", "-sha384", "-verify", str(public), "-keyform", "DER", "-signature", str(encoded), str(message))


def check_path(path):
    allowed = path in ("code.ips", "NUMC3DS-CHANGELOG.txt") or path.startswith(("romfs/", "language-files/"))
    parts = path.split("/")
    if (not allowed or len(path) >= 200 or not set(path) <= PATH_CHARS or any(part in ("", ".", "..") for part in parts)
            or any(part.endswith(".") for part in parts)):
        fail("the updater does not accept the path " + path)


def check_tag(tag):
    if not tag or len(tag) > 64 or tag[0] == "." or not set(tag) <= TAG_CHARS:
        fail("tags may only use letters, digits, - _ . (at most 64, not starting with .)")


def check_notes(notes):
    try:
        text = notes.decode("utf-8")
    except UnicodeDecodeError:
        fail("the notes must be UTF-8")
    if not notes or len(notes) > NOTES_LIMIT:
        fail("the notes must be 1 to %d bytes (UTF-8)" % NOTES_LIMIT)
    for character in text:
        if (ord(character) < 32 and character != "\n") or character == "\u00a7":
            fail("the notes may not contain control characters (except newlines) or the section sign")


def scan(folder, changelog):
    files = {}
    for path in sorted(folder.rglob("*")):
        if path.is_file():
            files[path.relative_to(folder).as_posix()] = path
    if changelog:
        files["NUMC3DS-CHANGELOG.txt"] = Path(changelog)
    for required in REQUIRED:
        if required not in files:
            fail(str(folder) + " has no " + required + "; build first")
    result = {}
    for relative, path in files.items():
        check_path(relative)
        data = path.read_bytes()
        if not data:
            fail(relative + " is empty; GitHub cannot host empty release assets")
        if len(data) > FILE_LIMIT:
            fail(relative + " is larger than the updater accepts")
        result[relative] = {"path": path, "size": len(data), "sha256": hashlib.sha256(data).hexdigest()}
    return result


def compiled_build(folder):
    """BUILD_NUMBER of the last build, when releasing the default build output"""
    header = ROOT / "build" / "gen" / "numc3ds_build.h"
    if folder != (ROOT / "build" / "out" / TITLE_ID).resolve() or not header.is_file():
        return None
    for line in header.read_text("utf-8").splitlines():
        if line.startswith("#define NUMC3DS_BUILD_NUMBER "):
            return int(line.split()[2])
    return None


def channel():
    """release root and public key that builds use, update.local.mk first like in the Makefile"""
    values = {}
    for name in ("Makefile", "update.local.mk"):
        path = ROOT / name
        if path.is_file():
            for variable, value in re.findall(r"^(UPDATE_\w+)\s*[:?]?=\s*(\S+)", path.read_text("utf-8"), re.M):
                values[variable] = value
    return values["UPDATE_RELEASE_ROOT"], bytes.fromhex(values["UPDATE_PUBLIC_KEY"])


def check_key(path):
    key = Path(path).resolve()
    if not key.is_file():
        fail("there is no signing key at " + str(key))
    if public_key(key) != channel()[1]:
        fail(str(key) + " is not the key of this channel; players would reject the update")
    return key


def latest_release(root):
    """what the latest release on GitHub has, None when it has no manifest"""
    url = root + "latest/download/" + MANIFEST
    try:
        with urllib.request.urlopen(url, timeout=60) as response:
            document = response.read()
    except urllib.error.HTTPError as error:
        if error.code == 404:
            return None
        fail("GitHub returned HTTP %d for %s" % (error.code, url))
    except OSError as error:
        fail("could not read %s: %s" % (url, error))
    content = document[:-SIGNATURE_BYTES]
    verify(channel()[1], content, document[-SIGNATURE_BYTES:])
    *header, rest = content.split(b"\n", 7)
    if len(header) != 7 or header[0].decode() != FORMAT:
        fail("the latest release has an unknown manifest format")
    state = {"build": int(header[4]), "published": {}, "files": {}, "removed": {}}
    for line in rest[int(header[6]):].decode().splitlines():
        action, size, sha256, tag, path = line.split("\t")
        state["files" if action == "+" else "removed"][path] = {"size": int(size), "sha256": sha256}
        if action == "+":
            state["published"][sha256] = tag
    return state


def write_zip(files, path):
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as archive:
        for relative, file in files.items():
            archive.write(file["path"], relative)


def release(args):
    key = check_key(args.key)
    tag = args.tag
    check_tag(tag)
    root = args.root or channel()[0]
    state = latest_release(root)
    if state is None:
        print("No earlier update at " + root + ", making a full release.")
        state = {"build": 0, "published": {}, "files": {}, "removed": {}}
    if tag in state["published"].values():
        fail("tag " + tag + " was already released")
    if args.build <= state["build"]:
        fail("build %d is not newer than the last release (%d); players only take higher builds"
             % (args.build, state["build"]))
    built = compiled_build(Path(args.input).resolve())
    if built is not None and built != args.build:
        fail("the build in %s was compiled as build %d, not %d; players would be offered it again after installing"
             % (args.input, built, args.build))
    notes = read_notes(args.notes)

    files = scan(Path(args.input).resolve(), args.changelog)
    published = state["published"]  # sha256 -> tag of the release that has <sha256>.bin
    removed = {path: entry for path, entry in {**state["removed"], **state["files"]}.items() if path not in files}
    upload = {}
    lines = []
    for path, file in files.items():
        if file["sha256"] not in published:
            published[file["sha256"]] = tag
            upload[file["sha256"]] = file["path"]
        lines.append("+\t%d\t%s\t%s\t%s\n" % (file["size"], file["sha256"], published[file["sha256"]], path))
    for path, entry in sorted(removed.items()):
        lines.append("-\t%d\t%s\t\t%s\n" % (entry["size"], entry["sha256"], path))
    if len(lines) > ENTRY_LIMIT:
        fail("%d entries; the updater accepts at most %d" % (len(lines), ENTRY_LIMIT))

    header = "%s\n%s\n%s\n%d\n%d\n%d\n%d\n" % (FORMAT, TITLE_ID, REVISION, args.base_build, args.build, len(lines),
                                             len(notes))
    content = header.encode() + notes + "".join(lines).encode()
    if len(content) + SIGNATURE_BYTES > MANIFEST_LIMIT:
        fail("the manifest is larger than the updater accepts")
    manifest = content + sign(key, content)

    output = Path(args.output).resolve() / tag
    if output.exists():
        fail(str(output) + " already exists; delete it first if that release was never uploaded")
    output.mkdir(parents=True)
    for sha256, path in upload.items():
        shutil.copyfile(path, output / (sha256 + ".bin"))
    if args.zip:
        write_zip(files, output / ("NuMC3DS-" + tag + ".zip"))
    (output / MANIFEST).write_bytes(manifest)

    print("Release %s (build %d): %d files, %d new, %d removed" % (tag, args.build, len(files), len(upload),
                                                                  len(removed)))
    print()
    print("1. Open " + root + "new and enter the new tag " + tag + ".")
    print("2. Attach every file in " + str(output) + " (%d files)." % len(list(output.iterdir())))
    print("3. Publish it as the latest release (not a pre-release).")
    print()
    print("The game looks at the latest release only, so never mark one without " + MANIFEST + " as latest.")


def read_notes(path):
    notes = Path(path).read_bytes().removeprefix(b"\xef\xbb\xbf").replace(b"\r\n", b"\n").rstrip(b"\n")
    check_notes(notes)
    return notes


def check_tools():
    missing = [name for name in ("gcc", "ffmpeg") if not shutil.which(name)]
    missing += [name for name in ("elftools", "numpy") if not importlib.util.find_spec(name)]
    if not Path(r"C:\msys64\opt\devkitpro\devkitARM\bin\arm-none-eabi-g++.exe").is_file():
        missing.append("devkitARM (3ds-dev)")
    if missing:
        fail("missing in MSYS2 (UCRT64): " + ", ".join(missing))
    link = Path(r"C:\dev\numc3ds")
    if link.exists() and link.resolve() != ROOT:
        fail("%s points to %s, not to this folder; delete that link first" % (link, link.resolve()))


def ask_build(last):
    suggestion = last + 1 if last else None
    while True:
        answer = input("Build number%s: " % (" [%d]" % suggestion if suggestion else "")).strip()
        if not answer and suggestion:
            return suggestion
        if answer.isdigit() and int(answer) > last:
            return int(answer)
        print("It has to be a number higher than %d." % last)


def ask_notes():
    path = ROOT / "build" / "releases" / "notes.txt"
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text("", "utf-8")
    print("Write the patch notes in Notepad, save and close it.")
    subprocess.run(["notepad.exe", str(path)])
    input("Press Enter when the notes are saved.")
    return path


def publish(args):
    check_tools()
    check_key(args.key)
    root = channel()[0]
    state = latest_release(root)
    last = state["build"] if state else 0
    print("Channel: " + root)
    print("Latest release: " + ("build %d" % last if state else "none with an update manifest"))
    build = args.build or ask_build(last)
    if build <= last:
        fail("build %d is not newer than the last release (%d)" % (build, last))
    args.build = build
    args.tag = "v%d" % build
    if (Path(args.output) / args.tag).exists():
        fail(str(Path(args.output) / args.tag) + " already exists; delete it first if that release was never uploaded")
    args.notes = Path(args.notes).resolve() if args.notes else ask_notes()
    read_notes(args.notes)
    for target in ("clean", "BUILD_NUMBER=%d" % build):
        if subprocess.run(["cmd", "/c", r".\build-win.bat", target], cwd=ROOT).returncode:
            fail("the build failed")
    release(args)


def main():
    sys.stdout.reconfigure(line_buffering=True)  # keeps the order with the output of the build
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    for name in ("keygen", "pubkey"):
        command = commands.add_parser(name)
        command.add_argument("--key", required=True, help="signing key file (PEM)")
    for name in ("release", "publish"):
        signing = name == "release"
        command = commands.add_parser(name)
        command.add_argument("--key", default=os.environ.get("NUMC3DS_UPDATE_KEY") or str(DEFAULT_KEY),
                             help="signing key file (PEM), default: NUMC3DS_UPDATE_KEY or " + str(DEFAULT_KEY))
        command.add_argument("--build", required=signing, type=int, help="build number")
        command.add_argument("--notes", required=signing, help="UTF-8 text file with the patch notes shown in game")
        command.add_argument("--output", default=str(ROOT / "build" / "releases"), help="folder for the release")
        command.set_defaults(input=str(ROOT / "build" / "out" / TITLE_ID), root=None, base_build=0, changelog=None,
                             zip=True)
        if signing:
            command.add_argument("--tag", required=True, help="GitHub release tag, e.g. v2317")
            command.add_argument("--base-build", type=int, help="only offer to this build (default: any)")
            command.add_argument("--changelog", help="file to install as NUMC3DS-CHANGELOG.txt")
            command.add_argument("--input", help="build output folder")
            command.add_argument("--root", help="release root of another channel with the same key")
            command.add_argument("--zip", action="store_true", default=False, help="also write the full zip")
    args = parser.parse_args()
    if args.command == "keygen":
        keygen(args)
    elif args.command == "pubkey":
        show_public_key(public_key(Path(args.key).resolve()))
    elif args.command == "publish":
        publish(args)
    else:
        release(args)


if __name__ == "__main__":
    main()
