#!/bin/sh
# Bazarish project (c) 2026
# curl -fsSL <where this lies>/install.sh | sudo sh -s -- <package>
# <package>: a URL or path of the bazarish-bot .deb; {arch} in it becomes this host's architecture.
set -eu

readonly kConfig=/etc/bazarish/bot.json
readonly kProgram=/usr/lib/bazarish-bot/bazarish-bot

fail() {
    printf 'bazarish-bot: %s\n' "$1" >&2
    exit 1
}

[ "$#" -eq 1 ] || fail "name the package: install.sh <URL or path of the .deb>"
[ "$(id -u)" -eq 0 ] || fail "run it as root"
command -v apt-get >/dev/null 2>&1 || fail "this installs on Debian only"

arch=$(dpkg --print-architecture)
case "$arch" in
    amd64 | arm64) ;;
    *) fail "no package is built for $arch" ;;
esac
package=$(printf '%s' "$1" | sed "s/{arch}/$arch/g")

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
deb="$work/bazarish-bot_$arch.deb"
case "$package" in
    https://* | http://*)
        command -v curl >/dev/null 2>&1 || fail "curl is needed to fetch the package"
        curl -fsSL --proto '=https,http' -o "$deb" "$package" || fail "the package did not download"
        ;;
    *)
        [ -f "$package" ] || fail "no file at $package"
        cp "$package" "$deb"
        ;;
esac
chmod 0644 "$deb"

printf 'Installing %s...\n' "$(dpkg-deb -f "$deb" Package) $(dpkg-deb -f "$deb" Version)"
DEBIAN_FRONTEND=noninteractive apt-get install -y -q "$deb" >/dev/null

systemctl is-active --quiet bazarish-bot.service || fail "the service did not start: journalctl -u bazarish-bot"
"$kProgram" --config "$kConfig" --invite
