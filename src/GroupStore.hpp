// Bazarish project (c) 2026
#pragma once

#include "Database.hpp"

#include <Session.hpp>

#include <bazarish/Bytes.hpp>
#include <bazarish/I2pTorrents.hpp>

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace bazarish::bot {

inline constexpr std::int64_t kDefaultHistorySize = 50;
inline constexpr const char* kDefaultGroupLanguage = "en";

enum class JoinMode {
    eOpen,
    eApproval,
};

enum class MemberState {
    eNaming,
    ePending,
    eMember,
    eLeft,
    eBanned,
};

enum class LogKind {
    ePost,
    eEdit,
    eDelete,
    eReactions,
    eRoster,
    ePin,
};

struct GroupConfig {
    client::GroupKind kind = client::GroupKind::eGroup;
    JoinMode joinMode = JoinMode::eOpen;
    std::int64_t historySize = kDefaultHistorySize;
    bool contactRequests = true;
    std::string language = kDefaultGroupLanguage;
    std::int64_t timer = client::kChatTimerOff;
};

struct Member {
    std::string fingerprint;
    std::string name;
    std::string nameKey;
    MemberState state = MemberState::eNaming;
    bool admin = false;
    bool contactable = true;
    std::int64_t cursor = 0;
    std::int64_t historyFrom = 0;
    std::int64_t joinedAt = 0;
    std::int64_t offlineSince = 0;
};

struct Post {
    std::string id;
    std::string author;
    std::string type;
    std::string text;
    std::string mediaName;
    std::string mime;
    Bytes media;
    std::int64_t durationMs = 0;
    // A file announced as a torrent: its `file` body as the author sent it.
    std::string offer;
    std::string infoHash;
    std::string replyTo;
    std::string partOf;
    std::int64_t sentAt = 0;
    bool edited = false;
    bool deleted = false;
    std::int64_t seq = 0;
};

struct LogEntry {
    std::int64_t seq = 0;
    LogKind kind = LogKind::ePost;
    std::string postId;
};

enum class RosterKind { eRemoved, eAdded, eChanged };

struct RosterChange {
    RosterKind kind = RosterKind::eRemoved;
    std::string name;
    std::string fingerprint;
    std::int64_t total = 0;
};

// The posts a newcomer receives before new ones: those through this log seq.
struct HistoryRun {
    std::int64_t upTo = 0;
    std::int64_t total = 0;
};

struct JoinRequest {
    std::int64_t number = 0;
    std::string fingerprint;
    std::int64_t at = 0;
    std::string intro;
};

struct RequestCard {
    std::string admin;
    std::string messageId;
};

std::string joinModeName(JoinMode mode);
JoinMode joinModeFromName(const std::string& name);
std::string memberStateName(MemberState state);
std::string groupKindName(client::GroupKind kind);
client::GroupKind groupKindFromName(const std::string& name);

class GroupStore {
public:
    explicit GroupStore(const std::filesystem::path& file);

    GroupConfig config() const;
    void setConfig(const GroupConfig& config);

    std::vector<Member> members() const;
    void putMember(const Member& member);

    std::optional<Post> post(const std::string& id) const;
    std::optional<Post> postOffering(const std::string& infoHash) const;
    std::string postBefore(std::int64_t seq) const;
    std::int64_t addPost(Post post);
    void updatePost(const Post& post);
    void erasePost(const std::string& id);
    std::vector<Post> recentPosts(std::int64_t limit) const;
    void dropMediaBefore(std::int64_t seq);
    void dropSpentBefore(std::int64_t seq);

    std::int64_t appendLog(LogKind kind, const std::string& postId);
    std::vector<LogEntry> logAfter(std::int64_t seq, std::int64_t limit) const;
    std::int64_t lastSeq() const;
    std::int64_t seqBeforeLastPosts(std::int64_t count) const;

    std::map<std::string, HistoryRun> historyRuns() const;
    void setHistoryRun(const std::string& fingerprint, const HistoryRun& run);
    void endHistoryRun(const std::string& fingerprint);
    // Posts with after < seq <= upTo that this member did not write.
    std::int64_t postsBetween(std::int64_t after, std::int64_t upTo, const std::string& leavingOut) const;

    std::int64_t appendRoster(const RosterChange& change);
    std::optional<RosterChange> roster(std::int64_t seq) const;

    void setReaction(const std::string& postId, const std::string& member, const std::string& emoji);
    void setPinned(const std::string& postId, bool pinned);
    bool pinned(const std::string& postId) const;
    std::map<std::string, std::int64_t> reactionCounts(
        const std::string& postId, const std::string& leavingOut) const;

    void setIntro(const std::string& fingerprint, const std::string& text);
    void forgetIntro(const std::string& fingerprint);
    JoinRequest addRequest(const std::string& fingerprint, std::int64_t at);
    std::optional<JoinRequest> request(std::int64_t number) const;
    std::optional<JoinRequest> requestOf(const std::string& fingerprint) const;
    std::vector<JoinRequest> requests() const;
    void removeRequest(std::int64_t number);
    void dropRequestOf(const std::string& fingerprint);
    void addCard(std::int64_t number, const std::string& admin, const std::string& messageId);
    std::vector<RequestCard> cards(std::int64_t number) const;

    std::optional<std::int64_t> contactAskAt(
        const std::string& requester, const std::string& author) const;
    void noteContactAsk(const std::string& requester, const std::string& author, std::int64_t at);

    std::optional<std::int64_t> offlineSince(const std::string& fingerprint) const;
    void markOffline(const std::string& fingerprint, std::int64_t at);
    void clearOffline(const std::string& fingerprint);

private:
    Database database_;
};

}  // namespace bazarish::bot
