# The REST API

Everything a bot does, it does here. The daemon holds the accounts; the
automation holds a token, and a token opens the one account it was issued for.

## Opening it

Every call carries the token in the Authorization header:

```
Authorization: Bearer <token>
```

Tokens are issued in the web interface, per account, under a name, and shown
once. The routes below have no account in them: the token says which. A call
with no token and a call with a token that is not one of this daemon's get
different errors:

```json
{"error": "the API is opened by a token in the Authorization header"}
{"error": "this token does not open the API"}
```

The API answers on the `listen` address of the config. An account can also be
given an I2P address of its own in the account's API section; the same routes
answer there, for that account's tokens only. A client with an I2P router reaches
it through the router's HTTP proxy:

```
curl -s -x http://127.0.0.1:4444 http://<address>.b32.i2p/v1/status \
  -H "Authorization: Bearer $TOKEN"
```

The management routes behind it are `POST` and `DELETE`
`/ui/accounts/<id>/api-address`; `GET /ui/accounts/<id>` names the address in
`apiAddress`, empty while there is none.

While the account is closed or still coming up, every route but `/v1/status`
answers `503` with the status in it: `{"error": "the account is not open: starting"}`.
The status is `starting`, `running`, `closed` or `failed: <reason>`. An account whose
database takes no writes, on a full disk for one, is `failed` until an administrator
starts it again.

Every refusal is `{"error": "<what was wrong>"}` under one of these codes:

| Code | When |
|---|---|
| `400` | the body or a parameter is not what the route takes, such as a `keep` that is not a whole number from 0 to 2147483647, or the account cannot do what it names, such as an edit of a message it did not send |
| `401` | no token, or a token that does not open the API |
| `404` | no such file, path or transfer |
| `409` | a route the account's kind does not take; a download onto a path that is taken, or of a file already on its way |
| `413` | a picture over its limit |
| `415` | a picture that is neither PNG nor JPEG |
| `429` | 64 event polls are held open already, or 4 by this account |
| `503` | the account is not open, or it closed while a poll waited |

## Routes

| Route | What it does | Answer |
|---|---|---|
| `GET /v1/status` | the account's `fingerprint`, `name`, `kind` (`bot`, `group` or `seeder`), `enabled`, `history`, `status`, `destination`, the id of the last event, `lastEventId`, and the `link` to I2P | the account |
| `POST /v1/status` | `{"enabled": false}` switches the account off, `{"enabled": true}` on; `{"history": false}` stops keeping history, `{"history": true}` keeps it (*An account without history*) | like `GET /v1/status` |
| `GET /v1/profile` | what contacts see of the account: its `name`, its text status `statusText`, and whether it has an `avatar` | `{"name": "...", "statusText": "...", "avatar": true}` |
| `POST /v1/profile` | `{"statusText": "..."}` sets the text status, `{"statusText": ""}` clears it | like `GET /v1/profile` |
| `GET /v1/profile/avatar` | the avatar picture, `404` without one | the picture's bytes |
| `POST /v1/profile/avatar` | `{"data": "<base64>"}` sets the avatar, a PNG or JPEG picture | `{"avatar": true}` |
| `DELETE /v1/profile/avatar` | removes the avatar | `{"avatar": false}` |
| `GET /v1/invite` | the invite URI to hand out to be added as a contact | `{"invite": "..."}` |
| `GET /v1/contacts` | the contacts, each with `pending` for a request not yet accepted, `accepting` while the acceptance is on its way, and `writable` for whether this account holds the pass that admits it to their mailbox | `[{"fingerprint", "name", "pending", "accepting", "writable"}]` |
| `POST /v1/contacts` | `{"invite": "...", "text": "..."}` or `{"alias": "!name", "text": "..."}` adds one, `text` optional; `{"accept": "<fingerprint>"}` accepts a request | `{"fingerprint": "..."}`; for `accept`, `{"accepted": "<fingerprint>"}` |
| `DELETE /v1/contacts/{fingerprint}` | removes a contact and revokes the pass it was issued, or declines a request; the conversation stays | `{"removed": "<fingerprint>"}` |
| `GET /v1/chats` | the newest line of every conversation, the newest conversation first | lines |
| `GET /v1/messages?peer=&before=&limit=` | a conversation, newest first (*Lines*) | lines |
| `POST /v1/messages` | `{"peer": "...", "text": "...", "replyTo": "<messageId>", "keyboard": [...]}`; `replyTo` and `keyboard` are optional, and a message with a keyboard takes no `replyTo` | `{"messageId": "..."}` |
| `POST /v1/pictures` | `{"peer": "...", "data": "<base64>", "name": "qr.png", "replyTo": "<messageId>"}` sends a picture; `name` and `replyTo` are optional | `{"messageId": "..."}` |
| `POST /v1/files` | `{"peer": "...", "path": "/var/lib/bazarish-bot-files/report.pdf", "replyTo": "<messageId>"}` sends a file on this host; `replyTo` is optional | `{"messageId": "..."}` |
| `POST /v1/downloads` | `{"peer": "...", "messageId": "...", "path": "/var/lib/bazarish-bot-files/received.pdf"}` fetches a file the peer sent into a path on this host | `{"messageId": "...", "path": "..."}` |
| `GET /v1/transfers` | every file transfer since the account opened | `{"transfers": [...]}`, each a transfer |
| `GET /v1/transfers/{messageId}?peer=` | how far one transfer has got | a transfer (*Files*) |
| `DELETE /v1/transfers/{messageId}?peer=` | stops a transfer under way | `{"cancelled": "<messageId>"}` |
| `POST /v1/menu` | `{"peer": "...", "items": [{"title": "Balance", "command": "balance"}]}` sets the commands this account offers that contact; `[]` takes them away | `{"sent": true}` or `{"sent": false}` |
| `POST /v1/forward` | `{"from": "<fingerprint>", "messageId": "...", "to": "<fingerprint>"}` sends a text message on, marked forwarded | `{"messageId": "<the new message>"}` |
| `POST /v1/messages/{id}` | `{"peer": "...", "text": "...", "keyboard": [...]}` revises a message this account sent; `keyboard` is optional (*Editing a message*) | `{"edited": "<id>"}` |
| `DELETE /v1/messages/{id}?peer=` | takes a message this account sent back, on both sides | `{"deleted": "<id>"}` |
| `POST /v1/reactions` | `{"peer": "...", "messageId": "...", "emoji": "👍"}`; an empty emoji takes it back | `{"ok": true}` |
| `POST /v1/receipts` | `{"peer": "...", "messageId": "..."}` tells the peer their message was read, and every earlier one with it | `{"ok": true}` |
| `POST /v1/chats/{fingerprint}/clear` | `{"everyone": true}` drops the conversation on both sides, `{"everyone": false}` only here | `{"cleared": "<fingerprint>"}` |
| `GET /v1/chats/{fingerprint}/timer` | the conversation's auto-delete timer; `0` is off | `{"seconds": 3600}` |
| `POST /v1/chats/{fingerprint}/timer` | `{"seconds": 86400}` sets the timer on both sides, `{"seconds": 0}` turns it off | `{"seconds": 86400}` |
| `GET /v1/storage` | the size of the account's database, `fileBytes`, and how much of it is free pages, `freeBytes` | `{"fileBytes": ..., "freeBytes": ...}` |
| `POST /v1/storage/compact` | rewrites the database without its free pages | like `GET /v1/storage` |
| `POST /v1/chats/{fingerprint}/trim` | `{"keep": 100}` keeps the newest 100 lines of the conversation and deletes the rest, here only | `{"removed": <lines deleted>}` |
| `POST /v1/storage/trim` | `{"keep": 100}` does the same in every conversation | `{"removed": <lines deleted in all>}` |
| `GET /v1/events?since=&wait=` | everything that happened after `since`, waiting up to `wait` seconds | `{"events": [...], "lastEventId": ...}` |

A group account answers `/v1/status`, the `/v1/profile` routes, the `/v1/storage`
routes and the `/v1/group` routes (*Groups*), and refuses every other route with `409`: its
members' posts it relays itself. A bot account refuses the `/v1/group` routes
with `409`. The `/v1/seeder` routes answer only for a seeder account (*Seeders*).

### Switching the account off

```bash
curl -s -X POST -H "Authorization: Bearer $TOKEN" -H "Content-Type: application/json" \
  -d '{"enabled": false}' http://127.0.0.1:8450/v1/status
```

```json
{"fingerprint": "o2n663nl...", "name": "probe", "kind": "bot", "enabled": false,
 "history": true, "status": "closed", "destination": "", "lastEventId": 0,
 "link": {"transport": "embedded", "running": true, "online": true}}
```

A switched-off account stays off after a restart, until it is switched on here or
in the web interface. Its I2P address goes down, and nothing reaches the account
while it is off. Switched on, it comes back at the same address.

`link` is the daemon's router, shared by every account on this host. `transport`
is `embedded` or `sam`. `online` with the embedded router means it knows other
routers and holds outbound tunnels. `online` with `sam` means the external
router's SAM bridge answers.

### Sending

```bash
curl -s -X POST http://127.0.0.1:8450/v1/messages \
  -H "Authorization: Bearer $TOKEN" -H 'Content-Type: application/json' \
  -d '{"peer": "<fingerprint>", "text": "hello"}'
```

```json
{"messageId": "5373671a07d8b517"}
```

An inline keyboard is rows of buttons, each with a `text` and either a `data`
(the peer's tap sends a `bot.callback` back) or a `command`:

```json
{"peer": "...", "text": "Pick one:",
 "keyboard": [[{"text": "Ping", "data": "ping"}, {"text": "Help", "command": "help"}]]}
```

### Sending a picture

```bash
curl -s -X POST http://127.0.0.1:8450/v1/pictures \
  -H "Authorization: Bearer $TOKEN" -H 'Content-Type: application/json' \
  -d "{\"peer\": \"<fingerprint>\", \"name\": \"qr.png\", \"data\": \"$(base64 -w0 qr.png)\"}"
```

```json
{"messageId": "a1c3f0e29b4d7765"}
```

A picture travels inside the message, so it has a limit: the decoded bytes are at
most **504732 bytes**, what the 512 KiB message leaves for media once everything
else it may carry is counted, the same cap the client's composer shrinks a photo to. The daemon does
not shrink or re-encode anything; a larger picture is refused with `413`.

Only PNG and JPEG are taken, told by their first bytes rather than by any field
of the request; anything else is refused with `415`, and `data` that is not
base64 with `400`. `name` is kept when it is a plain file name of at most 128
bytes, and becomes `picture.png` or `picture.jpg` otherwise. The line it leaves
in the conversation has the type `image` and the name as its text.

### Files

A file of at most 504732 bytes travels inside its message, like a picture. A larger
file is sent as an encrypted torrent: the message names it with its name, size, type and
SHA-256, and this account seeds it over I2P (`docs-main`, `api/FileTransfer.md`).
Either way a file of any size is sent by naming it, and the daemon picks the way by the
size it reads:

```bash
curl -s -X POST http://127.0.0.1:8450/v1/files \
  -H "Authorization: Bearer $TOKEN" -H 'Content-Type: application/json' \
  -d '{"peer": "<fingerprint>", "path": "/var/lib/bazarish-bot-files/report.pdf"}'
```

```json
{"messageId": "9f1c0a77e2d34b58"}
```

The path is absolute and names a regular file on this host; otherwise the answer is
`400` or `404`. A path that leads through a symbolic link is refused with `400`, and one
among the files of a Bazarish service - under `/var/lib/bazarish`, `/etc/bazarish` or this
daemon's own state and configuration - with `403`, for reading and for writing alike. The
file itself is opened without following a link, and only a regular file is read. A file
carried in a message is written by creating it at the path: if something took the path
meanwhile, the download fails. The
package makes `/var/lib/bazarish-bot-files` for the files bots exchange. A file carried
in the message is read once and kept with the message. A
larger one is seeded from that path, so it stays there, unchanged, while it is seeded.

A file that comes in is a line of the type `file`:

```json
{"id": 7, "messageId": "4c2e81d07a5b9f13", "outgoing": false, "type": "file",
 "text": "report.pdf", "file": {"name": "report.pdf", "size": 3145728,
 "mime": "application/pdf", "sha256": "5d41..."}}
```

`mime` and `sha256` are what the sender announced. A file that came inside its message
is already here and a download writes it out at once, its transfer `done` straight away;
for an announced one nothing is fetched until it is asked for:

```bash
curl -s -X POST http://127.0.0.1:8450/v1/downloads \
  -H "Authorization: Bearer $TOKEN" -H 'Content-Type: application/json' \
  -d '{"peer": "<fingerprint>", "messageId": "4c2e81d07a5b9f13", "path": "/var/lib/bazarish-bot-files/received.pdf"}'
```

The path is absolute, its directory exists, it passes the rules of a file sent, and
nothing is there yet: what is already at a path is never written over, and the answer is
`409`. The bytes gather in
`<path>.part`, and the file appears at the path once it is whole and its SHA-256 is the
announced one; the line's `file` then carries that `path`. A download already under way
for the message is also `409`.

```bash
curl -s "http://127.0.0.1:8450/v1/transfers/4c2e81d07a5b9f13?peer=<fingerprint>" \
  -H "Authorization: Bearer $TOKEN"
```

```json
{"peer": "...", "messageId": "4c2e81d07a5b9f13", "direction": "receive", "state": "running",
 "stage": "receiving", "bytes": 1048576, "total": 3145728, "path": "/var/lib/bazarish-bot-files/received.pdf"}
```

`state` is `requested`, `running`, `done`, `failed` (with an `error`) or `stopped`; `stage`
names the step it is at. `bytes` and `total` count the file's bytes. Each change of `state` is an event of the kind `transfer`
carrying the new state, so a long poll waits for `done` without asking. A file this
account sent shows the same while the peer fetches it, with the `direction` `send`; its
`stage` is `seeding`, `not-seeded`, `file-missing` or `file-changed` between fetches. A sent file is seeded
for an hour, and again for an hour whenever its recipient asks for it.
Transfers are remembered from the moment the account opens.

### The menu

```bash
curl -s -X POST http://127.0.0.1:8450/v1/menu \
  -H "Authorization: Bearer $TOKEN" -H 'Content-Type: application/json' \
  -d '{"peer": "<fingerprint>", "items": [{"title": "Balance", "command": "balance"}]}'
```

```json
{"sent": true}
```

A menu is the list of commands a contact's client shows above the chat; a press
sends the command as a `/name` line. The daemon keeps one menu per contact and
sends it under a fresh random id when the items change; the same items again
answer `"sent": false` and send nothing. The limits are the protocol's
(`docs-main` `Bots.md`): at most 32 items, a title of 1 to 32 characters of plain
text, a command of 1 to 32 of `a-z`, `0-9` and `_` with no slash. Anything else
is refused with `400`.

Every message a contact writes names the menu it holds. When a message names none
or another one, the daemon sends the menu again at once, before the message
reaches the event stream, and logs it; a bot does nothing for that.

### Waiting for something to happen

```bash
curl -s "http://127.0.0.1:8450/v1/events?since=$LAST&wait=60" \
  -H "Authorization: Bearer $TOKEN"
```

```json
{"events": [ ... ], "lastEventId": 42}
```

The daemon holds the request open until there is something after `since` or the
wait is up, so a loop over this neither spins nor lags. `wait` is 30 seconds when
it is not given and at most 60; `0` answers at once. Pass the `lastEventId`
you were given as the next `since`; start at `0` to be handed everything the
daemon remembers: every event of an account that keeps its history, a day of them
for one that does not (*An account without history*). One answer carries at most
500 events, oldest first; the next poll gets the rest at once.

The daemon holds at most 64 polls open, across all its accounts; one more is
refused with `429`. A poll the account's closing ends is answered with `503`.

An event says what happened, and to which message:

```json
{"id": 42, "kind": "message", "peer": "<fingerprint>",
 "messageId": "4054cd273aa34b4b", "type": "text", "text": "hello",
 "actor": "<fingerprint>", "sentAt": 1787932486147}
```

An event carries `id`, `kind` and `peer`, and, where the kind has them,
`messageId`, `type`, `text`, `actor`, `sentAt`, `author` and `fromHost`; a `timer`
carries `seconds` in place of `text`. For a `message`, `type` is the line's type,
`sentAt` is when it was sent in Unix milliseconds, and `actor` is the peer when the
line came from them; a line this account sent has no `actor`. In a group the peer is
the group, so a `message` from it names who wrote it: `author` is that member's
name in the group, and `fromHost` is true when the group itself posted it. An event carries no
`replyTo`: what a `bot.callback` pressed is on its line.

`kind` is one of `message`, `edit`, `delete`, `reaction`, `receipt`, `status`,
`transfer`, `timer` or `chat-cleared`. Only a `message` is a new line; the others are about a line that is already there,
so a bot that keeps its own copy applies them to it. Read the conversation back
with `GET /v1/messages` and each line carries its reactions and whether it has
been edited:

```json
{"id": 5, "messageId": "b69ccb66654dd3fb", "outgoing": false, "type": "text",
 "text": "123", "edited": false, "reactions": [{"reactor": "me", "emoji": "👍"}]}
```

A reaction's `reactor` is `me` for this account's own, and the peer's
fingerprint for theirs.

### Lines

`GET /v1/messages` reads a conversation newest first: `limit` lines, 50 when it is
not given and at most 500, and with `before` only the lines whose `id` is below
it, so the `id` of the last line of one page is the `before` of the next.

```json
{"id": 12, "peer": "<fingerprint>", "outgoing": true, "type": "text", "text": "Pick one:",
 "sentAt": 1787932486147, "edited": false, "status": "delivered",
 "messageId": "5373671a07d8b517", "keyboard": [[{"text": "Ping", "data": "ping"}]]}
```

| Field | What it is |
|---|---|
| `id` | the line's place in this account's store; `before` takes it |
| `peer` | the contact the conversation is with |
| `outgoing` | true for a line this account sent |
| `type` | the line's type, below |
| `text` | the text; for a `file` or `video`, its name |
| `sentAt` | when it was sent, in Unix milliseconds |
| `edited` | whether it was revised |
| `status` | on a line this account sent: `sending`, `delivered`, `read` or `failed` (*Sending in bulk*) |
| `messageId` | the end-to-end id the other routes name the message by |
| `replyTo` | the `messageId` the line answers; on a `bot.callback`, the message whose keyboard was pressed |
| `keyboard` | the inline keyboard it carries |
| `reactions` | `[{"reactor": ..., "emoji": ...}]` |
| `file` | on a `file` or `video`: `name`, `size`, `mime`, `sha256` and `path`, where it was sent from or downloaded to |
| `author` | in a group: the name of the member who wrote the line |
| `fromHost` | in a group: true when the group itself posted the line |

A field with nothing in it is left out, except `id`, `peer`, `outgoing`, `type`,
`text`, `sentAt` and `edited`.

| Type | The line |
|---|---|
| `text` | a text message |
| `image`, `audio`, `video`, `file` | a picture, a voice note, a video, a file |
| `contact.request` | a contact request, with the text that came with it |
| `bot.command` | a command: `text` is `/` and its name, then a space and its arguments when there are any, as in `/balance usd` |
| `bot.callback` | a press on a keyboard button: `text` is the button's `data`, `replyTo` the `messageId` of the message the keyboard is on |
| `system` | a note of the account's own: a letter from the peer that could not be read ("A message could not be read"), an accepted contact request, a cleared chat, a timer change |
| `unsupported` | a message of a type this daemon does not know; `text` names the type |

A bot answering commands watches for `bot.command` and for text beginning with a
slash, which the protocol says are two spellings of one thing.

## Groups

A group is an account of its own kind, made in the web interface. A token
issued for it opens the routes below; the web interface's group tabs call the
same ones.

| Route | What it does | Answer |
|---|---|---|
| `GET /v1/group` | the settings, how many members are in each state, and how many requests to join wait | `{"config": {...}, "states": {"member": 12, ...}, "requests": 2}` |
| `POST /v1/group` | changes the settings named in the body, any of them | the settings |
| `GET /v1/group/members` | every member | `[{"fingerprint", "name", "state", "admin", "contactable", "joinedAt", "offlineSince"}]` |
| `POST /v1/group/members` | `{"fingerprint": "...", "action": "..."}`, the action one of `admin`, `unadmin`, `exclude`, `block`, `unblock`, `contactable`, `uncontactable` | every member |
| `GET /v1/group/requests` | the requests to join that wait for a decision, each with the text that came with it | `[{"number", "fingerprint", "name", "intro", "at"}]` |
| `POST /v1/group/requests` | `{"number": 3, "allow": true}` lets the applicant in, `"allow": false` turns them away | `{"ok": true}` |
| `GET /v1/group/posts?limit=` | the newest posts, newest first | `[{"id", "authorName", "type", "text", "sentAt", "edited", "deleted", "fromHost", "reactions"}]` |
| `POST /v1/group/posts` | `{"text": "..."}` posts as the group itself | `{"id": "..."}` |
| `DELETE /v1/group/posts/{id}` | deletes a post for every member | `{"ok": true}` |

The settings:

| Field | Values |
|---|---|
| `kind` | `group`: every member posts; `channel`: only admins post |
| `joinMode` | `open`: anyone who adds the group joins; `approval`: an admin lets each applicant in |
| `historySize` | how many recent posts a newcomer receives, `0` or more; with history off it also sets the buffer the group keeps, which is never shorter than ten posts (*An account without history*) |
| `contactRequests` | `true` lets members ask each other to be contacts |
| `language` | the language of the texts the group sends its members: `en`, `ru`, `es`, `zh` or `ar` |
| `timer` | the auto-delete timer members' devices apply, in seconds: `0` (off), `3600`, `86400`, `604800` or `2592000` |

A member's `state` is `naming` while they choose a name, `pending` while their
request to join waits, `member`, `left` (left or excluded; writing to the group
brings them back) or `banned` (blocked; `unblock` makes them `left`). An
admin is a member with `admin` true. A request is decided once: by this route,
in the web interface, or by an admin's buttons in the chat, whichever comes
first.

A post from `POST /v1/group/posts` goes to every member, admins included, and
members see it with no author above it: the group itself is speaking.
`fromHost` marks such posts in the list. It takes the markup below. A post
that does not fit one message is refused with `400`.

```bash
curl -s -X POST http://127.0.0.1:8450/v1/group/posts \
  -H "Authorization: Bearer $TOKEN" -H 'Content-Type: application/json' \
  -d '{"text": "**Tonight** at eight."}'
```

```json
{"id": "5373671a07d8b517"}
```

```bash
curl -s -X POST http://127.0.0.1:8450/v1/group \
  -H "Authorization: Bearer $TOKEN" -H 'Content-Type: application/json' \
  -d '{"joinMode": "approval", "historySize": 20}'
```

```json
{"kind": "group", "joinMode": "approval", "historySize": 20,
 "contactRequests": true, "language": "en", "timer": 0}
```

## Seeders

A seeder is an account of its own kind, made in the web interface
(`docs-main/Seeder.md`). It keeps and seeds the torrents its users send, holding no
key, and answers the bot routes as well, messages included. A token issued for it
also opens:

| Route | What it does | Answer |
|---|---|---|
| `GET /v1/seeder` | the settings and every user | `{"config": {...}, "users": [...]}` |
| `POST /v1/seeder` | `{"autoAccept": true, "defaultQuota": <bytes>, "defaultFileLimit": <files>}`, any of them | the settings |
| `POST /v1/seeder/users` | `{"fingerprint": "...", "service": "active"}` serves a user, `"suspended"` stops serving, `"pending"` puts the user back to wait; `{"fingerprint": "...", "quota": <bytes>}` sets the quota and `"fileLimit": <files>` the most files the user may hold, deleting the user's least wanted files that no longer fit | every user |
| `DELETE /v1/seeder/users/{fingerprint}` | removes the user, every file of theirs and the contact | `{"removed": "..."}` |

A user row is `{"fingerprint", "service", "quota", "fileLimit", "used", "files",
"seeding", "timerSeconds", "host", "since"}`: `seeding` counts the files whole and seeded,
`timerSeconds` is the auto-delete timer the user set in the chat, and `host` the
b32 the user's files are seeded from. A new user waits as `pending`, or is served
at once with `autoAccept`, and gets `defaultQuota` and `defaultFileLimit`. A quota is
at most 2^63-1 bytes and a file limit at most 100000 files; a body with a value out
of range, or not a whole number, changes nothing.

```bash
curl -s -X POST http://127.0.0.1:8450/v1/seeder/users \
  -H "Authorization: Bearer $TOKEN" -H 'Content-Type: application/json' \
  -d '{"fingerprint": "'"$USER_FP"'", "service": "active", "quota": 53687091200}'
```

## A bot in ten lines

```bash
TOKEN=...; SINCE=0
while :; do
  ANSWER=$(curl -s "http://127.0.0.1:8450/v1/events?since=$SINCE&wait=60" \
           -H "Authorization: Bearer $TOKEN")
  SINCE=$(echo "$ANSWER" | jq -r .lastEventId)
  echo "$ANSWER" | jq -c '.events[] | select(.kind == "message" and .actor == .peer)
                          | {peer, text: ("you said: " + .text)}' |
  while read -r REPLY; do
    curl -s -X POST http://127.0.0.1:8450/v1/messages \
      -H "Authorization: Bearer $TOKEN" -H 'Content-Type: application/json' \
      -d "$REPLY" > /dev/null
  done
done
```

## Sending in bulk

A bot that sends notices rather than answers has one thing to watch, and it is
visible here.

**Admission.** A message is admitted to a mailbox by the **pass** its owner
issued this account when they accepted the contact. A pass is one per
correspondent and does not run down: `GET /v1/contacts` answers `writable` and
that is the whole of it.

```json
[{"fingerprint": "...", "name": "alice", "pending": false, "accepting": false, "writable": true}]
```

`writable` is false while a contact request has not been accepted, and after the
correspondent revokes what they issued - at which point sends to them fail and
keep failing, because only they can admit this account again.

**Contact requests.** A request arrives as a `message` event whose line has the type
`contact.request`. `POST /v1/contacts` with `accept` answers it, and
`DELETE /v1/contacts/{fingerprint}` declines it. A bot accepts
requests automatically as they arrive unless that is switched off in the panel.
Adding a contact answers once their card is found; the request then travels on its
own, and a definite refusal takes the contact back.

**Delivery.** `POST /v1/messages` answers as soon as the message is in the
account's outbox; the account delivers it from there in the background, as the
desktop client does, and keeps it there across a restart until the recipient's
server signs for it or refuses it (`docs-main/Messages.md`). What became of it is
on the line and in the feed:

```json
{"id": 12, "messageId": "5373671a07d8b517", "outgoing": true, "text": "notice",
 "status": "delivered"}
```

`status` is `sending` while the message is in the outbox, `delivered` once the
recipient's server has signed for it, `read` once the recipient's read receipt
covers it, or `failed` when that server refused it or the message never reached
the outbox. A change to `delivered` or `failed` is an event of kind
`status`; its text is the status, and for a failure `failed: <reason>`. A read
one is an event of kind `receipt`, so a long poll sees both without re-reading
the conversation.

## Editing a message

`POST /v1/messages/{id}` with `{"peer": "<fingerprint>", "text": "..."}` replaces
the text of a message this account sent, on both sides, and marks it edited. The
keyboard goes with the edit: `keyboard` given as rows replaces it, `[]` removes
it, and a message edited with no `keyboard` keeps the one it has. A bot answers
a `bot.callback` by editing the message the callback's `replyTo` names:

```bash
curl -s -X POST http://127.0.0.1:8450/v1/messages/5373671a07d8b517 \
  -H "Authorization: Bearer $TOKEN" -H 'Content-Type: application/json' \
  -d '{"peer": "<fingerprint>", "text": "Pinged.", "keyboard": []}'
```

```json
{"edited": "5373671a07d8b517"}
```

When the peer edits one of theirs, it arrives as an event of kind `edit` naming
the `messageId`, with the new text.

## Taking things back

`DELETE /v1/messages/{id}?peer=<fingerprint>` removes a message this account
sent, on both sides, leaving no tombstone. When the *peer* takes one of theirs
back, it arrives as an event of kind `delete` naming the `messageId`, and the
line is gone from the conversation.

`POST /v1/chats/{fingerprint}/clear` with `{"everyone": true}` asks the peer to
drop the whole conversation and drops this side of it at once; the far side
honours it the way every client does. `{"everyone": false}` drops it here only.
Either way its pictures and voice notes go with it. When the peer asks the same
of this account, the conversation here is dropped and an event of kind
`chat-cleared` says so.

## Auto-delete timer

A conversation can carry a timer after which its messages are deleted. The timer
is one of `0` (off), `3600`, `86400`, `604800` or `2592000` seconds; any other value
is refused with `400`. `POST /v1/chats/{fingerprint}/timer` with `{"seconds": 86400}`
sets it on both sides, the way a client does; a group account has no timer.

Either side's change arrives as an event of kind `timer`, with the new value in
`seconds`; `actor` names the peer when they changed it:

```json
{"id": 31, "kind": "timer", "peer": "<fingerprint>", "messageId": "9d2c4e1a7b3f0658",
 "seconds": 3600, "actor": "<fingerprint>"}
```

A message this account sends is deleted that many seconds after it was sent; a
message from the peer, that many seconds after `POST /v1/receipts` marks it read.
The account's upkeep removes them (`Design.md`, The API), and each deleted
message is an event of kind `delete` with its `messageId`. The events that carried
the message stay under their ids with an empty text, as after any deletion. The timer deletes only here: the peer's copy follows
the peer's own timer.

## An account without history

An account keeps its conversations unless history is off for it: `POST /v1/status`
with `{"history": false}`, the switch on its page in the web interface, or
`"history": false` in its entry in `settings.json`, in the daemon's state
directory. It takes effect without a restart and deletes what is already stored.

A bot without history keeps a line only until its event is in the feed:
`GET /v1/messages` and `GET /v1/chats` answer nothing, and the routes that find a
message by its `messageId` - an edit, a delete, a forward, a download - do not
find it. A bot that edits its own messages needs history. The callback's
`replyTo` is on its line, so this account does not learn which message a press
was on. The feed is kept for a day, and a message that
arrives twice is recognised by it.

A group without history keeps a buffer of posts: the ones a newcomer receives
(`historySize`), everything a member whose cursor is behind them has not taken
yet, and the last ten posts in any case - by them the group tells a post it has
already taken in from a new one, so `historySize` below ten, `0` included, takes
nothing away from that memory. What falls behind all three is deleted. A member
who takes no delivery for 30 days leaves, a full mailbox included, so a silent
member holds the buffer open for 30 days at most. A deleted post is listed with
an empty text.

A picture or a voice note is kept as long as the post is shown: within
`historySize` or still owed to a member. The ten posts held past that are text
and ids alone.

## Trimming the history

`POST /v1/chats/{fingerprint}/trim` with `{"keep": 100}` keeps the newest 100
lines of that conversation and deletes the older ones with their pictures,
voice notes and reactions; `{"keep": 0}` deletes them all. `POST /v1/storage/trim`
does the same in every conversation. Both delete here only, the peer's copy
stays, and no event is written; the events of the deleted lines lose their text. `keep` is a whole number from 0 to 2147483647.
The answer counts the lines deleted:

```json
{"removed": 412}
```

## The size of the database

What is deleted leaves free pages in the account's database, and the file does
not shrink by itself. `GET /v1/storage` names the size and the free part;
`POST /v1/storage/compact` rewrites the file without the free part. Compacting
needs as much free disk as the file takes, and is refused while something still
reads the file.

## Reactions the other side puts on a message

They arrive as events of kind `reaction`, with `messageId` naming the message,
`actor` naming who reacted (`me` for this account) and `text` carrying the emoji
- an empty `text` means the reaction was taken back:

```json
{"id": 22, "kind": "reaction", "peer": "...", "messageId": "d148fadc4a9c",
 "actor": "...", "text": "😂"}
```

Reading the conversation back gives the same thing settled, on the line it
belongs to: each message carries a `reactions` array of `{reactor, emoji}`.

## What the desktop client draws in a message

A body is plain text on the wire, and the daemon sends it exactly as given. The
desktop client (`client-qt`) reads a few markers in it when it draws the bubble,
and a bot writing for that audience can use them:

| Written in the body | Drawn there |
|---|---|
| `*text*`, `**text**`, `~~text~~` | italic, bold, struck through |
| ```` ```text``` ```` | a block kept exactly as typed; pressing it copies it |
| `!!text!!` | a pressable word; pressing it sends `text` back as an ordinary message |
| `!name` | a pressable name that opens their add-a-contact form, filled in |
| `http://...`, `https://...` | an address |

`!!/help!!` is therefore a command offered inside a sentence: the press arrives
here as an ordinary incoming message whose text is `/help`, indistinguishable
from the user having typed it. An inline keyboard is the other way of offering
one - it arrives as `bot.callback` carrying a reference to the message the button
was attached to, and the press leaves nothing in the conversation.

Nothing between `!!` and `!!` is read as markup, so what is written there is what
comes back. A body meant to be shown as typed should avoid `*`, `~~` and `!!`;
single markers that do not pair off are drawn as themselves.

The panel draws the same in its conversations, in a group's posts and in the
preview of a new post. The pressable forms work in its conversations.
