// Bazarish project (c) 2026
#include "Transcript.hpp"

#include <KeyedDatabase.hpp>
#include <MessageTypes.hpp>
#include <bazarish/Clock.hpp>
#include <bazarish/JsonRead.hpp>

#include <nlohmann/json.hpp>

#include <functional>
#include <limits>
#include <algorithm>
#include <stdexcept>
#include <utility>

namespace bazarish::bot {

namespace {

using client::DeliveryState;

constexpr int kMaxPage = 500;
constexpr std::int64_t kFeedKeptMs = kSecondsPerDay * kMillisPerSecond;
constexpr const char* kOwnReactor = "me";
constexpr const char* kFailedStatus = "failed";

int stateOf(const std::string& status)
{
    if (status == "sending") {
        return static_cast<int>(DeliveryState::eDelivering);
    }
    if (status == "delivered") {
        return static_cast<int>(DeliveryState::eAtRecipientServer);
    }
    if (status == "read") {
        return static_cast<int>(DeliveryState::eDelivered);
    }
    if (status.starts_with(kFailedStatus)) {
        return static_cast<int>(DeliveryState::eFailed);
    }
    return static_cast<int>(DeliveryState::eQueued);
}

std::string statusOf(const int state)
{
    switch (static_cast<DeliveryState>(state)) {
    case DeliveryState::eQueued:
    case DeliveryState::eDelivering:
        return "sending";
    case DeliveryState::eAtRecipientServer:
        return "delivered";
    case DeliveryState::eDelivered:
        return "read";
    case DeliveryState::eFailed:
        return kFailedStatus;
    case DeliveryState::eReceived:
        return {};
    }
    return {};
}

client::StoredMessage rowOf(const Line& line)
{
    client::StoredMessage row;
    row.peer = line.peer;
    row.outgoing = line.outgoing;
    row.type = line.type;
    row.e2eId = line.e2eId;
    row.text = line.text;
    row.keyboard = line.keyboard;
    row.replyTo = line.replyTo;
    row.ts = line.sentAt;
    row.orderKey = line.orderKey;
    row.status = line.outgoing ? stateOf(line.status) : static_cast<int>(DeliveryState::eReceived);
    if (line.file.has_value()) {
        row.attName = line.file->name;
        row.attSize = static_cast<std::int64_t>(line.file->size);
        row.attMime = line.file->mime;
        row.attRef = line.file->sha256;
        (line.outgoing ? row.attSrcPath : row.savedPath) = line.file->path;
    }
    return row;
}

}  // namespace

Transcript::Transcript(
    const std::filesystem::path& accountFile, std::string ownFingerprint, const bool keepsHistory)
    : own_(std::move(ownFingerprint))
    , keepsHistory_(keepsHistory)
    , ledger_(openDatabase(accountFile, "transcript"))
{
    if (!store_.open(accountFile)) {
        throw std::runtime_error("transcript: " + accountFile.string() + " did not open: "
            + store_.lastError());
    }
    ledger_.run(
        "CREATE TABLE IF NOT EXISTS events ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "kind TEXT NOT NULL, peer TEXT NOT NULL, messageId TEXT, type TEXT, text TEXT,"
        " actor TEXT, at INTEGER, noted INTEGER NOT NULL, author TEXT, fromHost INTEGER)");
    ledger_.run("CREATE INDEX IF NOT EXISTS events_noted ON events (noted)");
    ledger_.run("CREATE INDEX IF NOT EXISTS events_message ON events (peer, messageId)");
    ledger_.run("CREATE TABLE IF NOT EXISTS issued_menus ("
                "peer TEXT PRIMARY KEY, menuId INTEGER NOT NULL, items TEXT NOT NULL)");
    relay_ = std::make_unique<Relay>(*this);
    ingest_ = std::make_unique<client::TranscriptIngest>(
        store_, [this]() { return own_; }, *relay_, *relay_);
}

Transcript::~Transcript() = default;

class Transcript::Relay : public client::IngestNotes, public client::IngestListener {
public:
    explicit Relay(Transcript& owner)
        : owner_(owner)
    {
    }

    Taken take(client::TranscriptIngest& ingest, const client::IncomingMessage& message)
    {
        current_ = std::cref(message);
        taken_ = {};
        bool stored = false;
        try {
            stored = ingest.takeIn(message);
        } catch (...) {
            current_.reset();
            throw;
        }
        current_.reset();
        owner_.require(stored);
        return taken_;
    }

    std::string chatCleared(const bool ours, const std::string&) const override
    {
        return ours ? "This account cleared the chat for everyone" : "The peer cleared the chat";
    }
    std::string chatTimer(const std::int64_t seconds, bool, const std::string&) const override
    {
        return seconds > 0 ? "Messages are deleted " + std::to_string(seconds) + " s after sending"
                           : "Messages are no longer deleted";
    }
    std::string contactAccepted(const std::string&) const override
    {
        return "The contact request was accepted";
    }
    std::string unsupported(const std::string& rawType, const Bytes&) const override
    {
        return "A message of the type " + rawType + " this host does not know.";
    }
    std::string unreadable() const override { return "A message could not be read"; }
    std::string seederService(const bool accepting) const override
    {
        return accepting ? "The seeder accepts your files" : "The seeder does not accept your files";
    }

    std::string callRecord(const bool incoming, const std::string& outcome) const override
    {
        const std::string call = incoming ? "Incoming call " : "Outgoing call ";
        if (outcome == client::kCallMarkAnswered) {
            return call + "answered";
        }
        if (outcome == client::kCallMarkDeclined) {
            return call + "declined";
        }
        return call + (incoming ? "missed" : "not answered");
    }

    void chatTimerChanged(const std::string& peer, const std::int64_t seconds) override
    {
        (void)owner_.noteLocked(
            "timer", peer, current_->get().e2eId, std::to_string(seconds), actor(), 0);
        timerNote_ = true;
        taken_.wrote = true;
    }
    void rowAdded(const std::string& peer, const std::int64_t id, bool) override
    {
        const Line line = owner_.lineOf(owner_.store_.messageById(id));
        if (timerNote_) {
            timerNote_ = false;
        } else {
            (void)owner_.noteLocked("message", peer, line.e2eId, line.text, actor(), line.sentAt,
                line.type, line.author, line.fromHost);
        }
        if (!owner_.keepsHistory_) {
            owner_.require(owner_.store_.removeById(id));
        }
        taken_.wrote = true;
        taken_.added = true;
    }
    void editArrived(const std::string& peer, const std::int64_t id, const std::string& ref) override
    {
        (void)owner_.noteLocked("edit", peer, ref, owner_.store_.messageById(id).text, actor(), 0);
        taken_.wrote = true;
    }
    void rowRemoved(const std::string& peer, std::int64_t, const std::string& e2eId) override
    {
        owner_.forgetTextLocked(peer, e2eId);
        (void)owner_.noteLocked("delete", peer, e2eId, {}, actor(), 0);
        taken_.wrote = true;
    }
    void reactionSet(const std::string& peer, const std::string& target,
        const std::string& reactor, const std::string& emoji) override
    {
        (void)owner_.noteLocked(
            "reaction", peer, target, emoji, reactor == owner_.own_ ? kOwnReactor : reactor, 0);
        taken_.wrote = true;
    }
    void deliveredThrough(const std::string& peer, std::int64_t) override
    {
        if (current_->get().contentType == client::kTypeReceipt) {
            (void)owner_.noteLocked("receipt", peer, current_->get().refId, {}, peer, 0);
        }
        taken_.wrote = true;
    }
    void peerReset(const std::string& peer) override
    {
        owner_.forgetGoneTextsLocked(peer);
        (void)owner_.noteLocked("chat-cleared", peer, {}, {}, {}, 0);
        taken_.wrote = true;
    }

private:
    std::string actor() const
    {
        return current_->get().sentByUs ? std::string() : current_->get().fromFingerprint;
    }

    Transcript& owner_;
    std::optional<std::reference_wrapper<const client::IncomingMessage>> current_;
    Taken taken_;
    bool timerNote_ = false;
};

Transcript::Taken Transcript::takeIn(const client::IncomingMessage& message)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    if (!keepsHistory_ && !message.e2eId.empty() && noted(message.fromFingerprint, message.e2eId)) {
        return {};
    }
    return relay_->take(*ingest_, message);
}

void Transcript::require(const bool done) const
{
    if (!done) {
        throw client::StorageError("transcript: " + store_.lastError());
    }
}

Line Transcript::lineOf(const client::StoredMessage& row) const
{
    Line line;
    line.id = row.id;
    line.peer = row.peer;
    line.outgoing = row.outgoing;
    line.type = row.type;
    line.e2eId = row.e2eId;
    line.text = row.text;
    line.keyboard = row.keyboard;
    line.replyTo = row.replyTo;
    line.sentAt = row.ts;
    line.edited = row.edited;
    line.status = statusOf(row.status);
    line.author = row.author;
    line.fromHost = row.fromHost;
    if (row.type == client::kTypeFile || row.type == client::kTypeVideo) {
        if (line.text.empty()) {
            line.text = row.attName;
        }
        line.file = FileInfo{row.attName, static_cast<std::uint64_t>(row.attSize), row.attMime,
            row.attRef, row.outgoing ? row.attSrcPath : row.savedPath};
    }
    for (const client::Reaction& reaction : store_.reactionsFor(row.peer, row.e2eId)) {
        line.reactions.push_back({reaction.reactor == own_ ? kOwnReactor : reaction.reactor,
            reaction.emoji});
    }
    return line;
}

void Transcript::setTimer(const std::string& peer, const std::int64_t seconds)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    require(store_.setChatTimer(peer, seconds));
    const std::int64_t now = nowMillis();
    if (keepsHistory_) {
        Line note;
        note.peer = peer;
        note.type = client::kTypeSystem;
        note.text = relay_->chatTimer(seconds, true, peer);
        note.sentAt = now;
        note.orderKey = now;
        require(store_.append(rowOf(note)) != 0);
    }
    (void)noteLocked("timer", peer, {}, std::to_string(seconds), {}, now);
}

std::int64_t Transcript::timer(const std::string& peer) const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    return store_.chatTimer(peer);
}

void Transcript::markRead(const std::string& peer, const std::string& messageId)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    const std::int64_t id = store_.idForKey(peer, messageId, false);
    if (id != 0) {
        require(store_.setLastReadId(peer, id));
    }
}

bool Transcript::sweepExpired(const std::int64_t nowMs)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    bool swept = false;
    for (const auto& [peer, id] : store_.expiredBy(nowMs)) {
        const std::string messageId = store_.messageById(id).e2eId;
        require(store_.removeById(id));
        forgetTextLocked(peer, messageId);
        (void)noteLocked("delete", peer, messageId, {}, {}, 0);
        swept = true;
    }
    return swept;
}

std::optional<std::int64_t> Transcript::nextExpiryAt() const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    return store_.nextExpiryAt();
}

void Transcript::setMenu(const std::string& peer, const client::BotMenu& menu)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    Statement upsert(
        ledger_, "INSERT OR REPLACE INTO issued_menus (peer, menuId, items) VALUES (?, ?, ?)");
    upsert.bind(1, peer);
    upsert.bind(2, menu.id);
    upsert.bind(3, client::botMenuItemsJson(menu.items).dump());
    (void)upsert.step();
}

std::optional<client::BotMenu> Transcript::menu(const std::string& peer) const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    Statement query(ledger_, "SELECT menuId, items FROM issued_menus WHERE peer = ?");
    query.bind(1, peer);
    if (!query.step()) {
        return std::nullopt;
    }
    return client::botMenuFromJson(
        {{"menuId", query.number(0)}, {"items", bazarish::parseJson(query.text(1))}});
}

std::int64_t Transcript::noteLocked(const std::string& kind, const std::string& peer,
    const std::string& messageId, const std::string& text, const std::string& actor,
    const std::int64_t at, const std::string& type, const std::string& author, const bool fromHost)
{
    const std::int64_t now = nowMillis();
    Statement insert(ledger_,
        "INSERT INTO events (kind, peer, messageId, type, text, actor, at, noted, author, fromHost)"
        " VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");
    insert.bind(1, kind);
    insert.bind(2, peer);
    insert.bind(3, messageId);
    insert.bind(4, type);
    insert.bind(5, text);
    insert.bind(6, actor);
    insert.bind(7, at);
    insert.bind(8, now);
    insert.bind(9, author);
    insert.bind(10, static_cast<std::int64_t>(fromHost ? 1 : 0));
    (void)insert.step();
    const std::int64_t id = ledger_.lastInsertId();
    if (!keepsHistory_) {
        forgetOldEventsLocked(now);
    }
    return id;
}

void Transcript::forgetOldEventsLocked(const std::int64_t now)
{
    Statement forget(ledger_, "DELETE FROM events WHERE noted < ? AND id < (SELECT MAX(id) FROM events)");
    forget.bind(1, now - kFeedKeptMs);
    (void)forget.step();
}

void Transcript::forgetTextLocked(const std::string& peer, const std::string& messageId)
{
    Statement forget(ledger_, "UPDATE events SET text = '' WHERE peer = ? AND messageId = ?"
                              " AND kind IN ('message', 'edit')");
    forget.bind(1, peer);
    forget.bind(2, messageId);
    (void)forget.step();
}

void Transcript::forgetGoneTextsLocked(const std::string& peer)
{
    Statement forget(ledger_, "UPDATE events SET text = '' WHERE kind IN ('message', 'edit') AND text <> ''"
                              " AND (?1 = '' OR peer = ?1) AND NOT EXISTS (SELECT 1 FROM messages"
                              " WHERE messages.peer = events.peer AND messages.e2eId = events.messageId)");
    forget.bind(1, peer);
    (void)forget.step();
}

bool Transcript::noted(const std::string& peer, const std::string& messageId) const
{
    Statement query(
        ledger_, "SELECT 1 FROM events WHERE kind = 'message' AND peer = ? AND messageId = ?");
    query.bind(1, peer);
    query.bind(2, messageId);
    return query.step();
}

void Transcript::setKeepsHistory(const bool keeps)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    keepsHistory_ = keeps;
    if (!keeps) {
        forgetOldEventsLocked(nowMillis());
    }
}

Transcript::Placement Transcript::placeOutgoing(
    const std::string& peer, const std::int64_t nowMs) const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    const std::int64_t orderKey = std::max(nowMs, store_.newestOrderKey(peer) + 1);
    return {orderKey,
        store_.idPlacedBefore(peer, orderKey, std::numeric_limits<std::int64_t>::max())};
}

std::int64_t Transcript::append(const Line& line)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    if (store_.idForKey(line.peer, line.e2eId, line.outgoing) != 0) {
        return 0;
    }
    const std::int64_t id = store_.append(rowOf(line));
    require(id != 0);
    (void)noteLocked("message", line.peer, line.e2eId, line.text, line.outgoing ? "" : line.peer,
        line.sentAt, line.type);
    if (!keepsHistory_) {
        require(store_.removeById(id));
    }
    return id;
}

bool Transcript::applyEdit(const std::string& peer, const std::string& messageId,
    const std::string& text, const std::string& keyboard, const bool outgoing)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    const std::int64_t id = store_.idForKey(peer, messageId, outgoing);
    if (id == 0) {
        return false;
    }
    require(store_.editContent(id, text, keyboard));
    (void)noteLocked("edit", peer, messageId, text, outgoing ? "" : peer, 0);
    return true;
}

bool Transcript::applyDelete(
    const std::string& peer, const std::string& messageId, const bool outgoing)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    const std::int64_t id = store_.idForKey(peer, messageId, outgoing);
    if (id == 0) {
        return false;
    }
    require(store_.removeById(id));
    forgetTextLocked(peer, messageId);
    (void)noteLocked("delete", peer, messageId, {}, outgoing ? "" : peer, 0);
    return true;
}

void Transcript::applyReaction(const std::string& peer, const std::string& messageId,
    const std::string& reactor, const std::string& emoji)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    require(store_.setReaction(peer, messageId, reactor == kOwnReactor ? own_ : reactor, emoji));
    (void)noteLocked("reaction", peer, messageId, emoji, reactor, 0);
}

std::vector<client::UnsentRow> Transcript::unfinished()
{
    const std::lock_guard<std::mutex> lock(mutex_);
    std::optional<std::vector<client::UnsentRow>> rows
        = store_.unsentOutgoing(static_cast<int>(DeliveryState::eQueued),
            static_cast<int>(DeliveryState::eDelivering));
    require(rows.has_value());
    return std::move(*rows);
}

void Transcript::clearPeer(const std::string& peer)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    require(store_.clearPeer(peer));
    forgetGoneTextsLocked(peer);
    (void)noteLocked("chat-cleared", peer, {}, {}, {}, 0);
}

std::int64_t Transcript::trimChat(const std::string& peer, const int keep)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    const std::int64_t removed = store_.pruneToLatest(peer, keep);
    if (keepsHistory_) {
        forgetGoneTextsLocked(peer);
    }
    return removed;
}

std::int64_t Transcript::trimEveryChat(const int keep)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    const std::int64_t removed = store_.pruneEveryChatToLatest(keep);
    if (keepsHistory_) {
        forgetGoneTextsLocked();
    }
    return removed;
}

void Transcript::setStatus(
    const std::string& peer, const std::string& messageId, const std::string& status)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    const std::int64_t id = store_.idForKey(peer, messageId, true);
    if (id == 0) {
        return;
    }
    const std::optional<bool> moved = store_.advanceStatus(id, stateOf(status));
    require(moved.has_value());
    if (*moved) {
        (void)noteLocked("status", peer, messageId, status, {}, 0);
    }
}

void Transcript::keepFileAt(
    const std::string& peer, const std::string& messageId, const std::string& path)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    const std::int64_t id = store_.idForKey(peer, messageId, false);
    if (id != 0) {
        require(store_.setSavedPath(id, path));
    }
}

void Transcript::noteTransfer(
    const std::string& peer, const std::string& messageId, const std::string& state)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    (void)noteLocked("transfer", peer, messageId, state, {}, 0);
}

std::vector<Line> Transcript::conversation(
    const std::string& peer, const std::int64_t before, const int limit) const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    const int page = limit > kMaxPage || limit <= 0 ? kMaxPage : limit;
    const std::vector<client::StoredMessage> rows = before > 0
        ? store_.olderMessages(peer, before, page)
        : store_.latestMessages(peer, page);
    std::vector<Line> lines;
    for (auto row = rows.rbegin(); row != rows.rend(); ++row) {
        lines.push_back(lineOf(*row));
    }
    return lines;
}

std::optional<Line> Transcript::find(const std::string& peer, const std::string& messageId) const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    const client::StoredMessage row = store_.messageByE2e(messageId, peer);
    if (row.id == 0) {
        return std::nullopt;
    }
    return lineOf(row);
}

std::vector<Line> Transcript::latestPerPeer() const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    std::vector<Line> lines;
    for (const std::string& peer : store_.conversationPeers()) {
        for (const client::StoredMessage& row : store_.latestMessages(peer, 1)) {
            Line line = lineOf(row);
            lines.push_back(std::move(line));
        }
    }
    std::sort(lines.begin(), lines.end(), [](const Line& a, const Line& b) { return a.id > b.id; });
    return lines;
}

std::vector<Event> Transcript::since(const std::int64_t id) const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    Statement query(ledger_,
        "SELECT id, kind, peer, messageId, type, text, actor, at, author, fromHost FROM events"
        " WHERE id > ? ORDER BY id LIMIT ?");
    query.bind(1, id);
    query.bind(2, static_cast<std::int64_t>(kMaxPage));
    std::vector<Event> events;
    while (query.step()) {
        Event event;
        event.id = query.number(0);
        event.kind = query.text(1);
        event.peer = query.text(2);
        event.messageId = query.text(3);
        event.type = query.text(4);
        event.text = query.text(5);
        event.actor = query.text(6);
        event.at = query.number(7);
        event.author = query.text(8);
        event.fromHost = query.number(9) != 0;
        events.push_back(std::move(event));
    }
    return events;
}

std::int64_t Transcript::lastEventId() const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    Statement query(ledger_, "SELECT IFNULL(MAX(id), 0) FROM events");
    return query.step() ? query.number(0) : 0;
}

client::DatabaseFootprint Transcript::footprint() const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    return store_.footprint();
}

void Transcript::rebuild()
{
    const std::lock_guard<std::mutex> lock(mutex_);
    std::string reason;
    if (!store_.compact(reason)) {
        throw std::runtime_error("the database was not compacted: " + reason);
    }
}

}  // namespace bazarish::bot
