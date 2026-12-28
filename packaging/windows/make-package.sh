#!/bin/sh
# Builds out/Frond-VERSION-windows-x64.zip and, with Inno Setup, out/Frond-VERSION-windows-x64-setup.exe, in MSYS2 UCRT64.
# Run from the repository root after out/frond.exe, out/frond-68k.exe and build/out/desktop/frond-desktop.exe exist.
# out/commit has the commit they were built from (library_list.py commit), which the package names. The commit and the
# checksums of the zip and the installer go in out/Frond-VERSION-windows.sha256, for release-day.sh.
set -eu
for f in out/frond.exe out/frond-68k.exe build/out/desktop/frond-desktop.exe; do
    [ -f "$f" ] || { echo "make-package: $f is missing, build it first"; exit 1; }
done
FROND_COMMIT=$(cat out/commit 2>/dev/null || true)
[ -n "$FROND_COMMIT" ] || { echo "make-package: out/commit is missing, so the programs' commit isn't known"; exit 1; }
export FROND_COMMIT
python3 packaging/check-asserts.py out/frond.exe out/frond-68k.exe

VERSION=$(head -n 1 VERSION)
DIR=out/package/Frond  # not out/Frond: MSYS would match out/frond.exe
rm -rf "$DIR"
mkdir -p "$DIR"
cp build/out/desktop/frond-desktop.exe "$DIR/frond-desktop.exe"
cp out/frond.exe out/frond-68k.exe "$DIR/"
# Each program has to be its own file: one copied over another would still make a package.
for f in build/out/desktop/frond-desktop.exe out/frond.exe out/frond-68k.exe; do
    [ "$(cksum < "$f")" = "$(cksum < "$DIR/$(basename "$f")")" ] || { echo "make-package: $(basename "$f") was overwritten"; exit 1; }
done
if [ -d build/out/desktop/installer-shims ]; then
    cp -R build/out/desktop/installer-shims "$DIR/"
fi
strip "$DIR/frond.exe" "$DIR/frond-68k.exe" "$DIR/frond-desktop.exe" || true
cp LICENSE README.md "$DIR/"
cp -R licences "$DIR/licences"
# Qt's DLLs and plugins.
windeployqt6 --no-translations "$DIR/frond-desktop.exe"
# The libraries the cores and the desktop pull in from UCRT64 (SDL2, libslirp, zlib, the C++ runtime...).
python3 packaging/windows/bundle-dlls.py "$DIR"
python3 packaging/check-licences.py windows "$DIR" "$DIR/licences"
python3 packaging/library_list.py windows "$DIR" "$DIR/licences"
ZIP="out/Frond-$VERSION-windows-x64.zip"
SUMS="Frond-$VERSION-windows.sha256"
rm -f "$ZIP" "out/$SUMS"
python3 - "$DIR" "$ZIP" <<'PY'
import os, sys, zipfile
src, dest = sys.argv[1:3]
with zipfile.ZipFile(dest, "w", zipfile.ZIP_DEFLATED) as z:
    for root, _, files in os.walk(src):
        for f in files:
            p = os.path.join(root, f)
            z.write(p, os.path.join("Frond", os.path.relpath(p, src)))
PY
echo "$ZIP"
ISCC=""
for c in "$(command -v iscc 2>/dev/null || true)" "/c/Program Files (x86)/Inno Setup 6/ISCC.exe" "/c/Program Files/Inno Setup 6/ISCC.exe"; do
    if [ -n "$c" ] && [ -x "$c" ]; then ISCC=$c; break; fi
done
if [ -n "$ISCC" ]; then
    export MSYS2_ARG_CONV_EXCL="*"  # keep /D... as they are
    "$ISCC" "/DAppVersion=$VERSION" "/DSourceDir=$(cygpath -w "$PWD/$DIR")" "/DOutputDir=$(cygpath -w "$PWD/out")" \
        "$(cygpath -w "$PWD/packaging/windows/frond.iss")"
    echo "out/Frond-$VERSION-windows-x64-setup.exe"
    (cd out && echo "# commit $FROND_COMMIT" > "$SUMS" && sha256sum "${ZIP#out/}" "Frond-$VERSION-windows-x64-setup.exe" >> "$SUMS")
else
    echo "Inno Setup not found; no installer" >&2
    exit 1
fi
