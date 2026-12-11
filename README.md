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

Debian 13 is the platform this is built and tested on, and the only one it is
offered for. Every release carries a package for amd64 and arm64, in the
Bazarish package repository:

```
curl -fsSL https://bazarish.org/deb/setup.sh | sudo bash && sudo apt install bazarish-bot
```

`packaging/install.sh` installs a package from a URL or a path instead:

```
curl -fsSL <install.sh URL> | sudo sh -s -- <package URL or path, {arch} for the architecture>
```

The package owns the program and its unit and nothing else. On first install it
writes `/etc/bazarish/bot.json` from the template, creates the `bazarish` user,
starts the service and prints an administrator invitation: a link and its QR
code; an upgrade replaces the program, keeps the config and the state in
`/var/lib/bazarish`, and restarts the service, starting it if it was stopped.

To build it yourself:

```
apt install build-essential cmake ninja-build git libssl-dev zlib1g-dev \
            libboost-dev libboost-program-options-dev libsqlcipher-dev \
            libqrencode-dev libopus-dev libicu-dev dpkg-dev python3 pkg-config
git clone --recursive https://github.com/bazarish/bazarish-bot
cd bazarish-bot && packaging/deb/build.sh out
```

The embedded router is always built in and carries every account in the
daemon; a daemon that borrows a router already running on the host over SAM
says so in its interface.

An invitation for an administrator, valid once and for ten minutes:

```
sudo -u bazarish /usr/lib/bazarish-bot/bazarish-bot --config /etc/bazarish/bot.json --invite
```

Open the link in the desktop client, or scan its QR code there (New chat,
Bots and groups, plus). The client signs in with the open account's key and
lists the server; further administrators are invited from the client or the
web interface.

The web interface listens on loopback; edit `listen` in `/etc/bazarish/bot.json`
and restart the service to open it elsewhere. It signs in with the same keys:
sign the challenge it shows with an administrator's key in the desktop client.
On a host with no administrator, the first key to sign in becomes one.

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

## License

GPL-3.0, see `LICENSE`. The `common` submodule is MIT.
