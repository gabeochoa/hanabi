#!/bin/bash
set -euo pipefail

[[ $# -eq 6 ]] || { echo "usage: $0 app binary resources plist version butterfly" >&2; exit 2; }
app=$1
binary=$2
resources=$3
plist=$4
version=$5
butterfly=$6

plist_value() {
    /usr/libexec/PlistBuddy -c "Print :$1" "$plist"
}

app_name=$(plist_value CFBundleDisplayName)
executable_name=$(plist_value CFBundleExecutable)
[[ "$app" == *.app && "$(basename "$app")" == "$app_name.app" ]] || {
    echo "bundle path must end in $app_name.app: $app" >&2
    exit 2
}
[[ -f "$binary" && -d "$resources" && -f "$plist" && -f "$butterfly" ]] || {
    echo "packaging input is missing" >&2
    exit 2
}

rm -rf "$app"
mkdir -p "$app/Contents/MacOS" "$app/Contents/Resources" "$app/Contents/Helpers"
install -m 0755 "$binary" "$app/Contents/MacOS/$executable_name"
# Butterfly ships as the one standard-library script it is. The client
# starts ../Helpers/butterfly when nobody named an address, and that
# path is deliberately the only place it looks: a binary in output/
# has no Helpers directory beside it, so gates and captures can never
# pick a service up by accident. The system interpreter is named
# outright, because a bundle launched from Finder inherits a PATH that
# says nothing about which python3 its reader develops with.
{ printf '#!/usr/bin/python3\n'; tail -n +2 "$butterfly"; } > "$app/Contents/Helpers/butterfly"
chmod 0755 "$app/Contents/Helpers/butterfly"
rsync -a --delete --exclude '/macos/branding.json' --exclude '/macos/Info.plist' \
    "$resources/" "$app/Contents/Resources/"
cp "$plist" "$app/Contents/Info.plist"
/usr/libexec/PlistBuddy -c "Set :CFBundleShortVersionString $version" "$app/Contents/Info.plist"

exe="$app/Contents/MacOS/$executable_name"
deps=$(otool -L "$exe" | awk 'NR > 1 {print $1}' | grep -E '/lib(ssl|crypto)\.[^/]*\.dylib$' || true)

if [[ -n "$deps" ]]; then
    mkdir -p "$app/Contents/Frameworks" "$app/Contents/Resources/licenses"
    while IFS= read -r dep; do
        [[ -n "$dep" ]] || continue
        cp -L "$dep" "$app/Contents/Frameworks/$(basename "$dep")"
        install_name_tool -change "$dep" "@rpath/$(basename "$dep")" "$exe"
    done <<< "$deps"
    for dylib in "$app"/Contents/Frameworks/*.dylib; do
        install_name_tool -id "@rpath/$(basename "$dylib")" "$dylib"
        while IFS= read -r dep; do
            case "$dep" in
                */libssl.*.dylib|*/libcrypto.*.dylib)
                    install_name_tool -change "$dep" "@rpath/$(basename "$dep")" "$dylib"
                    ;;
            esac
        done < <(otool -L "$dylib" | awk 'NR > 1 {print $1}')
        codesign --force --sign - --timestamp=none "$dylib"
    done
    install_name_tool -add_rpath '@executable_path/../Frameworks' "$exe"
    openssl_prefix=$(brew --prefix openssl@3 2>/dev/null || true)
    if [[ -n "$openssl_prefix" && -f "$openssl_prefix/LICENSE.txt" ]]; then
        cp "$openssl_prefix/LICENSE.txt" "$app/Contents/Resources/licenses/OpenSSL.txt"
    fi
fi

# Helpers are code as far as the bundle signature is concerned, script
# or not, so this one is signed before the bundle is sealed over it.
codesign --force --sign - --timestamp=none "$app/Contents/Helpers/butterfly"
codesign --force --sign - --timestamp=none "$exe"
codesign --force --sign - --timestamp=none "$app"
codesign --verify --deep --strict "$app"
