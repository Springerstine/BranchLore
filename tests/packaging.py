"""Tests of packaging/bundle.py. They need no network and make their own throwaway keys.

BRANCHLORE_OPENSSL names an OpenSSL 3.5+ program for the signature tests, if the one on PATH is older.
BRANCHLORE_BUNDLE_BUILDS=1 also makes two real bundles of the current commit, which takes minutes.
"""
import gzip
import hashlib
import importlib.util
import io
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import tempfile
import time
import unittest

ROOT = Path(__file__).resolve().parent.parent
SCRIPT = ROOT / "packaging/bundle.py"
OPENSSL = os.environ.get("BRANCHLORE_OPENSSL", "openssl")
sys.dont_write_bytecode = True
spec = importlib.util.spec_from_file_location("bundle", SCRIPT)
bundle = importlib.util.module_from_spec(spec)
spec.loader.exec_module(bundle)

try:
    bundle.require_algorithms(OPENSSL)
    NO_ML_DSA = ""
except bundle.Failure as error:
    NO_ML_DSA = str(error)


def script(*args, **options):
    return subprocess.run([sys.executable, "-B", SCRIPT, *map(str, args)], capture_output=True, text=True, **options)


class Case(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dir = Path(tmp.name)

    def tree(self, parent, names=("bin/repomem", "lib/a.so.1", "LICENSE")):
        top = self.dir / parent / "repomem-1-linux-x86_64"
        for name in names:
            path = top / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(f"contents of {name}\n")
            path.chmod(0o755 if name.startswith("bin/") else 0o644)
        return top

    def packed(self, parent="one"):
        return bundle.pack(self.tree(parent), self.dir / parent, 1700000000)

    def refused(self, message, *args, **options):
        result = script(*args, **options)
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn(message, result.stderr)
        self.assertEqual(result.stdout, "")
        self.assertNotIn("Traceback", result.stderr)
        return result.stderr


class Archive(Case):
    def test_same_files_give_the_same_bytes(self):
        names = ("bin/repomem", "lib/a.so.1", "LICENSE", "zz.txt")
        first = bundle.pack(self.tree("one", names), self.dir / "one", 1700000000)
        # Another place, order of creation, time, group and other permissions.
        other = self.tree("two", names[::-1])
        for path in other.rglob("*"):
            path.chmod(0o700 if path.is_dir() or path.parent.name == "bin" else 0o600)
            os.utime(path, (1, 1))
        second = bundle.pack(other, self.dir / "two", 1700000000)
        self.assertEqual(first.read_bytes(), second.read_bytes())
        self.assertEqual(Path(f"{first}.sha256").read_bytes(), Path(f"{second}.sha256").read_bytes())
        with tarfile.open(first) as tar:
            entries = tar.getmembers()
        self.assertEqual([entry.name.split("/", 1)[1] for entry in entries], sorted(names))
        self.assertEqual([entry.mode for entry in entries], [0o644, 0o755, 0o644, 0o644])
        self.assertEqual({(e.mtime, e.uid, e.gid, e.uname, e.gname) for e in entries}, {(1700000000, 0, 0, "", "")})
        self.assertEqual(first.read_bytes()[4:8], bytes(4))

    def test_verify_accepts_the_archive_and_the_unpacked_files(self):
        archive = self.packed()
        result = script("verify", archive)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("3 files match", result.stdout)
        self.assertIn("signatures were NOT checked", result.stdout)
        out = self.dir / "out"
        out.mkdir()
        shutil.copy(archive, out)
        bundle.unpack(archive, out)
        self.assertEqual(script("verify", out / "repomem-1-linux-x86_64", "--manifest", f"{archive}.sha256").returncode, 0)
        if shutil.which("sha256sum"):
            subprocess.run(["sha256sum", "-c", "--strict", "--quiet", f"{archive}.sha256"], cwd=out, check=True)

    def test_verify_refuses_changes_to_unpacked_files(self):
        archive = self.packed()
        cases = {
            "missing: repomem-1-linux-x86_64/LICENSE": lambda top: (top / "LICENSE").unlink(),
            "not in the manifest: 'repomem-1-linux-x86_64/lib/b.so'": lambda top: (top / "lib/b.so").write_text("x"),
            "changed: repomem-1-linux-x86_64/bin/repomem": lambda top: (top / "bin/repomem").write_text("x"),
            "is a link or a special file": lambda top: (top / "more").symlink_to("/etc"),
        }
        for number, (message, change) in enumerate(cases.items()):
            with self.subTest(message):
                top = self.tree(f"changed{number}")
                change(top)
                self.refused(message, "verify", top, "--manifest", f"{archive}.sha256")

    def test_verify_refuses_a_changed_archive(self):
        archive = self.packed()
        manifest = Path(f"{archive}.sha256").read_bytes()
        good = archive.read_bytes()
        for at in range(len(good)):
            archive.write_bytes(good[:at] + bytes([good[at] ^ 1]) + good[at + 1:])
            with self.assertRaises(bundle.Failure, msg=at):
                bundle.check(archive, manifest)
        for changed in (good + b"\0", good + good, good[:-1], b""):
            archive.write_bytes(changed)
            with self.assertRaises(bundle.Failure):
                bundle.check(archive, manifest)
        archive.write_bytes(good)
        renamed = archive.with_name("repomem-2-linux-x86_64.tar.gz")
        archive.rename(renamed)
        self.refused("the manifest is for repomem-1", "verify", renamed, "--manifest", f"{archive}.sha256")

    def test_verify_compares_every_file_even_if_the_archive_hash_was_replaced(self):
        archive = self.packed()
        lines = Path(f"{archive}.sha256").read_text().splitlines(keepends=True)
        top = "repomem-1-linux-x86_64"

        def entry(name, data=b"", kind=tarfile.REGTYPE):
            info = tarfile.TarInfo(name)
            info.size, info.type, info.linkname = len(data), kind, "/etc/passwd" if kind != tarfile.REGTYPE else ""
            return info, data

        same = [entry(f"{top}/{name}", f"contents of {name}\n".encode()) for name in ("LICENSE", "bin/repomem", "lib/a.so.1")]
        cases = {
            "missing: ": same[:2],
            "not in the manifest: ": same + [entry("../../etc/cron.d/x", b"x")],
            "changed: ": same[:2] + [entry(f"{top}/lib/a.so.1", b"x")],
            "a repeated name": same + same[:1],
            "a link": same + [entry(f"{top}/link", kind=tarfile.SYMTYPE)],
        }
        for message, entries in cases.items():
            with self.subTest(message):
                raw = io.BytesIO()
                with tarfile.open(fileobj=raw, mode="w") as tar:
                    for info, data in entries:
                        tar.addfile(info, io.BytesIO(data))
                archive.write_bytes(gzip.compress(raw.getvalue()))
                digest = hashlib.sha256(archive.read_bytes()).hexdigest()
                Path(f"{archive}.sha256").write_bytes((f"{digest}  {archive.name}\n" + "".join(lines[1:])).encode())
                self.refused(message, "verify", archive)

    def test_a_hostile_archive_is_refused_at_once(self):
        archive = self.packed()
        good, manifest = archive.read_bytes(), Path(f"{archive}.sha256")
        lines = manifest.read_text().splitlines(keepends=True)
        top = "repomem-1-linux-x86_64"

        def header(kind, size, name=f"{top}/a", magic=b"ustar\x0000"):
            block = bytearray(512)
            block[:len(name)], block[100:108], block[156:157] = name.encode(), b"0000644\0", kind
            block[124:136], block[136:148] = tarfile.itn(size, 12, tarfile.GNU_FORMAT), b"00000000000\0"
            block[257:265] = magic
            if kind == b"S":
                block[483:495] = tarfile.itn(1 << 40, 12, tarfile.GNU_FORMAT)
            block[148:156] = b" " * 8
            block[148:156] = b"%06o\0 " % sum(block)
            return bytes(block)
        end = bytes(1024)
        zeros = gzip.compress(bytes(1 << 24)) * 64       # 1 GiB in 64 gzip members.
        cases = {
            "special entry": [gzip.compress(header(b"S", 0, magic=b"ustar  \0") + end), gzip.compress(header(b"x", 1 << 31) + end),
                              gzip.compress(header(b"L", 1 << 31, magic=b"ustar  \0") + end), gzip.compress(header(b"g", 1 << 31) + end),
                              gzip.compress(header(b"3", 0) + end)],
            "unpacks to more than": [gzip.compress(header(b"0", 1 << 40)) + zeros, gzip.compress(end) + zeros,
                                     gzip.compress(header(b"0", (1 << 30) - 512)) + zeros],
            "more than 1000 files": [gzip.compress(b"".join(header(b"0", 0, f"{top}/{i}") for i in range(1001)) + end),
                                     gzip.compress(header(b"0", -512) + end)],
            "ends too early": [gzip.compress(header(b"0", 1 << 28)), gzip.compress(b""), gzip.compress(bytes(100))],
            "data after its end": [gzip.compress(gzip.decompress(good) + b"more")],
            "cannot be read": [b"not gzip", gzip.compress(b"x" * 512), good[:-9]],
        }
        for message, archives in cases.items():
            for number, data in enumerate(archives):
                for right in (True, False):
                    with self.subTest(message, number=number, right_hash=right):
                        archive.write_bytes(data)
                        digest = hashlib.sha256(data).hexdigest() if right else "0" * 64
                        manifest.write_bytes((f"{digest}  {archive.name}\n" + "".join(lines[1:])).encode())
                        begin = time.monotonic()
                        self.refused(message if right else f"changed: {archive.name}", "verify", archive)
                        self.assertLess(time.monotonic() - begin, 20 if right else 5)

    def test_malformed_manifests(self):
        archive = self.packed()
        lines = Path(f"{archive}.sha256").read_text().splitlines(keepends=True)
        first = lines[0]
        for text in ("", first, "".join(lines[1:]), "".join(lines) + "\n", "".join(lines)[:-1],
                     "".join([first, *lines[:0:-1]]), "".join(lines + lines[-1:]), "".join(lines).upper(),
                     "".join(lines).replace("bin/repomem", "../repomem"), "".join(lines).replace("  ", " *"),
                     "".join(lines).replace("bin/repomem", "/bin"), "".join(lines).replace("\n", "\r\n"),
                     first + "0" * 64 + "  elsewhere/file\n"):
            with self.subTest(text[-90:]), self.assertRaisesRegex(bundle.Failure, "malformed"):
                bundle.read_manifest(text.encode())
        with self.assertRaisesRegex(bundle.Failure, "malformed"):
            bundle.read_manifest("".join(lines).replace("LICENSE", "L\u0130CENSE").encode())

    def test_pack_refuses_links_and_existing_files(self):
        archive = self.packed()
        with self.assertRaisesRegex(bundle.Failure, "already exists"):
            bundle.pack(self.tree("one"), self.dir / "one", 0)
        self.assertEqual(script("verify", archive).returncode, 0)
        top = self.tree("three")
        (top / "lib/link.so").symlink_to("a.so.1")
        with self.assertRaisesRegex(bundle.Failure, "link"):
            bundle.pack(top, self.dir / "three", 0)


class Targets(Case):
    def test_unsupported_targets_say_why(self):
        for target in {"linux", "macos", "windows"} - {bundle.host()}:
            self.refused(f"a {target} bundle can only be built on {target}", "build", "--target", target,
                         "--out", self.dir / "out")
        self.assertFalse((self.dir / "out").exists())


@unittest.skipUnless(bundle.host() == "macos", "macOS only")
class MacLibraries(Case):
    def compiled(self, name, code, *options):
        (self.dir / "code.c").write_text(code)
        subprocess.run(["cc", self.dir / "code.c", "-o", self.dir / name, *map(str, options)], check=True)
        return self.dir / name

    def test_libraries_of_libraries_are_found_and_made_relative(self):
        (self.dir / "deps").mkdir()
        (self.dir / "top/bin").mkdir(parents=True)
        (self.dir / "top/lib").mkdir()
        inner = self.compiled("deps/libinner.1.dylib", "int inner(void) { return 7; }", "-dynamiclib",
                              "-install_name", "@rpath/libinner.1.dylib")
        outer = self.compiled("deps/libouter.dylib", "int inner(void); int outer(void) { return inner(); }",
                              "-dynamiclib", inner)
        program = self.compiled("top/bin/repomem", "int outer(void); int main(void) { return outer(); }", outer,
                                "-Wl,-rpath,@loader_path/../lib")
        env = dict(os.environ)
        self.assertEqual(bundle.linked_libraries(program, env)["libinner.1.dylib"], "missing")
        found = bundle.linked_libraries(program, env, [inner.parent])
        self.assertTrue(all(name.startswith("/usr/lib/") for name in found.keys() - {inner.name, outer.name}), found)
        for path in (inner, outer):
            self.assertEqual(found[path.name], str(path.resolve()))
            shutil.copyfile(found[path.name], self.dir / "top/lib" / path.name)
        other = self.compiled("libinner.1.dylib", "int inner(void) { return 8; }", "-dynamiclib")
        both = self.compiled("both", "int outer(void), inner(void); int main(void) { return outer() + inner(); }",
                             outer, other)
        with self.assertRaisesRegex(bundle.Failure, "loaded from two places"):
            bundle.linked_libraries(both, env, [inner.parent])
        bundle.make_relative(self.dir / "top", env)
        shutil.rmtree(self.dir / "deps")
        libraries = bundle.linked_libraries(program, env)
        for name in (inner.name, outer.name):
            self.assertEqual(libraries[name], str((self.dir / "top/lib" / name).resolve()))
            subprocess.run(["codesign", "--verify", "--strict", self.dir / "top/lib" / name], check=True)
        self.assertEqual(subprocess.run([program]).returncode, 7)


class Signatures(Case):
    def keys(self, name="keys"):
        """Throwaway keys, made outside the repository."""
        folder = self.dir / name
        folder.mkdir(mode=0o700)
        for kind, algorithm in bundle.ALGORITHMS.items():
            subprocess.run([OPENSSL, "genpkey", "-algorithm", algorithm, "-out", folder / kind], check=True,
                           capture_output=True)
            if os.name != "nt":
                (folder / kind).chmod(0o600)
            else:
                subprocess.run(["icacls", str(folder / kind), "/inheritance:r", "/grant:r",
                                f"{os.environ.get('USERNAME', '')}:(R,W)"], check=True, capture_output=True)
            subprocess.run([OPENSSL, "pkey", "-in", folder / kind, "-pubout", "-out", folder / f"{kind}.pub"], check=True)
        return folder

    @staticmethod
    def sign(archive, keys, **names):
        return ["sign", archive, "--openssl", OPENSSL, "--ed25519-key", keys / names.get("ed25519", "ed25519"),
                "--mldsa65-key", keys / names.get("mldsa65", "mldsa65")]

    @staticmethod
    def verify(archive, keys, **names):
        return ["verify", archive, "--openssl", OPENSSL, "--ed25519-public", keys / names.get("ed25519", "ed25519.pub"),
                "--mldsa65-public", keys / names.get("mldsa65", "mldsa65.pub")]

    @unittest.skipIf(os.name == "nt", "the stand-in OpenSSL is a POSIX shell script")
    def test_a_tool_without_ml_dsa_is_refused_before_it_sees_a_key(self):
        archive = self.packed()
        log, tool = self.dir / "log", self.dir / "openssl"
        tool.write_text(f'#!/bin/sh\necho "$@" >> "{log}"\necho "  {{ 1.3.101.112, ED25519 }} @ default"\n'
                        'echo "  X-ML-DSA-65-draft @ default"\necho "Signature Verified Successfully"\n')
        tool.chmod(0o755)
        keys = self.dir / "keys"
        keys.mkdir()
        for name in ("ed25519", "mldsa65", "ed25519.pub", "mldsa65.pub"):
            (keys / name).write_text("throwaway")
            (keys / name).chmod(0o600)
        for args in (self.sign(archive, keys), self.verify(archive, keys)):
            error = self.refused("does not support ML-DSA-65", *args, "--openssl", tool)
            self.assertIn("Ed25519 alone is never used", error)
        self.assertEqual(log.read_text(), "list -signature-algorithms\n" * 2)
        self.assertEqual(list(archive.parent.glob("*.sig")), [])
        self.refused("cannot run", *self.sign(archive, keys), "--openssl", self.dir / "absent")

    def test_private_keys_inside_the_repository_or_open_to_others_are_refused(self):
        repo, out = self.dir / "repo", self.dir / "out"
        repo.mkdir()
        out.mkdir()
        for folder in (repo, out):
            (folder / "key").write_text("throwaway")
            if os.name != "nt":
                (folder / "key").chmod(0o600)
            else:
                subprocess.run(["icacls", str(folder / "key"), "/inheritance:r", "/grant:r",
                                f"{os.environ.get('USERNAME', '')}:(R,W)"], check=True, capture_output=True)
        (out / "to-inside").symlink_to(repo / "key")
        (repo / "to-outside").symlink_to(out / "key")
        (self.dir / "alias").symlink_to(repo)
        known = bundle.ROOT
        self.addCleanup(setattr, bundle, "ROOT", known)
        bundle.ROOT = repo.resolve()
        self.assertEqual(bundle.private_key(out / "key"), (out / "key").resolve())
        inside = [repo / "key", out / "to-inside", repo / "to-outside", out / "../repo/key",
                  self.dir / "alias/to-outside"]
        if (self.dir / "REPO").exists():
            inside += [self.dir / "REPO/key", self.dir / "REPO/to-outside"]
        for path in inside:
            with self.subTest(path), self.assertRaisesRegex(bundle.Failure, "inside the repository"):
                bundle.private_key(path)
        if os.name == "nt":
            subprocess.run(["icacls", str(out / "key"), "/grant", "Everyone:(R)"], check=True, capture_output=True)
        else:
            (out / "key").chmod(0o640)
        for path, message in ((out / "key", "only its owner"), (out, "only its owner"), (out / "none", "cannot read")):
            with self.subTest(path), self.assertRaisesRegex(bundle.Failure, message):
                bundle.private_key(path)

    @unittest.skipIf(NO_ML_DSA, NO_ML_DSA)
    def test_both_signatures_are_needed(self):
        archive, keys = self.packed(), self.keys()
        result = script(*self.sign(archive, keys))
        self.assertEqual(result.returncode, 0, result.stderr)
        files = {name: Path(f"{archive}.sha256.{name}.sig") for name in bundle.ALGORITHMS}
        self.assertEqual({name: path.stat().st_size for name, path in files.items()}, {"ed25519": 64, "mldsa65": 3309})
        secrets = [line for name in files for line in (keys / name).read_text().splitlines() if "-----" not in line]
        self.assertFalse([line for line in secrets if line in result.stdout + result.stderr])
        result = script(*self.verify(archive, keys))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("both signatures are valid", result.stdout)
        self.refused("already exists", *self.sign(archive, keys))

        good = {name: path.read_bytes() for name, path in files.items()}
        for name, path in files.items():
            algorithm = bundle.ALGORITHMS[name]
            path.unlink()
            with self.subTest("missing", name=name):
                self.refused("Both signatures are required", *self.verify(archive, keys))
            other = good["mldsa65" if name == "ed25519" else "ed25519"]
            for bad in (b"", good[name][:-1], good[name] + b"\0", bytes([good[name][0] ^ 1]) + good[name][1:], other):
                path.write_bytes(bad)
                with self.subTest("bad", name=name, size=len(bad)):
                    self.refused(f"the {algorithm} signature is not valid", *self.verify(archive, keys))
            path.write_bytes(good[name])
        self.assertEqual(script(*self.verify(archive, keys)).returncode, 0)

        # A pair with one half from other keys, and public keys of the wrong kind.
        strangers = self.keys("strangers")
        for name in files:
            shutil.copy(strangers / f"{name}.pub", keys / f"{name}.other")
            with self.subTest("stranger", name=name):
                self.refused("signature is not valid", *self.verify(archive, keys, **{name: f"{name}.other"}))
        self.refused("not an ML-DSA-65 key", *self.verify(archive, keys, mldsa65="ed25519.pub"))
        self.refused("not an ED25519 key", *self.verify(archive, keys, ed25519="mldsa65.pub"))
        for name in files:
            self.refused("give both public keys", "verify", archive, "--openssl", OPENSSL,
                         f"--{name}-public", keys / f"{name}.pub")

    @unittest.skipIf(NO_ML_DSA, NO_ML_DSA)
    def test_a_consistent_forgery_is_refused(self):
        archive, keys = self.packed(), self.keys()
        self.assertEqual(script(*self.sign(archive, keys)).returncode, 0)
        top = self.tree("forged")
        (top / "bin/repomem").write_text("something else")
        forged = bundle.pack(top, self.dir / "forged", 1700000000)
        for name in (archive.name, f"{archive.name}.sha256"):
            shutil.copy(forged.parent / name, archive.parent / name)
        self.assertEqual(script("verify", archive).returncode, 0)
        self.refused("signature is not valid", *self.verify(archive, keys))

    @unittest.skipIf(NO_ML_DSA, NO_ML_DSA)
    def test_signing_is_all_or_nothing(self):
        archive, keys = self.packed(), self.keys()
        for names in ({"mldsa65": "ed25519"}, {"ed25519": "mldsa65"}, {"mldsa65": "mldsa65.pub"}):
            for path in keys.iterdir():
                if os.name != "nt":
                    path.chmod(0o600)
            with self.subTest(names):
                self.refused("key", *self.sign(archive, keys, **names))
        archive.write_bytes(archive.read_bytes() + b"\0")
        self.refused("verification failed", *self.sign(archive, keys))
        self.assertEqual(list(archive.parent.glob("*.sig")), [])


@unittest.skipUnless(os.environ.get("BRANCHLORE_BUNDLE_BUILDS") == "1", "BRANCHLORE_BUNDLE_BUILDS is not set")
class Builds(Case):
    def test_two_builds_are_identical(self):
        archives = []
        for name in ("a", "a-much/longer/place-for/the-build"):
            place = self.dir / name
            (place / "tmp").mkdir(parents=True)
            subprocess.run(["git", "clone", "-q", ROOT, place / "code"], check=True)
            for source in bundle.SOURCES:
                if (ROOT / "build-deps" / source).is_dir():
                    shutil.copytree(ROOT / "build-deps" / source, place / "code/build-deps" / source, symlinks=True)
            result = subprocess.run([sys.executable, "-B", place / "code/packaging/bundle.py", "build", "--out", place / "out"],
                                    env=dict(os.environ, TMPDIR=str(place / "tmp"), CXXFLAGS="-g", TZ="Asia/Tokyo"))
            self.assertEqual(result.returncode, 0)
            archives.append(next((place / "out").glob("*.tar.gz")))
        self.assertEqual(archives[0].read_bytes(), archives[1].read_bytes())
        self.assertEqual(*[Path(f"{archive}.sha256").read_bytes() for archive in archives])
        with tarfile.open(archives[0]) as tar:
            names = {name.split("/", 1)[1] for name in tar.getnames()}
            top = archives[0].name[:-len(".tar.gz")]
            self.assertEqual(tar.extractfile(f"{top}/LICENSE").read(), (ROOT / "LICENSE").read_bytes())
            self.assertIn(b"GPL-3.0-or-later", tar.extractfile(f"{top}/BUILD.txt").read())
        self.assertLess({"bin/repomem", "LICENSE", "BUILD.txt", "licenses/libgit2.COPYING"}, names)


if __name__ == "__main__":
    unittest.main()
