readonly kConfig=/etc/bazarish/bot.json
readonly kProgram=/usr/lib/bazarish-bot/bazarish-bot

case "$1" in
    abort-*) exit 0 ;;
esac
addServiceUser
if [ ! -d /etc/bazarish ]; then
    install -d -o root -g bazarish -m 0770 /etc/bazarish
fi
if [ ! -e "$kConfig" ]; then
    install -o bazarish -g bazarish -m 0600 /usr/share/bazarish-bot/bot.json "$kConfig"
fi
if [ ! -d /var/lib/bazarish-bot-files ]; then
    install -d -o bazarish -g bazarish -m 0750 /var/lib/bazarish-bot-files
fi
reloadUnits
if ! isFirstInstall "$@"; then
    restartIfEnabled bazarish-bot
    exit 0
fi
if [ "$(initSystem)" = none ]; then
    exit 0
fi
enableService bazarish-bot
if ! runuser -u bazarish -- "$kProgram" --config "$kConfig" --invite; then
    echo "bazarish-bot: no invitation yet; make one with" \
        "bazarish-bot --config $kConfig --invite" >&2
fi
