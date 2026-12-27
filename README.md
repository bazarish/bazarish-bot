# Bazarish bot

Bazarish accounts that run as a service and answer a REST API. Automation
talks to that API and never to the protocol: a bot is written against
`POST /v1/messages`.

One daemon holds any number of accounts on one I2P router, like the desktop
client does. Each account is a **bot**, a **group** or a **seeder**. A group account
is a group or channel host (`docs-main/Groups.md`), run from the web interface; a
seeder keeps and seeds its users' torrents (`docs-main/Seeder.md`); a bot account is
driven by the REST API (see [docs/Design.md](docs/Design.md)).

It is self-hosting. The daemon carries the accounts' mailboxes and federates on
each account's own destination, so a bot depends on no one else's server for its
uptime - which is the whole point of running one.

| Face | For |
|---|---|
| REST API | the automation the administrators write |
| Management | the administrators: the accounts, their contacts, aliases and tokens, signing in elsewhere as one of them, moving them in and out, and the chats themselves; in the desktop client (New chat, Bots and groups) over I2P, or in a browser |

The REST API and the web interface are served over loopback by default. Everything the daemon needs is in one
document; it takes the path to that document and nothing else:

```
bazarish-bot --config /etc/bazarish/bot.json
```

The protocol is specified in the `docs-main` repository. The client core this
daemon is built on lives in `common-cpp` and is shared with the desktop client
(`client-qt`), so both speak the protocol through the same code.

## Installing

The package is one static program, built against musl, and runs on any Linux on
x86_64 or aarch64; it comes as deb and rpm with a systemd unit and as apk with an
OpenRC script. The installer checks the signature of the release's `setup.sh`,
which adds the signed Bazarish repository to apt, dnf, zypper or apk, whichever the
system has, and installs the package; later upgrades come with the system's own:

```
curl -fsSL https://bazarish.org/install-bot.sh | sudo bash
```

The package owns the program and its init file and nothing else. On first install
it writes `/etc/bazarish/bot.json` from the template, creates the `bazarish` user,
starts the service and prints an administrator invitation: a link and its QR
code; an upgrade replaces the program, keeps the config and the state in
`/var/lib/bazarish`, and restarts the service if it is enabled.

To build the packages yourself, in the builder of `bazarish-server`:

```
git clone --recursive https://github.com/bazarish/bazarish-bot
podman build -t localhost/bazarish-static bazarish-bot/bazarish-server/packaging/static
podman run --rm -v $PWD/bazarish-bot:/src localhost/bazarish-static sh -c \
    'bash /src/bazarish-server/packaging/static/build.sh /src /src/build &&
     bash /src/packaging/pack.sh /src /src/build /src/out'
```

The embedded router is always built in and carries every account in the
daemon; a daemon that borrows a router already running on the host over SAM
says so in its interface.

An invitation for an administrator, valid once and for ten minutes, is made by
the running host: `--invite` asks it over `listen` and does not start a host of
its own, so the service runs first with the same config:

```
sudo -u bazarish /usr/libexec/bazarish-bot/bazarish-bot --config /etc/bazarish/bot.json --invite
```

Open the link in the desktop client, or scan its QR code there (Settings,
My servers, Add your own server). The client signs in with the open account's key and
lists the server; further administrators are invited from the client or the
web interface.

The web interface listens on loopback; edit `listen` in `/etc/bazarish/bot.json`
and restart the service to open it elsewhere. It signs in with the same keys:
sign the challenge it shows with an administrator's key in the desktop client.
On a host with no administrator, the first sign-in also asks for the token in
`manage.token` of the state directory, and its key becomes the administrator.

Every administrator manages every account, and an account file here carries no
passphrase: the host is the account's server.

## One device per account

The daemon is the server of every account it holds and runs each one on its
own, so it sends nothing to an account's own mailbox for other devices: no
copies of what it sent, no address book, no read marks, no `device.*` traffic.
An account comes in and goes out as a `.bazarish` backup, the same file the
desktop client uses. The backup moves the account; one account is served from
one place, and the interface says so where it offers the export.

## Documents

| Document | Subject |
|---|---|
| [docs/Api.md](docs/Api.md) | The REST API a bot is written against |
| [docs/Design.md](docs/Design.md) | How the daemon is put together and why |

## Is AI allowed?

Yes, and it is strongly encouraged. Two things are forbidden. Comments in code that explain
the obvious: they are the first thing to fall out of step with the code when it changes.
Naming an AI as an author or co-author of a commit: the project is no place to advertise AI
companies. Pull requests are considered only when agreed on beforehand and with a guarantee
that the result was checked by hand.

## License

GPL-3.0, see `LICENSE`. The `common` submodule is MIT.
