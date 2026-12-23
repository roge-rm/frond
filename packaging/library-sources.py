#!/usr/bin/env python3
"""Makes Frond-VERSION-library-sources.tar: the source of the libraries in the release packages whose licences need it.

usage: library-sources.py [--out DIR] [--cache DIR] [--commit HASH] PACKAGE[=LIST]...

Give it every finished package (.dmg, -windows-x64.zip, .AppImage, .apk and .deb). It reads the libraries.tsv in each
(packaging/library_list.py), or LIST for a package without one, and fetches what the distributor built each library
from: the MSYS2 source package, the Homebrew formula, conda-forge recipe or Debian source package with its patches,
and the original archives they name. library-sources.tsv says which libraries need it.

It fails, and writes nothing, if a library isn't in the list or in library-sources.tsv, isn't the same file as in the
distributor's package of that version, or has no source, or a download doesn't match its checksum.

Needs python3-yaml, zstd, 7z, unsquashfs and dpkg-deb. Nothing downloaded is run.
"""
import argparse
import bz2
import collections
import fnmatch
import gzip
import hashlib
import http.client
import io
import json
import lzma
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import time
import urllib.error
import urllib.parse
import urllib.request
import zipfile
import zlib

import yaml

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import library_list  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
LIMIT = 2 << 30  # the largest file a GitHub release takes
AGENT = "frond-library-sources"
# In the APK but not listed: Frond's own, the NDK's libc++ and AndroidX, both Apache-2.0.
APK_OTHERS = {"libmain.so", "libmain68k.so", "libfrondcard.so", "libfrondlink.so", "libfrondsync.so", "libc++_shared.so", "libandroidx.graphics.path.so"}
# The Qt source module of each library and plugin, by check-licences.py's short names. conda-forge builds them as one package.
QT_MODULES = {
    "qtbase": "qtconcurrent qtcore qtdbus qtgui qtnetwork qtopengl qtprintsupport qtwidgets qapplenetworkinformation qcertonlybackend qcocoa"
              " qgif qglib qico qjpeg qmacstyle qopensslbackend qsecuretransportbackend",
    "qtsvg": "qtsvg qsvg qsvgicon",
    "qtimageformats": "qicns qmacheif qmacjp2 qtga qtiff qwbmp qwebp",
    "qtdeclarative": "qtqml qtqmlmeta qtqmlmodels qtqmlworkerscript qtquick",
}
check_licences = library_list.script("packaging/check-licences.py")
short_name = check_licences.short_name


class Problem(Exception):
    pass


def safe(name):
    name = re.sub(r"[^A-Za-z0-9.+~_-]", "_", urllib.parse.unquote(name))
    if name.strip(".") == "":
        raise Problem(f"bad file name {name!r}")
    return name


def archive_error(path):
    """What's wrong with a compressed archive that doesn't unpack to its end, "" for a good one, None if it isn't one."""
    with path.open("rb") as f:
        start = f.read(6)
    opener = next((module for magic, module in ((b"\x1f\x8b", gzip), (b"\xfd7zXZ\0", lzma), (b"BZh", bz2)) if start.startswith(magic)), None)
    try:
        if opener:
            with opener.open(path) as f:
                while f.read(1 << 20):
                    pass
        elif start.startswith(b"\x28\xb5\x2f\xfd"):
            subprocess.run(["zstd", "-tq", str(path)], check=True, stderr=subprocess.DEVNULL)
        elif start.startswith(b"PK"):
            with zipfile.ZipFile(path) as archive:
                if archive.testzip():
                    return "it's damaged"
        else:
            return None
    except (OSError, EOFError, lzma.LZMAError, zlib.error, zipfile.BadZipFile, subprocess.CalledProcessError):
        return "it's cut off or damaged"
    return ""


class Downloads:
    """Fetches files into a cache folder and checks them, from there too."""

    def __init__(self, folder):
        self.folder = folder
        folder.mkdir(parents=True, exist_ok=True)

    def get(self, urls, digest=None, headers=None):
        """The path of the file at the first of urls that works. digest is "sha256:...", "sha1:...", "md5:..." or
        "tar:...", the sha256 of what a .gz file unpacks to. A file without one has to be as long as the server said, or an
        archive that unpacks to its end."""
        urls = [urls] if isinstance(urls, str) else list(urls)
        path = self.folder / (digest or "whole:" + hashlib.sha256(urls[0].encode()).hexdigest()).replace(":", "-")
        errors = []
        if path.is_file() and self.matches(path, digest):
            return path
        for url in urls:
            for attempt in range(4):
                try:
                    request = urllib.request.Request(url.replace("http://", "https://", 1), headers={"User-Agent": AGENT})
                    for name, value in (headers or {}).items():
                        request.add_unredirected_header(name, value)
                    partial = path.with_name(path.name + ".part")
                    with urllib.request.urlopen(request, timeout=120) as response, partial.open("wb") as output:
                        shutil.copyfileobj(response, output)
                        length, chunked = response.headers.get("Content-Length"), response.chunked
                    if length is not None and partial.stat().st_size != int(length):
                        raise OSError(f"got {partial.stat().st_size} of {length} bytes")
                    if digest is None:
                        # http.client fails if a chunked body lacks its last chunk, so only other bodies need to be archives.
                        wrong = archive_error(partial)
                        if wrong or (wrong is None and length is None and not chunked):
                            raise OSError(wrong or "it has no length or checksum, so it may be cut off")
                    if not self.matches(partial, digest):
                        errors.append(f"{url} isn't {digest}")
                        partial.unlink()
                        break
                    partial.replace(path)
                    return path
                except (OSError, http.client.HTTPException) as error:
                    errors.append(f"{url}: {error}")
                    if isinstance(error, urllib.error.HTTPError) and error.code in (400, 401, 403, 404, 410):
                        break
                    time.sleep(3 * 2 ** attempt)
        raise Problem("; ".join(dict.fromkeys(errors)))

    @staticmethod
    def matches(path, digest):
        if digest is None:
            return True
        kind, value = digest.split(":")
        if kind == "tar":
            try:
                with gzip.open(path) as f:
                    return hashlib.sha256(f.read()).hexdigest() == value
            except (OSError, EOFError, zlib.error):
                return False
        with path.open("rb") as f:
            return hashlib.file_digest(f, kind).hexdigest() == value.lower()

    def json(self, url, headers=None):
        return json.loads(self.get(url, headers=headers).read_bytes())


def open_tar(path, zstd=False):
    if zstd:
        return tarfile.open(fileobj=io.BytesIO(subprocess.check_output(["zstd", "-dcq", str(path)])))
    return tarfile.open(path)


def identities(archive, work):
    """The identity of every library in a distributor's package, as an open tar file."""
    found = set()
    for member in archive:
        if member.isfile() and member.size > 64:
            start = archive.extractfile(member).read(4)
            if start == b"\x7fELF" or start[:2] == b"MZ" or start in (b"\xcf\xfa\xed\xfe", b"\xca\xfe\xba\xbe"):
                copy = work / "library"
                with copy.open("wb") as output:
                    shutil.copyfileobj(archive.extractfile(member), output)
                found.add(library_list.identity(copy))
    return found


def check_same(libraries, found, package):
    for library in libraries:
        if library.identity not in found:
            raise Problem(f"{library.file} isn't the one in {package}")


def group(libraries):
    """The binary packages the libraries came from: {(package, version): libraries}."""
    packages = collections.defaultdict(list)
    for library in libraries:
        packages[library.package, library.version].append(library)
    return packages


def fetch_named(downloads, folder, urls, digest, name=None):
    """Puts one original archive or patch in folder, under name or the one in its URL. Returns the URL."""
    urls = [urls] if isinstance(urls, str) else urls
    path = downloads.get(urls, digest)
    name = name or urllib.parse.urlsplit(urls[0]).path.rstrip("/").rsplit("/", 1)[1]
    target = folder / safe(name)
    if target.exists() and library_list.sha256(target) != library_list.sha256(path):
        raise Problem(f"two different files called {name}")
    folder.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(path, target)
    return urls[0]


# Each of these puts the source of one source package in folder and returns where it came from.

def git_source(repository, commit, digest, work):
    """Replaces a git repository in an MSYS2 source package with an archive of the commit it builds, checked as makepkg does."""
    # Only the objects are used, so nothing in the repository's own settings is.
    clean = work / "git"
    subprocess.run(["git", "init", "-q", "--bare", "--template=", str(clean)], check=True)
    shutil.copytree(repository / "objects", clean / "objects", dirs_exist_ok=True)
    (clean / "objects/info/alternates").unlink(missing_ok=True)
    environment = {"PATH": os.environ["PATH"], "HOME": str(work), "GIT_CONFIG_NOSYSTEM": "1"}
    data = subprocess.check_output(["git", "--git-dir", str(clean), "-c", "core.abbrev=no", "archive", "--format", "tar", commit], env=environment)
    if digest != "SKIP" and hashlib.sha256(data).hexdigest() != digest:
        raise Problem(f"commit {commit} of {repository.name} doesn't match its checksum")
    shutil.rmtree(repository)
    (repository.parent / f"{repository.name}-{commit}.tar.xz").write_bytes(lzma.compress(data))


def msys2(downloads, libraries, folder, work):
    source, version = libraries[0].source, libraries[0].source_version
    recipes = set()
    for (package, package_version), mine in group(libraries).items():
        binary = downloads.get(f"https://mirror.msys2.org/mingw/ucrt64/{package}-{package_version}-any.pkg.tar.zst")
        with open_tar(binary, zstd=True) as archive:
            info = dict(line.split(" = ", 1) for line in archive.extractfile(".BUILDINFO").read().decode().splitlines() if " = " in line)
            check_same(mine, identities(archive, work), binary_name := f"{package} {package_version}")
        if (info["pkgbase"], info["pkgver"]) != (source, version):
            raise Problem(f"{binary_name} was built from {info['pkgbase']} {info['pkgver']}")
        recipes.add(info["pkgbuild_sha256sum"])
    url = f"https://mirror.msys2.org/mingw/sources/{source}-{version}.src.tar.zst"
    with open_tar(downloads.get(url), zstd=True) as archive:
        archive.extractall(work / "source", filter="data")
    top, = (work / "source").iterdir()
    if recipes != {library_list.sha256(top / "PKGBUILD")}:
        raise Problem(f"the PKGBUILD in {url} isn't the one the library was built with")
    # The original archives have to match the checksums in the recipe.
    info = [line.strip().split(" = ", 1) for line in (top / ".SRCINFO").read_text().splitlines() if " = " in line]
    names = [value for key, value in info if key == "source"]
    sums = [value for key, value in info if key == "sha256sums"]
    if len(names) != len(sums):
        raise Problem(f"{url} has {len(names)} sources and {len(sums)} checksums")
    for source, digest in zip(names, sums):
        name = source.split("::")[0] if "::" in source else source
        if "://" in name:
            name = re.sub(r"(\.git)?([#?].*)?$", "", name).rsplit("/", 1)[1]
        if not (top / name).exists():
            raise Problem(f"{url} lacks {name}")
        if (top / name).is_dir():
            commit = re.search(r"#commit=([0-9a-f]{40})$", source)
            if not commit:
                raise Problem(f"{source} has no commit")
            git_source(top / name, commit.group(1), digest, work)
            continue
        if digest != "SKIP" and library_list.sha256(top / name) != digest:
            raise Problem(f"{name} in {url} doesn't match its checksum")
    shutil.move(top, folder)
    return url


def formula_sources(text, version, commit):
    """What a Homebrew formula downloads on a Mac: [([URL, mirror...], sha256 or None)]."""
    text = re.sub(r"^ *#(?!\{).*\n", "", text.split("\n__END__\n")[0], flags=re.M)
    # readline and bash go through a list of patch numbers and checksums.
    for name, words in re.findall(r"(\w+) = %w\[(.*?)\]", text, re.S):
        def expand(loop, words=words.split()):
            first, second = loop.group(1), loop.group(2)
            return "".join(re.sub(rf"\b{second}$", f'"{words[i + 1]}"', loop.group(3).replace("#{%s}" % first, words[i]), flags=re.M)
                           for i in range(0, len(words), 2))
        text = re.sub(rf"  {name}\.each_slice\(2\) do \|(\w+), (\w+)\|\n(.*?)\n  end$", expand, text, flags=re.S | re.M)
    text = re.sub(r"^  ((bottle|livecheck|test|head|on_linux) do|def .*)\n(.*\n)*?  end$", "", text, flags=re.M)
    sources, current = [], None
    for line in text.replace("#{version}", version.split("_")[0]).splitlines():
        found = re.match(r'\s*(url|mirror|sha256|file) "([^"]+)"(.*)', line)
        if not found:
            continue
        key, value, rest = found.groups()
        if key == "file" and re.fullmatch(r"Patches/[\w./-]+", value) and ".." not in value and not current:
            # A patch kept beside the formulas, taken at the commit the bottle was built from.
            sources.append(([f"https://raw.githubusercontent.com/Homebrew/homebrew-core/{commit}/{value}"], None))
            continue
        if "#{" in value or key == "file":
            raise Problem(f"can't follow this line of the formula: {line.strip()}")
        if key == "url":
            if current:
                raise Problem(f"no checksum for {current[0]}")
            revision = re.search(r'revision:\s+"([0-9a-f]{40})"', rest)
            github = re.fullmatch(r"https://github\.com/([^/]+/[^/]+?)(\.git)?", value)
            if revision and github:
                sources.append(([f"https://codeload.github.com/{github.group(1)}/tar.gz/{revision.group(1)}"], None))
            else:
                current = [value]
        elif key == "mirror" and current:
            current.append(value)
        elif key == "sha256" and current:
            sources.append((current, value))
            current = None
    if current or not sources:
        raise Problem(f"no checksum for {current[0]}" if current else "no source in the formula")
    return sources


def homebrew(downloads, libraries, folder, work):
    formula, version = libraries[0].source, libraries[0].source_version
    registry = "https://ghcr.io/v2/homebrew/core/" + formula.replace("@", "/").replace("+", "x")
    headers = {"Authorization": "Bearer QQ==", "Accept": "application/vnd.oci.image.index.v1+json"}
    bottles = []
    for rebuild in range(10):
        try:
            index = downloads.json(f"{registry}/manifests/{version}{f'-{rebuild}' if rebuild else ''}", headers)
        except Problem:
            if rebuild:
                break
            continue
        revision = index["annotations"]["org.opencontainers.image.revision"]
        bottles += [(entry["platform"], entry["annotations"], revision) for entry in index["manifests"] if entry["platform"]["os"] == "darwin"]
    # The one these came from is the bottle with the same UUIDs: arm64 first, as only that Mac build uses Homebrew.
    for platform, notes, revision in sorted(bottles, key=lambda bottle: bottle[0]["architecture"] != "arm64"):
        digest = "sha256:" + notes["sh.brew.bottle.digest"]
        with open_tar(downloads.get(f"{registry}/blobs/{digest}", digest, headers)) as archive:
            try:
                check_same(libraries, identities(archive, work), formula)
            except Problem:
                continue
            keg = f"{formula}/{version}"
            text = archive.extractfile(f"{keg}/.brew/{formula}.rb").read().decode()
        break
    else:
        raise Problem(f"no Homebrew bottle of {formula} {version} has the same libraries")
    sources = formula_sources(text, version, revision)
    for urls, digest in sources:
        fetch_named(downloads, folder, urls, digest and "sha256:" + digest)
    (folder / f"{formula}.rb").write_text(text)
    return f"Homebrew's {formula}.rb and {sources[0][0][0]}"


def conda(downloads, libraries, folder, work):
    urls = set()
    for (package, version), mine in group(libraries).items():
        url, digest = mine[0].ref.split("#")
        with zipfile.ZipFile(downloads.get(url, digest)) as outer:
            parts = {}
            for name in outer.namelist():
                if name.endswith(".tar.zst"):
                    parts[name.split("-")[0]] = work / safe(name)
                    parts[name.split("-")[0]].write_bytes(outer.read(name))
        with open_tar(parts["pkg"], zstd=True) as archive:
            check_same(mine, identities(archive, work), f"{package} {version}")
        with open_tar(parts["info"], zstd=True) as archive:
            archive.extractall(work / "info", filter="data")
    recipe = work / "info/info/recipe"
    rendered = recipe / "rendered_recipe.yaml"
    if rendered.is_file():
        data = yaml.safe_load(rendered.read_text())
        sources = data.get("finalized_sources", []) + data.get("finalized_cache_sources", [])
    else:
        sources = yaml.safe_load((recipe / "meta.yaml").read_text()).get("source", [])
    for source in [sources] if isinstance(sources, dict) else sources:
        links = source.get("url")
        if not links and "path" in source:
            continue  # beside the recipe
        links = [links] if isinstance(links, str) else links
        if not links or not (source.get("sha256") or source.get("md5")):
            raise Problem(f"can't follow the source in the recipe: {source}")
        if "/prebuilt/" in links[0]:
            continue  # a Windows DLL Qt's recipe names, not in the Mac package
        qt = re.search(r"/single/qt-everywhere-src-([\d.]+)\.tar\.xz$", links[0])
        if qt:
            # Everything in Qt in one archive of over 1 GB. The same source is also published by module.
            urls |= {qt_module(downloads, folder, module, qt.group(1)) for module in qt_modules(libraries)}
        else:
            urls.add(fetch_named(downloads, folder, links, "sha256:" + source["sha256"] if source.get("sha256") else "md5:" + source["md5"]))
    if not urls:
        raise Problem("no source in the recipe")
    shutil.copytree(recipe, folder / "recipe")
    return "conda-forge's recipe and " + ", ".join(sorted(urls))


def qt_modules(libraries):
    modules = set()
    for library in libraries:
        name = short_name(library.file)
        module = [module for module, names in QT_MODULES.items() if name in names.split()]
        if not module:
            raise Problem(f"{library.file} ({name}) isn't in QT_MODULES")
        modules.update(module)
    return modules


def qt_module(downloads, folder, module, version):
    name = f"{module}-everywhere-src-{version}.tar.xz"
    bases = [f"https://download.qt.io/{place}/qt/{version.rsplit('.', 1)[0]}/{version}/submodules/{name}" for place in ("official_releases", "archive")]
    digest = downloads.get([base + ".sha256" for base in bases]).read_text().split()[0]
    return fetch_named(downloads, folder, bases, "sha256:" + digest)


def debian(downloads, libraries, folder, work):
    snapshot = "https://snapshot.debian.org"
    source, version = libraries[0].source, libraries[0].source_version
    quote = urllib.parse.quote
    for (package, package_version), mine in group(libraries).items():
        package, architecture = package.split(":")
        files = downloads.json(f"{snapshot}/mr/binary/{quote(package)}/{quote(package_version, safe='')}/binfiles?fileinfo=1")["fileinfo"]
        digest, = {digest for digest, places in files.items() if any(place["name"].endswith(f"_{architecture}.deb") for place in places)}
        deb = downloads.get(f"{snapshot}/file/{digest}", "sha1:" + digest)
        contents = work / "deb.tar"
        with contents.open("wb") as output:
            subprocess.run(["dpkg-deb", "--fsys-tarfile", str(deb)], stdout=output, check=True)
        with tarfile.open(contents) as archive:
            check_same(mine, identities(archive, work), f"{package} {package_version}")
    page = f"{snapshot}/mr/package/{quote(source)}/{quote(version, safe='')}/srcfiles?fileinfo=1"
    folder.mkdir(parents=True)
    names = set()
    for digest, places in downloads.json(page)["fileinfo"].items():
        for name in {place["name"] for place in places}:
            names.add(name)
            shutil.copyfile(downloads.get(f"{snapshot}/file/{digest}", "sha1:" + digest), folder / safe(name))
    dsc, = (name for name in names if name.endswith(".dsc"))
    text = (folder / safe(dsc)).read_text()
    if f"\nVersion: {version}\n" not in text:
        raise Problem(f"{dsc} isn't version {version}")
    listed = re.findall(r"^ ([0-9a-f]{64}) \d+ (\S+)$", text, re.M)
    if not listed:
        raise Problem(f"{dsc} has no sha256 checksums")
    for digest, name in listed:
        if name not in names or library_list.sha256(folder / safe(name)) != digest:
            raise Problem(f"{name} is missing or doesn't match {dsc}")
    return f"{snapshot}/package/{source}/{version}/"


def upstream(downloads, libraries, folder, work):
    url, digest = libraries[0].ref.split("#")
    # Archives GitHub makes for a tag or commit have no name of their own.
    name = None if re.search(r"\.(tar\.\w+|tgz|zip)$", url) and libraries[0].source in url.lower() else f"{libraries[0].source}-{libraries[0].source_version}.tar.gz"
    return fetch_named(downloads, folder, url, digest, name)


ORIGINS = {"msys2": msys2, "homebrew": homebrew, "conda-forge": conda, "debian": debian, "upstream": upstream}


def unpack(package, work):
    """Unpacks a package and returns its kind, the folder its libraries' paths start from, and its list if it has one."""
    name = package.name
    if name.endswith(".dmg"):
        subprocess.run(["7z", "x", "-y", f"-o{work}", str(package)], stdout=subprocess.DEVNULL, check=True)
        top, = work.rglob("Frond.app")
        return "mac", top, top / "Contents/Resources/licences" / library_list.NAME
    if name.endswith((".zip", ".apk")):
        with zipfile.ZipFile(package) as archive:
            archive.extractall(work)
        if name.endswith(".apk"):
            return "apk", work, work / "assets/licences" / library_list.NAME
        return "windows", work / "Frond", work / "Frond/licences" / library_list.NAME
    if name.endswith(".AppImage"):
        data = package.read_bytes()
        for start in (found.start() for found in re.finditer(b"hsqs", data)):  # the runtime before it has the letters too
            command = ["unsquashfs", "-q", "-n", "-o", str(start), "-d", str(work / "root"), str(package)]
            if subprocess.run(command, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0:
                return "appimage", work / "root", work / "root/usr/share/doc/bundled" / library_list.NAME
        raise Problem(f"can't unpack {name}")
    if name.endswith(".deb"):
        subprocess.run(["dpkg-deb", "-x", str(package), str(work)], check=True)
        return "deb", work, work / "usr/share/doc/frond" / library_list.NAME
    raise Problem(f"don't know what {name} is")


def read_package(package, given, work, commit=None):
    """A package's libraries, checked against the files in it, its notices and the commit it should be built from."""
    kind, top, path = unpack(package, work)
    path = given or path
    if not path.is_file():
        raise Problem(f"{package.name} has no {library_list.NAME}")
    if commit and library_list.commit_of(path) != commit:
        raise Problem(f"{package.name} was built from {library_list.commit_of(path) or 'an unknown commit'}, want {commit}")
    libraries = library_list.read(path)
    listed = {library.file: library.identity for library in libraries}
    found = library_list.bundled(kind, top)
    if kind == "apk":
        extra = {Path(file).name for file in found} - set(listed) - APK_OTHERS
    elif kind == "deb":
        extra = set(found)  # it uses the system's libraries
    else:
        files = {library.file for library in libraries if library.origin != "upstream"}
        extra = {file for file, path in found.items() if listed.get(file, "-") != (library_list.identity(path) or "")} | (files - set(found))
    if extra or not libraries:
        raise Problem(f"{package.name}'s list doesn't match it: {', '.join(sorted(extra)) or 'empty'}")
    if kind in ("apk", "deb", "appimage"):
        problems = check_licences.missing_notices(kind, top, libraries, ROOT / "licences/index.tsv")
        if problems:
            raise Problem(f"{package.name}: {'; '.join(problems)}")
    return libraries


def read_rules():
    rules = []
    for line in (ROOT / "packaging/library-sources.tsv").read_text().splitlines():
        if line and not line.startswith("#"):
            names, licence, needed = line.split("\t")
            rules.append((names.split(","), licence, {"yes": True, "no": False, "stop": None}[needed]))
    return rules


def rule(rules, source):
    name = source.lower().removeprefix("mingw-w64-")
    found = {(licence, needed) for names, licence, needed in rules if any(fnmatch.fnmatchcase(name, pattern) for pattern in names)}
    if len(found) != 1:
        raise Problem(f"{source} has {len(found)} entries in packaging/library-sources.tsv")
    return found.pop()


README = """The source of libraries in the Frond {version} packages
===================================================

The Frond packages carry these libraries, which are under the GPL, the LGPL or another licence that asks for their
source to be offered, or are used by Frond's own programs. Each folder has the source of one, as its distributor built
it: the original archives, the patches and the build recipe. SHA256SUMS has the checksum of every file.

Frond's own source is https://github.com/roge-rm/frond at the tag v{version}, with its changes to BlueZ and libslirp
(in android/ and tools/) and the scripts that build the packages. The Debian packages use the system's libraries, so
only what Frond builds itself is listed for them.

"""


def write_tar(folder, output, epoch):
    """Packs folder, with files that are the same in two places stored once."""
    seen = {}
    partial = output.with_name(output.name + ".part")
    with tarfile.open(partial, "w") as archive:
        for path in sorted(folder.rglob("*")):
            name = f"{output.stem}/{path.relative_to(folder).as_posix()}"
            info = archive.gettarinfo(path, name)
            info.uid = info.gid = 0
            info.uname = info.gname = "root"
            info.mtime = epoch
            info.mode = 0o755 if info.isdir() or info.mode & 0o100 else 0o644
            if not info.isreg() and not info.islnk():
                archive.addfile(info)
                continue
            digest = library_list.sha256(path)
            info.type = tarfile.REGTYPE
            info.size = path.stat().st_size
            if digest in seen and info.size:
                info.type, info.linkname, info.size = tarfile.LNKTYPE, seen[digest], 0
                archive.addfile(info)
                continue
            seen[digest] = name
            with path.open("rb") as f:
                archive.addfile(info, f)
    if partial.stat().st_size >= LIMIT:
        raise SystemExit(f"library-sources: {partial} is over GitHub's 2 GiB limit")
    partial.replace(output)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("packages", nargs="+", metavar="PACKAGE[=LIST]")
    parser.add_argument("--out", type=Path, default=ROOT / "out")
    parser.add_argument("--commit", help="fail if a package wasn't built from this commit, or was with changes to it")
    parser.add_argument("--cache", type=Path, default=ROOT / "build/library-sources", help="where downloads are kept for the next run")
    args = parser.parse_args()
    version = (ROOT / "VERSION").read_text().strip()
    epoch = int(os.environ.get("SOURCE_DATE_EPOCH") or subprocess.check_output(["git", "-C", str(ROOT), "log", "-1", "--format=%ct"], text=True))
    rules, problems = read_rules(), []
    downloads = Downloads(args.cache / "downloads")
    sources, users = collections.defaultdict(dict), collections.defaultdict(list)
    with tempfile.TemporaryDirectory(prefix="work-", dir=args.cache) as directory:
        directory = Path(directory)
        for number, argument in enumerate(args.packages):
            package, _, given = argument.partition("=")
            package = Path(package)
            work = directory / f"package-{number}"
            work.mkdir()
            try:
                if version not in package.name:
                    raise Problem(f"{package.name} isn't {version}")
                libraries = read_package(package, Path(given) if given else None, work, args.commit)
                print(f"{package.name}: {len(libraries)} libraries", flush=True)
            except (Problem, OSError, ValueError, subprocess.CalledProcessError) as problem:
                problems.append(str(problem))
                continue
            finally:
                shutil.rmtree(work, ignore_errors=True)
            for library in libraries:
                key = library.origin, library.source, library.source_version
                # The same library file can be in more than one package.
                sources[key][library.file, library.identity, library.package] = library
                if package.name not in users[key]:
                    users[key].append(package.name)
        stage = directory / "stage"
        stage.mkdir()
        listing, others = [], []
        for number, (key, libraries) in enumerate(sorted(sources.items())):
            origin, source, source_version = key
            work = directory / f"source-{number}"
            work.mkdir()
            label = f"{source} {source_version} ({origin})"
            try:
                licence, needed = rule(rules, source)
                if needed is None:
                    raise Problem(f"{licence} isn't allowed in Frond's packages")
                if not needed:
                    others.append(f"{label}, {licence}")
                    continue
                name = f"{origin}/{safe(source)}-{safe(source_version)}"
                came_from = ORIGINS[origin](downloads, list(libraries.values()), stage / name, work)
                if not any(path.is_file() and path.stat().st_size for path in (stage / name).rglob("*")):
                    raise Problem("nothing was fetched")
                listing.append(f"{source} {source_version}\n  Licence: {licence}\n  In: {', '.join(users[key])}\n"
                               f"  Folder: {name}\n  From: {came_from}\n")
                print(f"{label}: ok", flush=True)
            except Exception as problem:  # report every library that fails
                problems.append(f"{label}: {problem!r}" if not isinstance(problem, Problem) else f"{label}: {problem}")
            finally:
                shutil.rmtree(work, ignore_errors=True)
        if problems:
            sys.exit("library-sources: " + "\nlibrary-sources: ".join(problems))
        (stage / "README").write_text(README.format(version=version) + "\n".join(listing)
                                      + "\nThe other libraries in the packages, whose licences don't ask for this:\n\n" + "\n".join(others) + "\n")
        sums = [f"{library_list.sha256(path)}  {path.relative_to(stage).as_posix()}\n" for path in sorted(stage.rglob("*"))
                if path.is_file() and not path.is_symlink()]
        (stage / "SHA256SUMS").write_text("".join(sums))
        args.out.mkdir(exist_ok=True)
        output = args.out / f"Frond-{version}-library-sources.tar"
        write_tar(stage, output, epoch)
    print(f"{output}: {output.stat().st_size / 1e6:.0f} MB, the source of {len(listing)} of {len(listing) + len(others)} source packages")


if __name__ == "__main__":
    main()
