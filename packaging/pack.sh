#!/bin/bash
# Bazarish project (c) 2026
# Runs inside the static builder after build.sh: pack.sh <source tree> <build dir> <output dir>.
set -euo pipefail
umask 022

readonly kSource=$(realpath "${1:?usage: pack.sh <source tree> <build dir> <output dir>}")
readonly kBuild=$(realpath "${2:?usage: pack.sh <source tree> <build dir> <output dir>}")
mkdir -p "${3:?usage: pack.sh <source tree> <build dir> <output dir>}"
readonly kOut=$(realpath "$3")
readonly kPackage=bazarish-bot
case $(uname -m) in
    x86_64) readonly kArch=amd64 ;;
    aarch64) readonly kArch=arm64 ;;
    *) echo "pack.sh: no package is made for $(uname -m)" >&2; exit 1 ;;
esac

. "$kSource/bazarish-server/packaging/static/packlib.sh"
cd "$kSource"
packVersion
readonly kStage=$kBuild/package
rm -rf "$kStage"

readonly kProgram=/usr/libexec/$kPackage/bazarish-bot
stripInto "$kBuild/bazarish-bot" "$kStage/payload$kProgram"
mkdir -p "$kStage/payload/usr/libexec/$kPackage/web" "$kStage/payload/usr/bin"
cp -r web/. "$kStage/payload/usr/libexec/$kPackage/web/"
ln -s "../libexec/$kPackage/bazarish-bot" "$kStage/payload/usr/bin/bazarish-bot"
install -D -m 0644 config.example.json "$kStage/payload/usr/share/$kPackage/bot.json"
install -D -m 0644 README.md "$kStage/payload/usr/share/doc/$kPackage/README.md"
install -D -m 0644 LICENSE "$kStage/payload/usr/share/doc/$kPackage/LICENSE"
install -D -m 0644 packaging/THIRD-PARTY-NOTICES.txt "$kStage/payload/usr/share/doc/$kPackage/THIRD-PARTY-NOTICES.txt"
install -D -m 0644 packaging/bazarish-bot.service "$kStage/systemd/bazarish-bot.service"
mkdir -p "$kStage/openrc"
openRcScript "$kStage/openrc/bazarish-bot" "Bazarish bot" "$kProgram" bot.json bazarish-bot ":" \
    /var/lib/bazarish/bot/manage.token
hookSet "$kStage/hooks" "" packaging/hooks/postinstall.sh packaging/hooks/preremove.sh
nfpmPack "$kPackage" "$kStage" "$kStage/hooks" "$kOut" "Bazarish accounts that run as a service" \
    "Bots and groups on one embedded I2P router, a REST API for automation and a web interface for the operator." ca-certificates
ls -la "$kOut"
