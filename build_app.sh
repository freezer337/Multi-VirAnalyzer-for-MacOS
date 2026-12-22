#!/bin/bash
# Builds build/Scopelet.app (with libusb bundled inside) and build/isdsctl.
# Needs: Xcode Command Line Tools (xcode-select --install) and Homebrew libusb (brew install libusb).
set -euo pipefail
cd "$(dirname "$0")"

BREW=$(brew --prefix 2>/dev/null || true)
LIBUSB=""
for p in "$BREW/opt/libusb/lib/libusb-1.0.0.dylib" /opt/homebrew/opt/libusb/lib/libusb-1.0.0.dylib /usr/local/opt/libusb/lib/libusb-1.0.0.dylib; do
    [ -f "$p" ] && { LIBUSB="$p"; break; }
done
if [ -z "$LIBUSB" ]; then
    echo "libusb is missing. Install it with:  brew install libusb" >&2
    exit 1
fi

echo "==> compiling (release)"
swift build -c release
BIN=$(swift build -c release --show-bin-path)

APP=build/Scopelet.app
echo "==> assembling $APP"
rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Frameworks" "$APP/Contents/Resources"
cp "$BIN/Scopelet" "$APP/Contents/MacOS/Scopelet"
cp app/Info.plist "$APP/Contents/Info.plist"
cp app/Resources/AppIcon.icns "$APP/Contents/Resources/AppIcon.icns"

# Bundle libusb so the app keeps working without Homebrew.
LINKED=$(otool -L "$APP/Contents/MacOS/Scopelet" | awk '/libusb-1\.0/ {print $1; exit}')
cp -L "$LIBUSB" "$APP/Contents/Frameworks/libusb-1.0.0.dylib"
chmod u+w "$APP/Contents/Frameworks/libusb-1.0.0.dylib"
install_name_tool -id @rpath/libusb-1.0.0.dylib "$APP/Contents/Frameworks/libusb-1.0.0.dylib"
install_name_tool -change "$LINKED" @executable_path/../Frameworks/libusb-1.0.0.dylib "$APP/Contents/MacOS/Scopelet"

# Ad-hoc signature (required on Apple Silicon after install_name_tool).
codesign --force --sign - "$APP/Contents/Frameworks/libusb-1.0.0.dylib"
codesign --force --sign - "$APP"
codesign --verify --strict "$APP"

cp "$BIN/isdsctl" build/isdsctl
echo "==> done"
echo "    app: $APP      (drag it to /Applications, or: open $APP)"
echo "    cli: build/isdsctl info"
