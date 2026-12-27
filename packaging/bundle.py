#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Build, verify and sign a repomem release bundle.

  bundle.py build  [--target linux|macos] [--out DIR]
  bundle.py verify PATH [--manifest FILE] [--ed25519-public FILE --mldsa65-public FILE]
  bundle.py sign   ARCHIVE --ed25519-key FILE --mldsa65-key FILE

`build` compiles the current commit in a temporary directory and writes NAME.tar.gz and NAME.tar.gz.sha256.
The same commit and toolchain give the same bytes, wherever the checkout is.
A signature is a pair, Ed25519 and ML-DSA-65, over the manifest. Both must be valid.
"""
import argparse
import gzip
import hashlib
import io
import os
from pathlib import Path
import platform
import re
import shutil
import stat
import subprocess
import sys
import tarfile
import tempfile
import zlib

ROOT = Path(__file__).resolve().parent.parent
SUFFIX = ".tar.gz"
ALGORITHMS = {"ed25519": "ED25519", "mldsa65": "ML-DSA-65"}
# Limits for reading an archive, far above any bundle: one is about 15 MiB unpacked, in fewer than 40 files.
BLOCK, MOST_BYTES, MOST_FILES = 512, 512 << 20, 1000

# Reasons are checked facts about the source. Remove one only together with a tested build for that system.
UNSUPPORTED = {}
# Taken from the system that runs the bundle. Any other library must be in it, with its license.
SYSTEM_LIBRARIES = {"libsqlite3.so.0", "libcrypto.so.3", "libz.so.1", "libgomp.so.1", "libstdc++.so.6",
                    "libgcc_s.so.1", "libm.so.6", "libc.so.6",
                    "KERNEL32.dll", "USER32.dll", "ADVAPI32.dll", "WS2_32.dll", "CRYPT32.dll", "bcrypt.dll",
                    "SHELL32.dll", "ole32.dll", "OLEAUT32.dll", "COMDLG32.dll", "WINMM.dll", "IMM32.dll",
                    "SETUPAPI.dll", "VERSION.dll", "dbghelp.dll", "ntdll.dll", "RPCRT4.dll", "SHLWAPI.dll",
                    "Secur32.dll", "IPHLPAPI.DLL", "Normaliz.dll", "bcryptprimitives.dll"}
# Library name before ".so" -> the license files that must come with it.
BUNDLED = {
    "libgit2": ["libgit2.COPYING"],
    "libllama": ["llama.cpp.LICENSE"],
    "libggml": ["llama.cpp.LICENSE", "ggml-notices.txt"],
    "libggml-base": ["llama.cpp.LICENSE", "ggml-notices.txt"],
    "libggml-cpu": ["llama.cpp.LICENSE", "ggml-notices.txt"],
    "libtree-sitter": ["tree-sitter.LICENSE", "tree-sitter-unicode.LICENSE"],
    "libboost_json": ["boost.LICENSE"],
}
# On macOS, the libraries that come with it are known by their place, and these must be in the bundle too.
MACOS_SYSTEM = ("/usr/lib/", "/System/Library/")
MACOS_BUNDLED = {
    "libggml-blas": ["llama.cpp.LICENSE", "ggml-notices.txt"],
    "libggml-metal": ["llama.cpp.LICENSE", "ggml-notices.txt"],
    "libboost_container": ["boost.LICENSE"],
    "libcrypto": ["openssl.LICENSE"],
}
TREE_SITTER = ("v0.25.10", "da6fe9beb4f7f67beb75914ca8e0d48ae48d6406")
# Downloaded sources under build-deps/ that are used again when they are there.
SOURCES = ["libgit2", "llama.cpp", "tree-sitter"] + [
    f"grammars/tree-sitter-{name}" for name in ("c", "cpp", "ruby", "javascript", "python")]


class Failure(Exception):
    pass


def sha256(stream):
    digest = hashlib.sha256()
    for block in iter(lambda: stream.read(1 << 20), b""):
        digest.update(block)
    return digest.hexdigest()


def write_new(path, data):
    try:
        with open(path, "xb") as out:
            out.write(data)
    except FileExistsError:
        raise Failure(f"{path} already exists") from None


# --- Archive and manifest ---

def files_in(directory):
    """{relative name: path} of every file. Links and special files are refused, not followed."""
    def stop(error):
        raise error

    found = {}
    for base, folders, names in os.walk(directory, onerror=stop):
        for name in folders + names:
            path = Path(base, name)
            mode = path.lstat().st_mode
            if stat.S_ISREG(mode):
                found[path.relative_to(directory).as_posix()] = path
            elif not stat.S_ISDIR(mode):
                raise Failure(f"{path} is a link or a special file")
    return found


def pack(directory, out, timestamp):
    """Writes the archive and manifest of a directory. Only names, contents and the owner's x bit matter."""
    directory, out = Path(directory), Path(out)
    raw, lines = io.BytesIO(), []
    with tarfile.open(fileobj=raw, mode="w", format=tarfile.USTAR_FORMAT) as tar:
        for name, path in sorted(files_in(directory).items()):
            data = path.read_bytes()
            entry = tarfile.TarInfo(f"{directory.name}/{name}")
            entry.size, entry.mtime = len(data), timestamp
            executable = path.stat().st_mode & stat.S_IXUSR
            if os.name == "nt":
                executable = name.split("/", 1)[0] == "bin"
            entry.mode = 0o755 if executable else 0o644
            tar.addfile(entry, io.BytesIO(data))
            lines.append(f"{hashlib.sha256(data).hexdigest()}  {entry.name}\n")
    packed = io.BytesIO()
    with gzip.GzipFile(filename="", mode="wb", compresslevel=9, fileobj=packed, mtime=0) as stream:
        stream.write(raw.getvalue())
    archive = out / f"{directory.name}{SUFFIX}"
    manifest = f"{hashlib.sha256(packed.getvalue()).hexdigest()}  {archive.name}\n" + "".join(lines)
    read_manifest(manifest.encode())
    write_new(archive, packed.getvalue())
    write_new(f"{archive}.sha256", manifest.encode())
    return archive


def read_manifest(data):
    """(archive name, its hash, {file: hash}). The format is that of sha256sum, with the archive first."""
    entries = []
    try:
        text = data.decode("ascii")
    except UnicodeDecodeError:
        raise Failure("the manifest is malformed") from None
    for line in text.splitlines(keepends=True):
        match = re.fullmatch(r"([0-9a-f]{64})  ([A-Za-z0-9._+-]+(?:/[A-Za-z0-9._+-]+)*)\n", line)
        if not match or {".", ".."} & set(match[2].split("/")):
            raise Failure("the manifest is malformed")
        entries.append((match[2], match[1]))
    names = [name for name, _ in entries[1:]]
    if not names or names != sorted(set(names)) or not entries[0][0].endswith(SUFFIX):
        raise Failure("the manifest is malformed")
    archive, digest = entries[0]
    top = archive[:-len(SUFFIX)] + "/"
    if "/" in archive or not all(name.startswith(top) for name in names):
        raise Failure("the manifest is malformed")
    return archive, digest, dict(entries[1:])


def archived_hashes(stream):
    """{name: hash} of an archive as `pack` writes it: plain files only, each one 512-byte header and its data.

    `tarfile` is not used to read, because it follows what the archive says: a sparse entry of a few bytes can stand
    for terabytes, and a long name is read into memory whatever its size.
    """
    found, left = {}, MOST_BYTES

    def read(size, last=False):
        nonlocal left
        left -= size
        if left < 0:
            raise Failure(f"the archive unpacks to more than {MOST_BYTES} bytes")
        data = tar.read(size)
        if len(data) != size and not last:
            raise Failure("the archive cannot be read: it ends too early")
        return data

    try:
        with gzip.GzipFile(fileobj=stream) as tar:
            while (header := read(BLOCK)) != bytes(BLOCK):
                entry = tarfile.TarInfo.frombuf(header, "utf-8", "strict")
                if entry.type != tarfile.REGTYPE or entry.name in found:
                    raise Failure(f"the archive has a repeated name, a link or a special entry: {entry.name!r}")
                if entry.size < 0 or len(found) == MOST_FILES:
                    raise Failure(f"the archive has more than {MOST_FILES} files or a wrong size")
                digest, rest = hashlib.sha256(), entry.size
                while rest:
                    data = read(min(rest, 1 << 20))
                    digest.update(data)
                    rest -= len(data)
                read(-entry.size % BLOCK)
                found[entry.name] = digest.hexdigest()
            while data := read(1 << 16, last=True):
                if data.strip(b"\0"):
                    raise Failure("the archive has data after its end")
    except (tarfile.TarError, ValueError, EOFError, OSError, zlib.error) as error:
        raise Failure(f"the archive cannot be read: {error}") from None
    return found


def check(path, manifest):
    """Compares an archive, or a directory unpacked from it, with the bytes of its manifest."""
    path = Path(path)
    archive, digest, expected = read_manifest(manifest)
    if path.is_dir():
        top = archive[:-len(SUFFIX)]
        found = {}
        for name, file in files_in(path).items():
            with open(file, "rb") as stream:
                found[f"{top}/{name}"] = sha256(stream)
    else:
        if path.name != archive:
            raise Failure(f"the manifest is for {archive}, not {path.name}")
        with open(path, "rb") as stream:
            # Nothing of an archive that is not the one in the manifest is unpacked.
            if sha256(stream) != digest:
                raise Failure(f"verification failed\n  changed: {archive}")
            stream.seek(0)
            found = archived_hashes(stream)
    problems = [f"missing: {name}" for name in sorted(expected.keys() - found.keys())]
    problems += [f"not in the manifest: {name!r}" for name in sorted(found.keys() - expected.keys())]
    problems += [f"changed: {name}" for name in sorted(expected.keys() & found.keys()) if expected[name] != found[name]]
    if problems:
        raise Failure("\n  ".join(["verification failed", *problems]))
    return len(expected)


# --- Signatures. All cryptography is done by the OpenSSL program. ---

def openssl(program, *args, **options):
    return subprocess.run([program, *map(str, args)], capture_output=True, **options)


def require_algorithms(program):
    """Runs before any key is opened, so that a tool without ML-DSA never makes or accepts half a signature."""
    try:
        listed = openssl(program, "list", "-signature-algorithms").stdout.decode(errors="replace")
    except OSError as error:
        raise Failure(f"cannot run {program}: {error.strerror}") from None
    missing = [name for name in ALGORITHMS.values() if not re.search(rf"(?<![\w-]){name}(?![\w-])", listed)]
    if missing:
        raise Failure(f"{program} does not support {' and '.join(missing)}. OpenSSL 3.5 or later is needed (--openssl). "
                      "Ed25519 alone is never used")


def require_type(program, public, name):
    shown = openssl(program, "pkey", "-pubin", "-in", public, "-text_pub", "-noout")
    first = shown.stdout.splitlines()[0] if shown.stdout else b""
    if shown.returncode or first != f"{ALGORITHMS[name]} Public-Key:".encode():
        raise Failure(f"the {name} key is not an {ALGORITHMS[name]} key, or cannot be read")


def signature_is_valid(program, public, message, signature):
    result = openssl(program, "pkeyutl", "-verify", "-rawin", "-pubin", "-inkey", public, "-in", message,
                     "-sigfile", signature)
    return result.returncode == 0 and b"Signature Verified Successfully" in result.stdout


def signature_files(manifest):
    return {name: Path(f"{manifest}.{name}.sig") for name in ALGORITHMS}


def check_signatures(program, manifest, signatures, publics):
    """`manifest` is bytes, so that what is checked here is what the caller goes on to use."""
    require_algorithms(program)
    with tempfile.TemporaryDirectory(prefix="branchlore-verify-") as folder:
        folder = Path(folder)
        (folder / "manifest").write_bytes(manifest)
        for name in ALGORITHMS:
            for kind, source in (("public", publics[name]), ("sig", signatures[name])):
                try:
                    (folder / f"{name}.{kind}").write_bytes(Path(source).read_bytes())
                except OSError as error:
                    raise Failure(f"cannot read {source}: {error.strerror}. Both signatures are required") from None
            require_type(program, folder / f"{name}.public", name)
            if not signature_is_valid(program, folder / f"{name}.public", folder / "manifest", folder / f"{name}.sig"):
                raise Failure(f"the {ALGORITHMS[name]} signature is not valid. Both signatures are required")


def windows_private_file(path):
    """True when icacls shows no access for anyone other than this user, SYSTEM and Administrators."""
    listed = subprocess.run(["icacls", str(path)], capture_output=True, text=True)
    if listed.returncode:
        return False
    allowed = ("nt authority\\system", "builtin\\administrators", os.environ.get("USERNAME", "").lower(),
               os.environ.get("USERDOMAIN", "").lower() + "\\" + os.environ.get("USERNAME", "").lower())
    prefix = str(path).lower()
    for raw in listed.stdout.splitlines():
        text = raw.strip().lower()
        if not text or text.startswith("successfully"):
            continue
        if text.startswith(prefix):
            text = text[len(prefix):].strip()
        name = text.split(":", 1)[0].strip()
        if name and not any(name == item or name.endswith("\\" + item) for item in allowed if item):
            return False
    return True


def private_key(path):
    """The key's path, or a refusal. The contents are only ever read by OpenSSL."""
    given = Path(os.path.abspath(path))
    try:
        resolved = given.resolve(strict=True)
        mode = resolved.stat().st_mode
    except OSError as error:
        raise Failure(f"cannot read the key {path}: {error.strerror}") from None
    # Not by name: /var is a link on macOS, and its file names ignore case.
    if any(os.path.samefile(folder, ROOT) for folder in [*given.parents, *resolved.parents]):
        raise Failure(f"the key {path} is inside the repository. Keep private keys outside it")
    if not stat.S_ISREG(mode):
        raise Failure(f"the key {path} must be a file that only its owner can access (chmod 600)")
    if os.name == "nt":
        if not windows_private_file(resolved):
            raise Failure(f"the key {path} must be a file that only its owner can access (chmod 600)")
    elif mode & 0o077:
        raise Failure(f"the key {path} must be a file that only its owner can access (chmod 600)")
    return resolved


def sign(program, archive, keys):
    require_algorithms(program)
    keys = {name: private_key(keys[name]) for name in ALGORITHMS}
    manifest = Path(f"{archive}.sha256")
    data = manifest.read_bytes()
    check(archive, data)
    outputs = signature_files(manifest)
    for path in outputs.values():
        if path.exists():
            raise Failure(f"{path} already exists")
    with tempfile.TemporaryDirectory(prefix="branchlore-sign-") as folder:
        folder = Path(folder)
        (folder / "manifest").write_bytes(data)
        publics, signatures = {}, {}
        for name, key in keys.items():
            publics[name], signatures[name] = folder / f"{name}.public", folder / f"{name}.sig"
            public = openssl(program, "pkey", "-in", key, "-pubout")
            if public.returncode:
                raise Failure(f"OpenSSL cannot read the {name} key")
            publics[name].write_bytes(public.stdout)
            require_type(program, publics[name], name)
            if openssl(program, "pkeyutl", "-sign", "-rawin", "-inkey", key, "-in", folder / "manifest",
                       "-out", signatures[name]).returncode:
                raise Failure(f"OpenSSL cannot sign with the {name} key")
        check_signatures(program, data, signatures, publics)
        written = []
        try:
            for name, path in outputs.items():
                write_new(path, signatures[name].read_bytes())
                written.append(path)
        except (Failure, OSError):
            for path in written:
                path.unlink()
            raise
    return list(outputs.values())


# --- Build ---

def host():
    return {"Linux": "linux", "Darwin": "macos", "Windows": "windows"}.get(platform.system(), platform.system())


def require_target(target):
    if target in UNSUPPORTED:
        raise Failure(f"no bundle for {target}: {UNSUPPORTED[target]}")
    if target != host():
        raise Failure(f"a {target} bundle can only be built on {target}, not on {host()}")
    if target == "windows":
        raise Failure(
            "no Windows bundle yet: cmake/build-local-libs.sh and cmake/build-local-grammars.sh "
            "need a POSIX shell with make, uname, cut and Unix library layouts; tree-sitter is "
            "built with make; llama.cpp is installed with a Unix RPATH. dumpbin, Git bash and a "
            "vcpkg prefix would also be required")


def run(*command, cwd=None, env=None, quiet=True):
    """Output of a build step. On failure, the end of what it printed."""
    result = subprocess.run([str(part) for part in command], cwd=cwd, env=env, text=True, errors="replace",
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT if quiet else None)
    if result.returncode:
        raise Failure(f"{Path(str(command[0])).name} failed:\n" + "\n".join(result.stdout.splitlines()[-25:]))
    return result.stdout


def git(*args, cwd=ROOT):
    return run("git", "-C", cwd, *args, quiet=False).strip()


def build_environment(source):
    """A fixed locale, and compiler flags that keep the build directory and the time out of the results.

    SOURCE_DATE_EPOCH is left unset because it makes llama.cpp's build drop AVX2 without a message.
    """
    env = {name: value for name, value in os.environ.items()
           if name in ("PATH", "HOME", "CC", "CXX", "AR", "TMPDIR", "http_proxy", "https_proxy", "no_proxy")}
    same = f"-ffile-prefix-map={source}=. -Werror=date-time"
    prefix = source / "build-deps/tree-sitter-prefix/lib/pkgconfig"
    if host() == "macos":
        # Grammar archives are hashed into the program, and Apple's ar puts the time in them.
        env["ZERO_AR_DATE"] = "1"
    return dict(env, LC_ALL="C", TZ="UTC", CFLAGS=same, CXXFLAGS=same, GRAMMAR_CFLAGS=same, PKG_CONFIG_PATH=str(prefix),
                PYTHONDONTWRITEBYTECODE="1", GIT_TERMINAL_PROMPT="0")


def prepare(source):
    """Exports the commit, not the working tree, and copies sources that an earlier setup downloaded."""
    source.mkdir()
    exported = subprocess.run(["git", "-C", ROOT, "archive", "--format=tar", "HEAD"], check=True, stdout=subprocess.PIPE)
    subprocess.run(["tar", "-xf", "-", "-C", source], input=exported.stdout, check=True)
    for name in SOURCES:
        have = ROOT / "build-deps" / name
        if have.is_dir():
            (source / "build-deps" / name).parent.mkdir(parents=True, exist_ok=True)
            run("git", "clone", "-q", "--no-local", f"file://{have}", source / "build-deps" / name)


def build_tree_sitter(source, env, jobs):
    tag, commit = TREE_SITTER
    code = source / "build-deps/tree-sitter"
    if not code.is_dir():
        run("git", "-c", "advice.detachedHead=false", "clone", "-q", "--depth", "1", "--branch", tag,
            "https://github.com/tree-sitter/tree-sitter.git", code)
    if git("rev-parse", "HEAD", cwd=code) != commit or git("status", "--porcelain", cwd=code):
        raise Failure(f"unexpected source revision or local changes in {code.name}")
    # On macOS the library's own name is a whole path, here that of the temporary directory.
    name = f"libtree-sitter.{'.'.join(tag[1:].split('.')[:2])}.dylib"
    options = [f"LINKSHARED=-dynamiclib -Wl,-install_name,@rpath/{name}"] if host() == "macos" else []
    run("make", "-C", code, f"-j{jobs}", "install", f"PREFIX={source}/build-deps/tree-sitter-prefix", *options,
        env=dict(env, CFLAGS="-O3 " + env["CFLAGS"]))


def load_commands(file, env):
    """(libraries, runtime paths) that a macOS program or library names."""
    text = run("otool", "-l", file, env=env)
    return (re.findall(r"cmd LC_(?!ID_)\w*DYLIB\n.*\n +name (.+) \(offset \d+\)", text),
            re.findall(r"cmd LC_RPATH\n.*\n +path (.+) \(offset \d+\)", text))


def macos_libraries(binary, env, folders):
    """Like ldd, which macOS does not have. Libraries of macOS itself are named by their whole path."""
    def place(path, file):
        return Path(path.replace("@loader_path", str(file.parent)).replace("@executable_path", str(binary.parent)))

    found, files = {}, [binary]
    program = [place(path, binary) for path in load_commands(binary, env)[1]]
    for file in files:
        loads, paths = load_commands(file, env)
        for load in loads:
            if load.startswith(MACOS_SYSTEM):
                found[load] = load
                continue
            name = load.split("/")[-1]
            places = [place(load, file)]
            if load.startswith("@rpath/"):
                places = [path / load[len("@rpath/"):]
                          for path in [*(place(path, file) for path in paths), *program, *map(Path, folders)]]
            path = next((path.resolve() for path in places if path.is_file()), "missing")
            if found.setdefault(name, str(path)) != str(path):
                raise Failure(f"{name} is loaded from two places: {found[name]} and {path}")
            if path != "missing" and path not in files:
                files.append(path)
    return found


def windows_libraries(binary, env, folders):
    """{name: path} of DLLs named by a PE file, searched next to it and in `folders`."""
    dumpbin = shutil.which("dumpbin") or shutil.which("llvm-objdump")
    if not dumpbin:
        raise Failure("dumpbin is needed to list the DLLs of a Windows bundle")
    text = run(dumpbin, "/DEPENDENTS", binary, env=env)
    names = re.findall(r"^\s+(\S+\.dll)\s*$", text, re.I | re.M)
    search = [Path(binary).parent, *map(Path, folders), *[Path(part) for part in env.get("PATH", "").split(os.pathsep) if part]]
    found = {}
    for name in names:
        path = next((folder / name for folder in search if (folder / name).is_file()), "missing")
        found[name] = str(path)
    return found


def linked_libraries(binary, env, folders=()):
    """{name: path} for each library the loader finds, except the loader itself."""
    if host() == "macos":
        return macos_libraries(Path(binary).resolve(), env, folders)
    if host() == "windows":
        return windows_libraries(binary, env, folders)
    if folders:
        env = dict(env, LD_LIBRARY_PATH=":".join(map(str, folders)))
    found = {}
    for line in run("ldd", binary, env=env).splitlines():
        match = re.fullmatch(r"\s*(\S+) => (\S+)(?: \(0x[0-9a-f]+\))?", line.replace("not found", "missing"))
        if match:
            found[match[1]] = match[2]
    return found


def is_system(name):
    if host() == "windows":
        return name.lower() in {item.lower() for item in SYSTEM_LIBRARIES} or name.lower().startswith("api-ms-")
    return name in SYSTEM_LIBRARIES or host() == "macos" and name.startswith(MACOS_SYSTEM)


def make_relative(bundle, env):
    """Makes macOS files load each other from the bundle. The edit breaks their signature, and without one they do
    not start on arm64, so each gets a new ad hoc one. That needs no key and says nothing about who made it."""
    for file in [bundle / "bin/repomem", *sorted((bundle / "lib").iterdir())]:
        edits = ["-id", f"@rpath/{file.name}"] if file.parent.name == "lib" else []
        for load in load_commands(file, env)[0]:
            if not load.startswith(("@", *MACOS_SYSTEM)):
                edits += ["-change", load, f"@rpath/{Path(load).name}"]
        if edits:
            run("install_name_tool", *edits, file, env=env)
        run("codesign", "--force", "--sign", "-", file, env=env)


def collect(source, build, bundle, env):
    """Installs the binary, its libraries and every license into the bundle."""
    deps = source / "build-deps"
    install = ["cmake", "--install", build, "--prefix", bundle]
    if host() == "windows":
        install += ["--config", "Release"]
    run(*install, env=env)
    binary = bundle / ("bin/repomem.exe" if host() == "windows" else "bin/repomem")
    search = [deps / part / folder for part in ("git", "llama", "tree-sitter-prefix") for folder in ("lib", "bin")]
    libraries = linked_libraries(binary, env, search)
    bundled = BUNDLED | MACOS_BUNDLED if host() == "macos" else BUNDLED
    if host() == "windows":
        bundled = {
            "sqlite3": ["boost.LICENSE"],
            "git2": ["libgit2.COPYING"],
            "libgit2": ["libgit2.COPYING"],
            "llama": ["llama.cpp.LICENSE"],
            "ggml": ["llama.cpp.LICENSE", "ggml-notices.txt"],
            "ggml-base": ["llama.cpp.LICENSE", "ggml-notices.txt"],
            "ggml-cpu": ["llama.cpp.LICENSE", "ggml-notices.txt"],
            "tree-sitter": ["tree-sitter.LICENSE", "tree-sitter-unicode.LICENSE"],
            "libcrypto-3-x64": ["boost.LICENSE"],
            "libssl-3-x64": ["boost.LICENSE"],
        }
    destination = bundle / ("bin" if host() == "windows" else "lib")
    destination.mkdir(exist_ok=True)
    needed = set()
    def kind_of(name):
        if host() == "windows":
            return Path(name).stem.lower()
        return name.split("." if host() == "macos" else ".so")[0]
    kinds = {name: kind_of(name) for name in libraries if not is_system(name)}
    for name, kind in kinds.items():
        path = libraries[name]
        if kind not in bundled or path == "missing":
            raise Failure(f"the binary needs {name}, which is neither a known system library nor one with a license here")
        shutil.copyfile(path, destination / name)
        needed |= set(bundled[kind])
    absent = bundled.keys() - kinds.values()
    if absent:
        raise Failure(f"the binary was built without {', '.join(sorted(absent))}")
    if host() == "macos":
        make_relative(bundle, env)
    shutil.copyfile(source / "LICENSE", bundle / "LICENSE")
    licenses = bundle / "licenses"
    shutil.copytree(source / "packaging/licenses", licenses)
    for name, path in {"libgit2.COPYING": "libgit2/COPYING", "llama.cpp.LICENSE": "llama.cpp/LICENSE",
                       "tree-sitter.LICENSE": "tree-sitter/LICENSE",
                       "tree-sitter-unicode.LICENSE": "tree-sitter/lib/src/unicode/LICENSE"}.items():
        shutil.copyfile(deps / path, licenses / name)
    if host() == "macos":
        crypto = next(Path(libraries[name]) for name, kind in kinds.items() if kind == "libcrypto")
        shutil.copyfile(crypto.parent.parent / "LICENSE.txt", licenses / "openssl.LICENSE")
    grammars = sorted((deps / "grammars").glob("*.LICENSE"))
    if len(grammars) != 5:
        raise Failure("a grammar license is missing")
    for path in grammars:
        shutil.copyfile(path, licenses / path.name)
    if not all((licenses / name).is_file() for name in needed):
        raise Failure("a library license is missing")
    return sorted(Path(name).name for name in libraries if is_system(name)), grammars


def macos_facts(bundle, build, env):
    """(Boost version, OpenSSL version, oldest macOS that every file in the bundle allows)"""
    cache = (build / "CMakeCache.txt").read_text()
    boost = re.search(r"^Boost_DIR:PATH=.*/Boost-([\d.]+)$", cache, re.M)
    include = re.search(r"^OPENSSL_INCLUDE_DIR:PATH=(.+)$", cache, re.M)
    header = Path(include[1], "openssl/opensslv.h").read_text() if include else ""
    crypto = re.search(r'define OPENSSL_VERSION_STR "([\w.-]+)"', header)
    oldest = [re.search(r"cmd LC_BUILD_VERSION\n(?:.*\n){2} +minos ([\d.]+)", run("otool", "-l", file, env=env))
              for file in [bundle / "bin/repomem", *(bundle / "lib").iterdir()]]
    if not (boost and crypto and all(oldest)):
        raise Failure("cannot tell the version of Boost, of OpenSSL or of the macOS that the bundle needs")
    return boost[1], crypto[1], max((found[1] for found in oldest), key=lambda text: [*map(int, text.split("."))])


def describe(bundle, source, build, env, system, grammars):
    def first(*command):
        return run(*command, env=env).splitlines()[0]

    def revision(name):
        return git("rev-parse", "HEAD", cwd=source / "build-deps" / name)

    if host() == "macos":
        boost, crypto, oldest = macos_facts(bundle, build, env)
        boost += f", from the build system\n  OpenSSL {crypto}"
        linker = f"{first('ld', '-v')}\n  macOS SDK {first('xcrun', '--show-sdk-version')}"
        system = [f"macOS {oldest} or later on {platform.machine()}, with {system[0]}", *system[1:]]
        variable, checker = "DYLD_LIBRARY_PATH", "shasum -a 256"
    elif host() == "windows":
        boost = "from the build system"
        linker, variable, checker = first("link"), "PATH", "certutil -hashfile"
    else:
        boost = next((bundle / "lib").glob("libboost_json.so.*")).name.split(".so.")[1]
        linker, variable, checker = first("ld", "--version"), "LD_LIBRARY_PATH", "sha256sum"
    commit = git("rev-parse", "HEAD")
    text = f"""BranchLore repomem
Source      : https://github.com/Springerstine/BranchLore, commit {commit}
License     : GPL-3.0-or-later (LICENSE). Libraries keep their own licenses (licenses/).
Build       : Release, llama.cpp on, Tree-sitter on, GPU layers 0, {host()} {platform.machine()}
Rebuild     : python3 packaging/bundle.py build, at that commit

TOOLCHAIN
  {first(env.get("CC", "cl" if host() == "windows" else "cc"), "--version") if host() != "windows" else first("cl")}
  {first(env.get("CXX", "cl" if host() == "windows" else "c++"), "--version") if host() != "windows" else first("cl")}
  {linker}
  {first("cmake", "--version")}
  Python {platform.python_version()}, zlib {zlib.ZLIB_RUNTIME_VERSION} (packing)

LIBRARIES IN lib/
  libgit2 {revision("libgit2")}
  llama.cpp {revision("llama.cpp")}
  tree-sitter {TREE_SITTER[0]} {TREE_SITTER[1]}
  Boost.JSON {boost}, from the build system

GRAMMARS IN THE BINARY
  {", ".join(path.name[:-len(".LICENSE")] for path in grammars)}

NEEDED FROM THE SYSTEM
  {", ".join(system)}
  On x86_64, embeddings also need a processor with AVX2, FMA, F16C and BMI2.

RUN
  Keep bin/ and lib/ together, and replace both when upgrading. {variable} is not needed.
  bin/repomem context --root REPO --state-dir PRIVATE_DIR --task "QUERY" --compact

CHECK
  packaging/bundle.py verify {bundle.name}{SUFFIX}
  or, after unpacking next to it: {checker} -c {bundle.name}{SUFFIX}.sha256
"""
    (bundle / "BUILD.txt").write_text(text, encoding="ascii")


def unpack(archive, folder):
    with tarfile.open(archive) as tar:
        tar.extractall(folder, **({"filter": "data"} if hasattr(tarfile, "data_filter") else {}))


def try_out(archive, folder):
    """Runs the packed binary, with the build's own libraries out of reach."""
    unpack(archive, folder)
    binary = folder / archive.name[:-len(SUFFIX)] / ("bin/repomem.exe" if host() == "windows" else "bin/repomem")
    libraries = linked_libraries(binary, {"PATH": os.environ["PATH"]})
    libdir = binary.parent if host() == "windows" else binary.parent.parent / "lib"
    stray = [name for name, path in libraries.items()
             if not is_system(name) and Path(path).parent.resolve() != libdir.resolve()]
    if stray or "missing" in libraries.values():
        raise Failure(f"the unpacked binary does not find its own libraries: {', '.join(stray)}")
    code = folder / "code"
    code.mkdir()
    (code / "door.py").write_text("def open_door():\n    return 1\n")
    answer = run(binary, "context", "--root", code, "--state-dir", folder / "state", "--task", "open_door",
                 "--view", "explain", "--budget-bytes", "8192", env={})
    if "door.py" not in answer or '"parsed":1' not in answer:
        raise Failure("the unpacked binary does not answer a query with parsed code")


def build_bundle(target, out, jobs):
    require_target(target)
    out = Path(out).absolute()
    if git("status", "--porcelain"):
        raise Failure("the working tree has changes. Commit them first, a bundle is made from a commit")
    name = f"repomem-{git('rev-parse', 'HEAD')[:12]}-{target}-{platform.machine()}"
    if (out / f"{name}{SUFFIX}").exists():
        raise Failure(f"{out / name}{SUFFIX} already exists")
    if hasattr(os, "umask"):
        os.umask(0o022)
    with tempfile.TemporaryDirectory(prefix="branchlore-bundle-") as folder:
        folder = Path(folder).resolve()
        allowed = r"[\w/.+-:\\]+" if host() == "windows" else r"[\w/.+-]+"
        if not re.fullmatch(allowed, str(folder)):
            raise Failure(f"the temporary directory {folder} has a space or special character. Set TMPDIR to another")
        source, bundle, build = folder / "source", folder / name, folder / "source/build"
        env = build_environment(source)
        print("preparing sources", file=sys.stderr)
        prepare(source)
        print("building libraries", file=sys.stderr)
        run(shutil.which("sh") or r"C:\Program Files\Git\bin\bash.exe", "cmake/build-local-libs.sh", cwd=source, env=env)
        cache = (source / "build-deps/llama-build/CMakeCache.txt").read_text()
        if platform.machine() == "x86_64" and "GGML_AVX2:BOOL=ON" not in cache:
            raise Failure("llama.cpp was built without AVX2, which makes embeddings much slower")
        build_tree_sitter(source, env, jobs)
        run(shutil.which("sh") or r"C:\Program Files\Git\bin\bash.exe", "cmake/build-local-grammars.sh", cwd=source, env=env)
        print("building repomem", file=sys.stderr)
        cmake = ["cmake", "-S", source, "-B", build, "-DCMAKE_BUILD_TYPE=Release", "-DBUILD_TESTING=OFF",
                 "-DBRANCHLORE_LLAMA=ON", "-DBRANCHLORE_TREE_SITTER=ON", "-DBRANCHLORE_BUNDLE=ON"]
        if host() == "windows" and os.environ.get("CMAKE_TOOLCHAIN_FILE"):
            cmake += [f"-DCMAKE_TOOLCHAIN_FILE={os.environ['CMAKE_TOOLCHAIN_FILE']}"]
        run(*cmake, env=env)
        build_cmd = ["cmake", "--build", build, "--parallel", str(jobs)]
        if host() == "windows":
            build_cmd += ["--config", "Release"]
        run(*build_cmd, env=env)
        system, grammars = collect(source, build, bundle, env)
        describe(bundle, source, build, env, system, grammars)
        if any(str(folder).encode() in path.read_bytes() for path in files_in(bundle).values()):
            raise Failure("the build directory is in the results, so they would not be reproducible")
        (folder / "out").mkdir()
        archive = pack(bundle, folder / "out", int(git("show", "-s", "--format=%ct", "HEAD")))
        check(archive, Path(f"{archive}.sha256").read_bytes())
        shutil.rmtree(source)
        (folder / "try").mkdir()
        try_out(archive, folder / "try")
        out.mkdir(parents=True, exist_ok=True)
        for path in (archive, Path(f"{archive}.sha256")):
            write_new(out / path.name, path.read_bytes())
    return out / archive.name


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    build = commands.add_parser("build", help="build the current commit into an archive and a manifest")
    build.add_argument("--target", choices=("linux", "macos", "windows"), default=host())
    build.add_argument("--out", default=ROOT / "build-bundle", help="output directory (default: build-bundle/)")
    build.add_argument("--jobs", type=int, default=os.cpu_count() or 1)
    verify = commands.add_parser("verify", help="compare an archive or an unpacked directory with its manifest")
    verify.add_argument("path")
    verify.add_argument("--manifest", help="default: PATH.sha256")
    signer = commands.add_parser("sign", help="sign the manifest with both keys")
    signer.add_argument("archive")
    for name in ALGORITHMS:
        verify.add_argument(f"--{name}-public", metavar="FILE", help=f"trusted {ALGORITHMS[name]} public key (PEM)")
        signer.add_argument(f"--{name}-key", metavar="FILE", required=True,
                            help=f"{ALGORITHMS[name]} private key (PEM), outside the repository")
    for command in (verify, signer):
        command.add_argument("--openssl", default="openssl", help="OpenSSL program, 3.5 or later")
    args = parser.parse_args()
    try:
        if args.command == "build":
            archive = build_bundle(args.target, args.out, args.jobs)
            with open(archive, "rb") as stream:
                print(f"{sha256(stream)}  {archive}")
        elif args.command == "sign":
            for path in sign(args.openssl, args.archive, {name: getattr(args, f"{name}_key") for name in ALGORITHMS}):
                print(path)
        else:
            publics = {name: getattr(args, f"{name}_public") for name in ALGORITHMS}
            if any(publics.values()) and not all(publics.values()):
                raise Failure("give both public keys. One signature alone is never accepted")
            manifest = Path(args.manifest or f"{args.path}.sha256")
            data = manifest.read_bytes()
            if all(publics.values()):
                check_signatures(args.openssl, data, signature_files(manifest), publics)
            count = check(args.path, data)
            signed = "both signatures are valid" if all(publics.values()) else "signatures were NOT checked"
            print(f"ok: {count} files match {manifest.name}; {signed}")
    except (Failure, OSError, subprocess.CalledProcessError) as error:
        print(f"bundle.py: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
