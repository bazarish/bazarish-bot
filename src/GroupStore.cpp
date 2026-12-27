// Bazarish project (c) 2026
#include "GroupStore.hpp"

#include <nlohmann/json.hpp>

#include <stdexcept>
#include <utility>

namespace bazarish::bot {

namespace {

constexpr std::int64_t kConfigRow = 1;

constexpr const char* kMemberColumns = "fingerprint, name, nameKey, state, admin, contactable,"
                                       " cursor, historyFrom, joinedAt";
constexpr const char* kPostColumns = "id, author, type, text, mediaName, mime, media, durationMs,"
                                     " replyTo, sentAt, edited, deleted, seq";
constexpr const char* kPostSelect = "id, author, type, text, mediaName, mime, media, durationMs,"
                                    " replyTo, sentAt, edited, deleted, seq,"
                                    " COALESCE((SELECT partOf FROM hosted_post_albums a"
                                    " WHERE a.id = hosted_posts.id), ''),"
                                    " COALESCE((SELECT offer FROM hosted_post_offers o WHERE o.id = hosted_posts.id), ''),"
                                    " COALESCE((SELECT infohash FROM hosted_post_offers o WHERE o.id = hosted_posts.id), '')";
constexpr const char* kRequestRows = "SELECT number, hosted_requests.fingerprint, at,"
                                     " COALESCE(text, '') FROM hosted_requests"
                                     " LEFT JOIN hosted_intros USING (fingerprint)";

struct Named {
    MemberState state;
    const char* name;
};

constexpr Named kStateNames[] = {
    {MemberState::eNaming, "naming"},
    {MemberState::ePending, "pending"},
    {MemberState::eMember, "member"},
    {MemberState::eLeft, "left"},
    {MemberState::eBanned, "banned"},
};

constexpr const char* kLogKindNames[] = {"post", "edit", "delete", "reactions", "roster", "pin"};

MemberState memberStateFromName(const std::string& name)
{
    for (const Named& entry : kStateNames) {
        if (name == entry.name) {
            return entry.state;
        }
    }
    throw std::runtime_error("group store: unknown member state " + name);
}

LogKind logKindFromName(const std::string& name)
{
    for (std::size_t index = 0; index < std::size(kLogKindNames); ++index) {
        if (name == kLogKindNames[index]) {
            return static_cast<LogKind>(index);
        }
    }
    throw std::runtime_error("group store: unknown log entry " + name);
}

std::int64_t flag(const bool value)
{
    return value ? 1 : 0;
}

Member readMember(const Statement& row)
{
    Member member;
    member.fingerprint = row.text(0);
    member.name = row.text(1);
    member.nameKey = row.text(2);
    member.state = memberStateFromName(row.text(3));
    member.admin = row.number(4) != 0;
    member.contactable = row.number(5) != 0;
    member.cursor = row.number(6);
    member.historyFrom = row.number(7);
    member.joinedAt = row.number(8);
    return member;
}

Post readPost(const Statement& row)
{
    Post post;
    post.id = row.text(0);
    post.author = row.text(1);
    post.type = row.text(2);
    post.text = row.text(3);
    post.mediaName = row.text(4);
    post.mime = row.text(5);
    post.media = row.blob(6);
    post.durationMs = row.number(7);
    post.replyTo = row.text(8);
    post.sentAt = row.number(9);
    post.edited = row.number(10) != 0;
    post.deleted = row.number(11) != 0;
    post.seq = row.number(12);
    post.partOf = row.text(13);
    post.offer = row.text(14);
    post.infoHash = row.text(15);
    return post;
}

}  // namespace

std::string joinModeName(const JoinMode mode)
{
    return mode == JoinMode::eApproval ? "approval" : "open";
}

JoinMode joinModeFromName(const std::string& name)
{
    if (name == "approval") {
        return JoinMode::eApproval;
    }
    if (name == "open") {
        return JoinMode::eOpen;
    }
    throw std::runtime_error("the join mode is open or approval");
}

std::string memberStateName(const MemberState state)
{
    for (const Named& entry : kStateNames) {
        if (entry.state == state) {
            return entry.name;
        }
    }
    throw std::runtime_error("group store: a member state without a name");
}

std::string groupKindName(const client::GroupKind kind)
{
    return kind == client::GroupKind::eChannel ? "channel" : "group";
}

client::GroupKind groupKindFromName(const std::string& name)
{
    if (name == "channel") {
        return client::GroupKind::eChannel;
    }
    if (name == "group") {
        return client::GroupKind::eGroup;
    }
    throw std::runtime_error("the group kind is group or channel");
}

GroupStore::GroupStore(const std::filesystem::path& file)
    : database_(openDatabase(file, "group store"))
{
    database_.run("CREATE TABLE IF NOT EXISTS hosted_config (row INTEGER PRIMARY KEY, kind TEXT NOT NULL,"
                  " joinMode TEXT NOT NULL, historySize INTEGER NOT NULL,"
                  " contactRequests INTEGER NOT NULL, language TEXT NOT NULL, timer INTEGER NOT NULL)");
    database_.run("CREATE TABLE IF NOT EXISTS hosted_members (fingerprint TEXT PRIMARY KEY,"
                  " name TEXT NOT NULL, nameKey TEXT NOT NULL, state TEXT NOT NULL,"
                  " admin INTEGER NOT NULL, contactable INTEGER NOT NULL, cursor INTEGER NOT NULL,"
                  " historyFrom INTEGER NOT NULL, joinedAt INTEGER NOT NULL)");
    database_.run("CREATE UNIQUE INDEX IF NOT EXISTS hosted_members_name ON hosted_members(nameKey)"
                  " WHERE nameKey <> ''");
    database_.run("CREATE TABLE IF NOT EXISTS hosted_posts (id TEXT PRIMARY KEY, author TEXT NOT NULL,"
                  " type TEXT NOT NULL, text TEXT NOT NULL, mediaName TEXT NOT NULL,"
                  " mime TEXT NOT NULL, media BLOB, durationMs INTEGER NOT NULL,"
                  " replyTo TEXT NOT NULL, sentAt INTEGER NOT NULL, edited INTEGER NOT NULL,"
                  " deleted INTEGER NOT NULL, seq INTEGER NOT NULL)");
    database_.run("CREATE INDEX IF NOT EXISTS hosted_posts_seq ON hosted_posts(seq)");
    database_.run("CREATE INDEX IF NOT EXISTS hosted_posts_media ON hosted_posts(seq) WHERE media IS NOT NULL");
    database_.run("CREATE TABLE IF NOT EXISTS hosted_post_albums (id TEXT PRIMARY KEY,"
                  " partOf TEXT NOT NULL)");
    database_.run("CREATE TABLE IF NOT EXISTS hosted_post_offers (id TEXT PRIMARY KEY,"
                  " infohash TEXT NOT NULL, offer TEXT NOT NULL)");
    database_.run("CREATE TABLE IF NOT EXISTS hosted_log (seq INTEGER PRIMARY KEY AUTOINCREMENT,"
                  " kind TEXT NOT NULL, postId TEXT NOT NULL)");
    database_.run("CREATE TABLE IF NOT EXISTS hosted_roster (seq INTEGER PRIMARY KEY,"
                  " added INTEGER NOT NULL, name TEXT NOT NULL, fingerprint TEXT NOT NULL,"
                  " total INTEGER NOT NULL)");
    database_.run("CREATE TABLE IF NOT EXISTS hosted_reactions (postId TEXT NOT NULL, member TEXT NOT NULL,"
                  " emoji TEXT NOT NULL, PRIMARY KEY (postId, member))");
    database_.run("CREATE TABLE IF NOT EXISTS hosted_requests (number INTEGER PRIMARY KEY AUTOINCREMENT,"
                  " fingerprint TEXT NOT NULL UNIQUE, at INTEGER NOT NULL)");
    database_.run("CREATE TABLE IF NOT EXISTS hosted_intros (fingerprint TEXT PRIMARY KEY,"
                  " text TEXT NOT NULL)");
    database_.run("CREATE TABLE IF NOT EXISTS hosted_cards (number INTEGER NOT NULL, admin TEXT NOT NULL,"
                  " messageId TEXT NOT NULL, PRIMARY KEY (number, admin))");
    database_.run("CREATE TABLE IF NOT EXISTS hosted_contact_asks (requester TEXT NOT NULL,"
                  " author TEXT NOT NULL, at INTEGER NOT NULL, PRIMARY KEY (requester, author))");
    database_.run("CREATE TABLE IF NOT EXISTS hosted_offline (fingerprint TEXT PRIMARY KEY,"
                  " since INTEGER NOT NULL)");
    database_.run("CREATE TABLE IF NOT EXISTS hosted_pins (postId TEXT PRIMARY KEY)");
    database_.run("CREATE TABLE IF NOT EXISTS hosted_history (fingerprint TEXT PRIMARY KEY,"
                  " upTo INTEGER NOT NULL, total INTEGER NOT NULL)");

    Statement seed(database_, "INSERT OR IGNORE INTO hosted_config (row, kind, joinMode, historySize,"
                              " contactRequests, language, timer) VALUES (?, ?, ?, ?, ?, ?, ?)");
    const GroupConfig defaults;
    seed.bind(1, kConfigRow);
    seed.bind(2, groupKindName(defaults.kind));
    seed.bind(3, joinModeName(defaults.joinMode));
    seed.bind(4, defaults.historySize);
    seed.bind(5, flag(defaults.contactRequests));
    seed.bind(6, defaults.language);
    seed.bind(7, defaults.timer);
    (void)seed.step();
}

GroupConfig GroupStore::config() const
{
    Statement query(database_, "SELECT kind, joinMode, historySize, contactRequests, language, timer"
                               " FROM hosted_config WHERE row = ?");
    query.bind(1, kConfigRow);
    if (!query.step()) {
        throw std::runtime_error("group store: the configuration row is missing");
    }
    GroupConfig config;
    config.kind = groupKindFromName(query.text(0));
    config.joinMode = joinModeFromName(query.text(1));
    config.historySize = query.number(2);
    config.contactRequests = query.number(3) != 0;
    config.language = query.text(4);
    config.timer = query.number(5);
    return config;
}

void GroupStore::setConfig(const GroupConfig& config)
{
    Statement update(database_, "UPDATE hosted_config SET kind = ?, joinMode = ?, historySize = ?,"
                                " contactRequests = ?, language = ?, timer = ? WHERE row = ?");
    update.bind(1, groupKindName(config.kind));
    update.bind(2, joinModeName(config.joinMode));
    update.bind(3, config.historySize);
    update.bind(4, flag(config.contactRequests));
    update.bind(5, config.language);
    update.bind(6, config.timer);
    update.bind(7, kConfigRow);
    (void)update.step();
}

std::vector<Member> GroupStore::members() const
{
    Statement query(database_, std::string("SELECT ") + kMemberColumns + " FROM hosted_members");
    std::vector<Member> members;
    while (query.step()) {
        members.push_back(readMember(query));
    }
    return members;
}

void GroupStore::putMember(const Member& member)
{
    Statement upsert(database_, std::string("INSERT OR REPLACE INTO hosted_members (") + kMemberColumns
            + ") VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)");
    upsert.bind(1, member.fingerprint);
    upsert.bind(2, member.name);
    upsert.bind(3, member.nameKey);
    upsert.bind(4, memberStateName(member.state));
    upsert.bind(5, flag(member.admin));
    upsert.bind(6, flag(member.contactable));
    upsert.bind(7, member.cursor);
    upsert.bind(8, member.historyFrom);
    upsert.bind(9, member.joinedAt);
    (void)upsert.step();
}

std::optional<Post> GroupStore::post(const std::string& id) const
{
    Statement query(database_, std::string("SELECT ") + kPostSelect + " FROM hosted_posts WHERE id = ?");
    query.bind(1, id);
    if (!query.step()) {
        return std::nullopt;
    }
    return readPost(query);
}

std::optional<Post> GroupStore::postOffering(const std::string& infoHash) const
{
    Statement query(database_, std::string("SELECT ") + kPostSelect
            + " FROM hosted_posts WHERE id IN (SELECT id FROM hosted_post_offers WHERE infohash = ?)"
              " AND deleted = 0 ORDER BY seq DESC LIMIT 1");
    query.bind(1, infoHash);
    if (!query.step()) {
        return std::nullopt;
    }
    return readPost(query);
}

std::string GroupStore::postBefore(const std::int64_t seq) const
{
    Statement query(database_,
        "SELECT id FROM hosted_posts WHERE deleted = 0 AND seq < ? ORDER BY seq DESC LIMIT 1");
    query.bind(1, seq);
    if (!query.step()) {
        return {};
    }
    return query.text(0);
}

std::int64_t GroupStore::addPost(Post post)
{
    post.seq = appendLog(LogKind::ePost, post.id);
    Statement insert(database_, std::string("INSERT INTO hosted_posts (") + kPostColumns
            + ") VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");
    insert.bind(1, post.id);
    insert.bind(2, post.author);
    insert.bind(3, post.type);
    insert.bind(4, post.text);
    insert.bind(5, post.mediaName);
    insert.bind(6, post.mime);
    insert.bind(7, post.media);
    insert.bind(8, post.durationMs);
    insert.bind(9, post.replyTo);
    insert.bind(10, post.sentAt);
    insert.bind(11, flag(post.edited));
    insert.bind(12, flag(post.deleted));
    insert.bind(13, post.seq);
    (void)insert.step();
    if (!post.partOf.empty()) {
        Statement part(database_, "INSERT OR REPLACE INTO hosted_post_albums (id, partOf) VALUES (?, ?)");
        part.bind(1, post.id);
        part.bind(2, post.partOf);
        (void)part.step();
    }
    if (!post.offer.empty()) {
        Statement offer(database_,
            "INSERT OR REPLACE INTO hosted_post_offers (id, infohash, offer) VALUES (?, ?, ?)");
        offer.bind(1, post.id);
        offer.bind(2, post.infoHash);
        offer.bind(3, post.offer);
        (void)offer.step();
    }
    return post.seq;
}

void GroupStore::updatePost(const Post& post)
{
    Statement update(database_, "UPDATE hosted_posts SET text = ?, edited = ? WHERE id = ?");
    update.bind(1, post.text);
    update.bind(2, flag(post.edited));
    update.bind(3, post.id);
    (void)update.step();
}

void GroupStore::erasePost(const std::string& id)
{
    Statement update(database_, "UPDATE hosted_posts SET deleted = 1, text = '', media = NULL, mediaName = '',"
                                " mime = '', durationMs = 0 WHERE id = ?");
    update.bind(1, id);
    (void)update.step();
    Statement offer(database_, "DELETE FROM hosted_post_offers WHERE id = ?");
    offer.bind(1, id);
    (void)offer.step();
}

std::vector<Post> GroupStore::recentPosts(const std::int64_t limit) const
{
    Statement query(database_, std::string("SELECT ") + kPostSelect
            + " FROM hosted_posts ORDER BY seq DESC LIMIT ?");
    query.bind(1, limit);
    std::vector<Post> posts;
    while (query.step()) {
        posts.push_back(readPost(query));
    }
    return posts;
}

void GroupStore::dropMediaBefore(const std::int64_t seq)
{
    Statement update(database_, "UPDATE hosted_posts SET media = NULL WHERE seq <= ? AND media IS NOT NULL");
    update.bind(1, seq);
    (void)update.step();
}

void GroupStore::dropSpentBefore(const std::int64_t seq)
{
    Statement log(database_, "DELETE FROM hosted_log WHERE seq <= ?");
    log.bind(1, seq);
    (void)log.step();
    Statement roster(database_, "DELETE FROM hosted_roster WHERE seq <= ?");
    roster.bind(1, seq);
    (void)roster.step();
    Statement posts(database_, "DELETE FROM hosted_posts WHERE seq <= ?"
                              " AND id NOT IN (SELECT postId FROM hosted_log)");
    posts.bind(1, seq);
    (void)posts.step();
    Statement reactions(
        database_, "DELETE FROM hosted_reactions WHERE postId NOT IN (SELECT id FROM hosted_posts)");
    (void)reactions.step();
    Statement albums(
        database_, "DELETE FROM hosted_post_albums WHERE id NOT IN (SELECT id FROM hosted_posts)");
    (void)albums.step();
    Statement offers(
        database_, "DELETE FROM hosted_post_offers WHERE id NOT IN (SELECT id FROM hosted_posts)");
    (void)offers.step();
}

std::int64_t GroupStore::appendLog(const LogKind kind, const std::string& postId)
{
    Statement insert(database_, "INSERT INTO hosted_log (kind, postId) VALUES (?, ?)");
    insert.bind(1, std::string(kLogKindNames[static_cast<std::size_t>(kind)]));
    insert.bind(2, postId);
    (void)insert.step();
    return database_.lastInsertId();
}

std::vector<LogEntry> GroupStore::logAfter(const std::int64_t seq, const std::int64_t limit) const
{
    Statement query(database_, "SELECT seq, kind, postId FROM hosted_log WHERE seq > ? ORDER BY seq LIMIT ?");
    query.bind(1, seq);
    query.bind(2, limit);
    std::vector<LogEntry> entries;
    while (query.step()) {
        entries.push_back({query.number(0), logKindFromName(query.text(1)), query.text(2)});
    }
    return entries;
}

std::int64_t GroupStore::lastSeq() const
{
    Statement query(database_, "SELECT COALESCE(MAX(seq), 0) FROM hosted_log");
    if (!query.step()) {
        return 0;
    }
    return query.number(0);
}

std::int64_t GroupStore::seqBeforeLastPosts(const std::int64_t count) const
{
    if (count <= 0) {
        return lastSeq();
    }
    Statement query(database_, "SELECT seq FROM hosted_posts WHERE deleted = 0 ORDER BY seq DESC"
                               " LIMIT 1 OFFSET ?");
    query.bind(1, count - 1);
    if (!query.step()) {
        return 0;
    }
    return query.number(0) - 1;
}

std::map<std::string, HistoryRun> GroupStore::historyRuns() const
{
    Statement query(database_, "SELECT fingerprint, upTo, total FROM hosted_history");
    std::map<std::string, HistoryRun> runs;
    while (query.step()) {
        runs[query.text(0)] = {query.number(1), query.number(2)};
    }
    return runs;
}

void GroupStore::setHistoryRun(const std::string& fingerprint, const HistoryRun& run)
{
    Statement upsert(database_, "INSERT OR REPLACE INTO hosted_history (fingerprint, upTo, total) VALUES (?, ?, ?)");
    upsert.bind(1, fingerprint);
    upsert.bind(2, run.upTo);
    upsert.bind(3, run.total);
    (void)upsert.step();
}

void GroupStore::endHistoryRun(const std::string& fingerprint)
{
    Statement remove(database_, "DELETE FROM hosted_history WHERE fingerprint = ?");
    remove.bind(1, fingerprint);
    (void)remove.step();
}

std::int64_t GroupStore::postsBetween(
    const std::int64_t after, const std::int64_t upTo, const std::string& leavingOut) const
{
    Statement query(database_, "SELECT COUNT(*) FROM hosted_posts WHERE deleted = 0 AND seq > ? AND seq <= ?"
                               " AND author <> ?");
    query.bind(1, after);
    query.bind(2, upTo);
    query.bind(3, leavingOut);
    return query.step() ? query.number(0) : 0;
}

std::int64_t GroupStore::appendRoster(const RosterChange& change)
{
    const std::int64_t seq = appendLog(LogKind::eRoster, {});
    Statement insert(database_,
        "INSERT INTO hosted_roster (seq, added, name, fingerprint, total) VALUES (?, ?, ?, ?, ?)");
    insert.bind(1, seq);
    insert.bind(2, static_cast<std::int64_t>(change.kind));
    insert.bind(3, change.name);
    insert.bind(4, change.fingerprint);
    insert.bind(5, change.total);
    (void)insert.step();
    return seq;
}

std::optional<RosterChange> GroupStore::roster(const std::int64_t seq) const
{
    Statement query(
        database_, "SELECT added, name, fingerprint, total FROM hosted_roster WHERE seq = ?");
    query.bind(1, seq);
    if (!query.step()) {
        return std::nullopt;
    }
    return RosterChange{
        static_cast<RosterKind>(query.number(0)), query.text(1), query.text(2), query.number(3)};
}

void GroupStore::setPinned(const std::string& postId, const bool pinned)
{
    Statement change(database_, pinned ? "INSERT OR IGNORE INTO hosted_pins (postId) VALUES (?)"
                                       : "DELETE FROM hosted_pins WHERE postId = ?");
    change.bind(1, postId);
    (void)change.step();
}

bool GroupStore::pinned(const std::string& postId) const
{
    Statement query(database_, "SELECT 1 FROM hosted_pins WHERE postId = ?");
    query.bind(1, postId);
    return query.step();
}

void GroupStore::setReaction(
    const std::string& postId, const std::string& member, const std::string& emoji)
{
    if (emoji.empty()) {
        Statement remove(database_, "DELETE FROM hosted_reactions WHERE postId = ? AND member = ?");
        remove.bind(1, postId);
        remove.bind(2, member);
        (void)remove.step();
        return;
    }
    Statement upsert(database_, "INSERT OR REPLACE INTO hosted_reactions (postId, member, emoji)"
                                " VALUES (?, ?, ?)");
    upsert.bind(1, postId);
    upsert.bind(2, member);
    upsert.bind(3, emoji);
    (void)upsert.step();
}

std::map<std::string, std::int64_t> GroupStore::reactionCounts(
    const std::string& postId, const std::string& leavingOut) const
{
    Statement query(database_, "SELECT emoji, COUNT(*) FROM hosted_reactions"
                               " WHERE postId = ? AND member <> ? GROUP BY emoji");
    query.bind(1, postId);
    query.bind(2, leavingOut);
    std::map<std::string, std::int64_t> counts;
    while (query.step()) {
        counts[query.text(0)] = query.number(1);
    }
    return counts;
}

void GroupStore::setIntro(const std::string& fingerprint, const std::string& text)
{
    if (text.empty()) {
        forgetIntro(fingerprint);
        return;
    }
    Statement upsert(database_, "INSERT INTO hosted_intros (fingerprint, text) VALUES (?, ?)"
                                " ON CONFLICT (fingerprint) DO UPDATE SET text = excluded.text");
    upsert.bind(1, fingerprint);
    upsert.bind(2, text);
    (void)upsert.step();
}

void GroupStore::forgetIntro(const std::string& fingerprint)
{
    Statement remove(database_, "DELETE FROM hosted_intros WHERE fingerprint = ?");
    remove.bind(1, fingerprint);
    (void)remove.step();
}

JoinRequest GroupStore::addRequest(const std::string& fingerprint, const std::int64_t at)
{
    Statement insert(database_, "INSERT OR IGNORE INTO hosted_requests (fingerprint, at) VALUES (?, ?)");
    insert.bind(1, fingerprint);
    insert.bind(2, at);
    (void)insert.step();
    const std::optional<JoinRequest> held = requestOf(fingerprint);
    if (!held) {
        throw std::runtime_error("group store: a request was not recorded");
    }
    return *held;
}

std::optional<JoinRequest> GroupStore::request(const std::int64_t number) const
{
    Statement query(database_, std::string(kRequestRows) + " WHERE number = ?");
    query.bind(1, number);
    if (!query.step()) {
        return std::nullopt;
    }
    return JoinRequest{query.number(0), query.text(1), query.number(2), query.text(3)};
}

std::optional<JoinRequest> GroupStore::requestOf(const std::string& fingerprint) const
{
    Statement query(database_, std::string(kRequestRows) + " WHERE hosted_requests.fingerprint = ?");
    query.bind(1, fingerprint);
    if (!query.step()) {
        return std::nullopt;
    }
    return JoinRequest{query.number(0), query.text(1), query.number(2), query.text(3)};
}

std::vector<JoinRequest> GroupStore::requests() const
{
    Statement query(database_, std::string(kRequestRows) + " ORDER BY number");
    std::vector<JoinRequest> requests;
    while (query.step()) {
        requests.push_back({query.number(0), query.text(1), query.number(2), query.text(3)});
    }
    return requests;
}

void GroupStore::removeRequest(const std::int64_t number)
{
    Statement intro(database_, "DELETE FROM hosted_intros WHERE fingerprint ="
                               " (SELECT fingerprint FROM hosted_requests WHERE number = ?)");
    intro.bind(1, number);
    (void)intro.step();
    Statement remove(database_, "DELETE FROM hosted_requests WHERE number = ?");
    remove.bind(1, number);
    (void)remove.step();
    Statement cards(database_, "DELETE FROM hosted_cards WHERE number = ?");
    cards.bind(1, number);
    (void)cards.step();
}

void GroupStore::dropRequestOf(const std::string& fingerprint)
{
    if (const std::optional<JoinRequest> held = requestOf(fingerprint)) {
        removeRequest(held->number);
    }
    forgetIntro(fingerprint);
}

void GroupStore::addCard(
    const std::int64_t number, const std::string& admin, const std::string& messageId)
{
    Statement insert(database_, "INSERT OR REPLACE INTO hosted_cards (number, admin, messageId)"
                                " VALUES (?, ?, ?)");
    insert.bind(1, number);
    insert.bind(2, admin);
    insert.bind(3, messageId);
    (void)insert.step();
}

std::vector<RequestCard> GroupStore::cards(const std::int64_t number) const
{
    Statement query(database_, "SELECT admin, messageId FROM hosted_cards WHERE number = ?");
    query.bind(1, number);
    std::vector<RequestCard> cards;
    while (query.step()) {
        cards.push_back({query.text(0), query.text(1)});
    }
    return cards;
}

std::optional<std::int64_t> GroupStore::contactAskAt(
    const std::string& requester, const std::string& author) const
{
    Statement query(
        database_, "SELECT at FROM hosted_contact_asks WHERE requester = ? AND author = ?");
    query.bind(1, requester);
    query.bind(2, author);
    if (!query.step()) {
        return std::nullopt;
    }
    return query.number(0);
}

void GroupStore::noteContactAsk(
    const std::string& requester, const std::string& author, const std::int64_t at)
{
    Statement upsert(database_,
        "INSERT OR REPLACE INTO hosted_contact_asks (requester, author, at) VALUES (?, ?, ?)");
    upsert.bind(1, requester);
    upsert.bind(2, author);
    upsert.bind(3, at);
    (void)upsert.step();
}

std::optional<std::int64_t> GroupStore::offlineSince(const std::string& fingerprint) const
{
    Statement query(database_, "SELECT since FROM hosted_offline WHERE fingerprint = ?");
    query.bind(1, fingerprint);
    if (!query.step()) {
        return std::nullopt;
    }
    return query.number(0);
}

void GroupStore::markOffline(const std::string& fingerprint, const std::int64_t at)
{
    Statement insert(
        database_, "INSERT OR IGNORE INTO hosted_offline (fingerprint, since) VALUES (?, ?)");
    insert.bind(1, fingerprint);
    insert.bind(2, at);
    (void)insert.step();
}

void GroupStore::clearOffline(const std::string& fingerprint)
{
    Statement remove(database_, "DELETE FROM hosted_offline WHERE fingerprint = ?");
    remove.bind(1, fingerprint);
    (void)remove.step();
}

}  // namespace bazarish::bot
