#!/bin/sh
# Builds out/Frond.app (the desktop with the cores beside it) and out/Frond-VERSION-macos-ARCH.dmg.
# Run from the repository root after out/frond, out/frond-68k and build/out/desktop/frond-desktop exist.
set -eu
python3 packaging/check-asserts.py out/frond out/frond-68k
VERSION=$(head -n 1 VERSION)
ARCH=$(uname -m)
APP=out/Frond.app
rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"
# A Mac disk usually ignores case, so the desktop can't be called Frond beside the frond core.
cp build/out/desktop/frond-desktop "$APP/Contents/MacOS/"
cp out/frond out/frond-68k "$APP/Contents/MacOS/"
# Each program has to be its own file: one copied over another would still make a package.
for f in build/out/desktop/frond-desktop out/frond out/frond-68k; do
    [ "$(cksum < "$f")" = "$(cksum < "$APP/Contents/MacOS/$(basename "$f")")" ] || { echo "make-app: $(basename "$f") was overwritten"; exit 1; }
done
cat > "$APP/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleName</key><string>Frond</string>
<key>CFBundleDisplayName</key><string>Frond</string>
<key>CFBundleIdentifier</key><string>org.frond.Frond</string>
<key>CFBundleExecutable</key><string>frond-desktop</string>
<key>CFBundleIconFile</key><string>frond</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>CFBundleShortVersionString</key><string>$VERSION</string>
<key>CFBundleVersion</key><string>$VERSION</string>
<key>NSHighResolutionCapable</key><true/>
<key>NSMicrophoneUsageDescription</key><string>Frond passes the microphone to the emulated device.</string>
</dict></plist>
PLIST
# Icon from the SVG.
command -v rsvg-convert >/dev/null 2>&1 || { echo "rsvg-convert is needed for the icon"; exit 1; }
command -v iconutil >/dev/null 2>&1 || { echo "iconutil is needed for the icon"; exit 1; }
{
    SET=$(mktemp -d)/frond.iconset
    mkdir -p "$SET"
    for s in 16 32 128 256 512; do
        rsvg-convert -w $s -h $s packaging/frond.svg -o "$SET/icon_${s}x${s}.png"
        rsvg-convert -w $((s * 2)) -h $((s * 2)) packaging/frond.svg -o "$SET/icon_${s}x${s}@2x.png"
    done
    iconutil -c icns "$SET" -o "$APP/Contents/Resources/frond.icns"
}
[ -s "$APP/Contents/Resources/frond.icns" ] || { echo "the icon was not made"; exit 1; }
# Qt frameworks and plugins next to the desktop; the cores only use SDL2 and libslirp.
# LIB_PREFIX is where the libraries are, Homebrew's prefix unless set.
LIB_PREFIX=${LIB_PREFIX:-$(brew --prefix)}
LIBPATHS="-libpath=$LIB_PREFIX/lib"
for d in "$LIB_PREFIX"/opt/*/lib; do
    if [ -d "$d" ]; then LIBPATHS="$LIBPATHS -libpath=$d"; fi
done
# shellcheck disable=SC2086
macdeployqt "$APP" -always-overwrite -no-codesign $LIBPATHS
# Plugins Frond has no use for, which need Qt modules of their own (QtPdf and the virtual keyboard).
rm -rf "$APP/Contents/PlugIns/platforminputcontexts" "$APP/Contents/PlugIns/imageformats/libqpdf.dylib"
# The cores' libraries (SDL2, libslirp and what they pull in) go into Frameworks.
python3 packaging/macos/bundle-libs.py "$APP" "$LIB_PREFIX" "$APP/Contents/MacOS/frond" "$APP/Contents/MacOS/frond-68k"
[ "$(ls "$APP/Contents/MacOS" | wc -l)" -eq 3 ] || { echo "make-app: MacOS should hold the desktop, frond and frond-68k"; ls -l "$APP/Contents/MacOS"; exit 1; }
python3 packaging/macos/minimum-macos.py "$APP"
cp LICENSE "$APP/Contents/Resources/"
cp -R licences "$APP/Contents/Resources/licences"
python3 packaging/check-licences.py mac "$APP" "$APP/Contents/Resources/licences"
python3 packaging/library_list.py mac "$APP" "$LIB_PREFIX" "$APP/Contents/Resources/licences"
codesign --force --deep --sign - "$APP"
DMG="out/Frond-$VERSION-macos-$ARCH.dmg"
rm -f "$DMG"
STAGE=$(mktemp -d)
cp -R "$APP" LICENSE licences "$STAGE/"
ln -s /Applications "$STAGE/Applications"
hdiutil create -volname "Frond $VERSION" -srcfolder "$STAGE" -ov -format UDZO "$DMG"
echo "$DMG"
