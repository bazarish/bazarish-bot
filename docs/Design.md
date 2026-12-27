# What this daemon is, and why it is shaped this way

## The job

An operator writes automation. They should not have to learn sealed envelopes,
delivery passes, destinations or leasesets to do it. So the daemon holds
Bazarish accounts and offers two faces over them: a REST API for the automation,
and a web interface for the human who runs it.

## Many accounts, one router

The daemon is shaped like the desktop client: one I2P router for the process,
and as many accounts on it as the administrators add. One server side - mailbox,
account node, facade - serves all of them, and each account still federates on
a destination of its own, so the accounts here are no easier to tie together
than accounts on any other server. An API token opens the one account it was
issued for; management is the administrators' and sees every account. A token
sends and saves files of this host by path, but never among the state and
configuration of the Bazarish services, so it reaches no other account through
them (`Api.md`, Files).

## Bot, group and seeder

Every account is one of three kinds, chosen when it is added and fixed from then
on: a group with members cannot meaningfully become a bot again. The account
database stores it, and its contact card says it as `bot`, `chat` or `seeder`
(`docs-main`, `Identity.md`). A backup whose account was made as another kind is
refused, a client's `user` account among them.

- A **bot** sends the way every client does: from an outbound address held for
  that one correspondent, never reused for another.
- A **group** sends `content` to all its members from one outbound address. A
  group relays every post to every member, so building and holding an address
  per member is what limits it; with one address the cost is paid once. The
  price is that a server holding several members sees one sender in their
  mailboxes and learns they share a group, though not which. The protocol
  allows this for a group host and nobody else (`docs-main`,
  `api/Federation.md`). Posts, edits, reactions, name changes and the contact
  switch of one member come to at most 30 a minute together; past that the group
  drops them and says so once a minute. A member deletes their own posts at any
  rate.
- A **seeder** sends as a bot does. It seeds each user's files from a destination
  of that user's own, made when the user first writes, so the files of different
  users are not linked by address (`docs-main`, `Seeder.md`). The files lie under
  `.seeder/<account>/` beside the account database, at most 100 GiB of them per
  seeder account, whatever each user's quota. A file is taken only when the disk
  holds it, the rest of the files still being fetched and 2 GiB more; otherwise
  the user is told there is no room. Removing the account removes the files.

Contact requests leave from an address of their own in every kind. The shared
address lives by the same rule as any other: an hour at most, and closed after
ten minutes without a delivery.

## The group host

A group account runs the protocol of `docs-main/Groups.md` itself; of the REST
API it answers `/v1/status`, `/v1/storage` and the `/v1/group` routes. Its
state - settings, members, posts, the relay log, reactions, requests - lives in
the account's database in `hosted_` tables, apart from the conversations: a post
is relayed under its author's id to everyone, which the conversations'
one-id-one-row rule would not hold.

- **Relaying is a log.** Every post, edit, delete and change of reaction counts
  is a row; every member has a cursor into it. A pump sends each member the next
  row once the previous one is stored, so a post always arrives before its edit,
  and the log survives a restart: a post to a thousand members that takes an
  hour is not lost by stopping halfway. A refusal from the member's server
  (`DELIVERY_REJECTED`) means the member left: the name stays theirs and the
  pump stops. Past the server's limit of letters a minute
  (`CONTACT_RATE_LIMITED`) the member's relays pause for a minute and go on from
  the same row. A full mailbox (`STORAGE_FULL`) holds the member's relays until
  anything comes from them; any other refusal is final for those rows, which
  the member's cursor passes. A relay that fails on the bot's own side is an
  error and also holds the member's relays until they are heard from. A member
  whose server does not answer keeps their relay in the
  outbox, which does not hold one of the pump's slots. All three - a full
  mailbox, a failure here, a silent server - put the member on the offline
  list; after 30 days on it they leave, and what waited for them is withdrawn.
- **The host's own posts.** A post from the panel or `POST /v1/group/posts` is a row
  with no author: it goes to every member, admins included, marked `fromHost`,
  so a channel needs no member account behind it.
- **History is a cursor.** A newcomer's cursor starts N posts back, so the last
  N arrive as ordinary relays, built from each post's current state.
- **What the log holds.** A picture or a voice note lives in the log alone: the
  account's own copy goes as soon as the post is taken in. It is dropped once it
  is behind both the newcomer's N and every member's cursor. A deleted post
  keeps its id and loses its text, media and file offer at once. With no history for the
  account the posts themselves go the same way, so the log is a buffer: the
  newcomer's N, whatever the member furthest behind has not taken, and the last
  ten posts in any case. Those ten are how a post already taken in is told from a
  new one, so they stay with N below ten and with N at zero.
- **Posts go out packed.** The pump takes every consecutive post waiting for a
  member, asks the session how many of them one envelope holds
  (`relayFitter`), and sends that many as one array; the member's cursor moves
  past the last of them once the envelope is stored. An edit, a delete or a
  reactions update ends a pack.
- **Names** are checked with ICU: case folding, NFKC, and the UTS #39 confusable
  skeleton as the uniqueness key, with names mixing scripts refused. A name
  stays with its member until they change it from Settings. A newcomer's name
  is the display name their contact request carries; only a missing, taken or
  refused one is asked for.
- **Locks.** The block is filled in under the account's session lock, so the
  order is the session first, then the engine, never the reverse: the engine
  decides under its own lock and sends after releasing it.
- **One device.** The backup carries the account alone: members, posts and
  settings stay on this host.

The chat texts the host sends come in the group's own language, one of five,
chosen by the owner. A member who is let in gets no welcome message.

Everything that makes a conversation a *bot* conversation - commands, inline
keyboards, callbacks - is end-to-end content and nothing else. The
infrastructure never learns that a bot was involved: this daemon is an
ordinary identity, exactly as the protocol specifies a bot to be.

## Self-hosting

The daemon carries its own mailbox and federates on its own destination. A bot
that runs as a service already has the uptime a mailbox needs.

A delivery between two accounts of this daemon stays on the host. Before it
dials, the courier asks whether the destination is one this process serves; when
it is, the sealed frame travels over a pipe in memory to the same code that
answers a frame arriving from a tunnel. The body stays sealed, the
acknowledgement is signed by the destination's own key, and the recipient is
told the sending account's address, so what is counted per sending address is
counted the same. A group and a bot that belong to one daemon reach each other
this way.

On a public server the account's serving destination is delegated: the user
keeps the master key and hands the server a short-lived offline transient, so an
operator who is not the user cannot become them. Inside one process the account,
the mailbox and the administrators are the same party, and the account's destination
is delegated all the same. The per-day blinded keys the delegation carries are
what let the server publish the address as an **encrypted** leaseset without
holding the master signing key, and the server refuses a delegation that has
none: a bare master would build tunnels and then never publish.

So the daemon keeps each account's master on disk and issues a delegation to its
own server side, re-issuing it from that master well before the term runs out.
Two things follow:

- The address is the blinded b33 of an encrypted leaseset, like every other
  destination in the project.
- The SAM transport asks an external router for the same encrypted leaseset, so
  a router already running on the host can be borrowed. It needs
  i2pd >= 3.0.0. Over SAM a re-issue rebuilds the session, which keeps the
  address because the master is unchanged.

When borrowing a router: a destination there gets exactly one stream forward,
and asking twice takes down the one that works.

The embedded router is always built in, so a single daemon is a single thing to
install. Borrowing a router is a configuration: the transport is chosen at
runtime, and there is one shape of the library.

## One place per account

- **One device.** Each account lives in one place and runs on its own. The
  daemon switches device sync off in the client core
  (`Session::setDeviceSync(false)`): nothing it does lands in its own mailbox -
  no copy of what it sent, no address book, no read marks, no `device.*`
  messages. An account is moved by the password-protected `.bazarish` backup,
  and one account is served from one place.
- **The protocol's names.** Where the REST API names a thing, it names the
  thing the protocol already has.

## The API

REST, and events by long poll: the same shape as the rest of the fleet, callable
from any language with an HTTP client and readable in `curl`. The daemon holds a
poll open and pushes when something happens, so automation neither spins nor
lags.

Mail reaches the account the way it reaches every client: the account keeps one
`events` request open to its own mailbox and reads the mailbox when that request
says something is waiting, and once when the account comes up. What it reads goes
into the transcript, and a bot's waiting poll is answered from there at once.
A wait that fails is asked again, and so is a pass the server did not finish. A
letter the account cannot take in is dropped with a line in the log and
acknowledged, so one letter never holds the ones behind it.

An account whose database takes no writes, on a full disk for one, stops: its
status becomes `failed: ...` with the reason, its mail stays unacknowledged on
the server, its group or seeder does nothing more, and its API answers `503`.
The reason is in the log, in the web interface and in the app. The other
accounts go on. An administrator opens the account again once the cause is gone,
with the Start button or by restarting the daemon, and it goes on from the mail
and the relays that waited.

Upkeep never reads the mailbox. It
sleeps until its next deadline - the client core's own duties, the next message
the auto-delete timer removes, the delegation renewal and the alias errand - and
wakes early for an event: news from the outbox, a line written to the
transcript. The renewal and the alias errand go at most once an hour; a new
address re-issues the card and repoints the aliases at once. A duty that fails
is tried again on the next event. Stopping an account releases its open request
at once.

Authentication is a bearer token, issued in the web interface under a name and
shown once; the service's settings keep only its SHA-256. Whoever holds one holds
the account, so the listener is on loopback unless an administrator moves it
deliberately.

An account may also answer its API on an I2P address of its own: one b33
destination, added and removed by an administrator, never two at once. Its keys
live with the account in the service's settings, so a backup carries them, and
its tunnels come from the router the accounts use. A stream to it reaches a
loopback listener that serves the `/v1` routes alone and takes only the tokens
of that account; the web interface and the management routes are not there.

The host is managed by its administrators, and an administrator is a key: the
`admins` list in the config holds their fingerprints. A host with an empty list
is unclaimed, and the first key to sign in to the web interface with the token
from `manage.token` in the state directory claims it: only someone who can read
the host's files can.
Every administrator manages every account. Account files carry no passphrase:
the administrators and the server of an account are the same party on the same
disk, so every account opens by itself at start.

The management API is one set of routes under `/ui/`, served on two faces:

| Face | Address | Who is let in |
|---|---|---|
| Web interface | `listen` in the config | a cookie session, opened by signing a challenge with an administrator's key |
| Management address | a b33 destination, keys in `manage.keys` in the state directory | a request signed per call with an administrator's key (`X-Bazarish-Nonce` replay check) |

The management address is published by the router the accounts use: the
embedded one, or the one reached over SAM when the config says so. Its keys are
made on the first start and never leave the host: a backup of the service
carries neither them, nor the node key in `manage-node.pem`, nor the local token.

The desktop client reaches the host over the management address; a browser
reaches the web interface. Both call the same routes and get the same answers.

An administrator is added by invitation: `POST /ui/admins/invites` returns a
link `https://bazari.sh/#bots?v=1&dest=<management address>&key=<its node key fingerprint>&invite=<secret>` and its QR
code. The secret works once and for ten minutes; the client that opens the link
signs `POST /ui/admins/join` with its account key, and that key is added to the
list. An administrator removes any other; nobody removes themselves.

`bazarish-bot --config <path> --invite` asks the running daemon for an
invitation through the web interface's listener, with the token in
`manage.token` in the state directory, and prints the link and its QR code in
the terminal.

## Aliases and signing in elsewhere

An account here is a full identity, so it does what the desktop client does
with one. The web interface signs a sign-in-with-key challenge with the
account's own key, which is how an administrator signs in as that bot to
anything that speaks the same sign-in. The key never leaves the daemon: the
challenge comes in, the signature goes out. The API has no such route, because
a token is for one bot's conversations and not for speaking as it elsewhere.

Each account holds its own alias wallet, the one the desktop client holds: a
balance in USD paid in Monero through deposit addresses, the aliases bought
with it, and codes that hand an alias or a sum to another account. The
administrators run it from the web interface or from the client, through the
same `/ui/accounts/<id>/aliases` routes. A registry action runs off the request
that asked for it, one at a time per account: the request is answered at once
with the account's alias state, which says the action is busy, and a later read
shows its outcome, with the code it made when it made one. A second action while
one runs is refused. An action holds the account while it talks to the
registry, so the account's messages wait for it.

The aliases are serviced the way the desktop client services them: the
account asks the registry what it holds when it comes up, at most once an hour
until the registry has answered, and after that whenever something is due, at
most once an hour. Each service finishes wallet operations a crash left open,
rereads the wallet storage another device wrote, points the aliases it wants
pointing at its current address, renews each alias a month before it runs out,
while the wallet covers it, moves tokens to the current keys before their keys
stop being accepted, and writes the wallet storage when it is due. A new address
repoints the aliases at once. The ask runs off the account's lock, so a registry
that does not answer holds up nothing else; stopping the daemon waits for an ask
or an action in flight to come back. A contact is added by alias as well as by
invite.

## One database per account

An account is one SQLCipher file under `accounts/` with its `.key` file beside
it, the same pair a client keeps an account in. A bot account has no passphrase,
so its `.key` file holds the database key sealed under the fixed secret every
client knows: whoever holds the account directory opens the account
(`client-qt/docs/AccountStorage.md`, Files). The conversations sit in it in the client's tables and
through the client core's store, so deleting a message or clearing a chat takes
its pictures and voice notes with it. The bot adds two tables of its own: the
event feed of the API and the menus it gave out.

An account can keep no history: the switch on its page in the web interface,
`POST /v1/status`, or `"history": false` in its entry in `settings.json`.
Switching it off deletes what is already stored and needs no restart. A line then
lives only until its event is in the feed, together with its picture or voice
note, and a group's log keeps only the buffer its members still need
(`Design.md`, The group host). The feed is kept for a day, and a message that
arrives twice is recognised by it. With history on the feed keeps every event,
and an event loses its text together with the message: when either side deletes
it, when the auto-delete timer or a trim takes it, when the chat is cleared. A deleted row leaves free pages
behind; compacting the database hands them back to the disk through SQLite's
incremental vacuum (`client-qt/docs/AccountStorage.md`, Compacting).

## Backing up the whole host

The System page exports one zip of the state directory and the config file,
with a `bazarish-bot-backup.json` manifest naming the format and the version.
Entries are stored, not deflated, and keep their file modes; a restore writes every
file readable by the service alone. The files a seeder holds are left out: after a
restore it fetches them again. A backup is at most 512 MiB, what a restore takes; a
larger state is refused before any account is closed. Before it is
written each account erases its epoch keys that are 30 days past their epoch's
end (`docs-main`, `Identity.md`, Epoch keys), so the archive carries none of them. While it is
written every account is closed, so no account database is copied mid-write;
the server stays up, since its storage replaces each file whole.

An import is uploaded in pieces into `.restore-upload.zip` in the state
directory and checked as a whole: the manifest, the checksums, and that every
entry lands inside the state directory. The daemon then stops, replaces the
state directory with the archive's, and exits with code 90 for systemd to start
it again. The config file stays as it is: it names this host's address and
administrator.

## Where the code comes from

| From | What |
|---|---|
| `common-cpp` | the client core (accounts, session, courier, invites) and the crypto and I2P transport under it |
| `bazarish-server` | `server-core` for the mailbox, the delivery engine and the federation this daemon serves to itself, `server-service` for the account it registers with itself, and `facade-http` in front of both |

The client core is shared with the desktop client, so both
front-ends speak the protocol through exactly the same code.
