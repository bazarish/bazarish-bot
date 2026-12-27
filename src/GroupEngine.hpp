// Bazarish project (c) 2026
#pragma once

#include "GroupCopy.hpp"
#include "GroupStore.hpp"
#include "NameRules.hpp"

#include <Session.hpp>

#include <nlohmann/json.hpp>

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace bazarish::bot {

inline constexpr std::int64_t kMemberCountPeriodMs = 60 * 60 * 1000;
inline constexpr std::int64_t kSweepMs = 30 * 1000;
inline constexpr std::int64_t kDeadAfterDays = 30;
inline constexpr std::int64_t kMsPerDay = 24 * 60 * 60 * 1000;
inline constexpr std::int64_t kDeadAfterMs = kDeadAfterDays * kMsPerDay;
inline constexpr std::int64_t kContactAskEveryMs = kMsPerDay;
inline constexpr std::int64_t kLeastPostsKept = 10;
inline constexpr std::size_t kMaxRelaysInFlight = 16;
inline constexpr std::int64_t kPostWindowMs = 60 * 1000;
inline constexpr std::size_t kMaxPostsPerWindow = 30;
inline constexpr std::int64_t kRateLimitPauseMs = 60 * 1000;

struct GroupLink {
    using Outcome = std::function<void(const client::OutboundCourier::Outcome&)>;

    std::function<void(const std::string& peer)> accept;
    std::function<std::string(const std::string& peer, const std::string& text,
        const client::InlineKeyboard& keyboard, Outcome done)>
        tell;
    std::function<void(const std::string& peer, const std::string& messageId,
        const std::string& text, const client::InlineKeyboard& keyboard)>
        retell;
    std::function<void(const std::string& peer, const std::vector<client::RelayedPost>& posts,
        client::DeliveryWatch watch)>
        relay;
    std::function<void(const std::string& peer, Outcome done)> state;
    std::function<void(const std::string& peer, const std::string& messageId)> receipt;
    std::function<std::string(const std::string& peer)> descriptor;
    std::function<std::string(const std::string& peer)> name;
    std::function<void(const std::string& peer)> forget;
    std::function<void(const std::string& peer)> withdraw;
    std::function<std::size_t(const std::vector<client::RelayedPost>& posts)> fitting;
    std::function<std::optional<Bytes>(const std::string& id, const std::string& type)> media;
    std::function<void(const std::string& peer, const std::string& infoHash)> askToSeed;
    std::function<void(const std::string& reason)> storageFailed;
};

class GroupEngine {
public:
    using Clock = std::function<std::int64_t()>;

    GroupEngine(const std::filesystem::path& file, GroupLink link, Clock clock);
    ~GroupEngine();

    GroupEngine(const GroupEngine&) = delete;
    GroupEngine& operator=(const GroupEngine&) = delete;

    void start();
    void stop();

    void onIncoming(const client::IncomingMessage& message);
    client::GroupBlock blockFor(const std::string& peer) const;

    GroupConfig config() const;
    void setConfig(const GroupConfig& config);
    void setKeepsHistory(bool keeps);
    std::vector<Member> members() const;
    void setAdmin(const std::string& fingerprint, bool admin);
    void setContactable(const std::string& fingerprint, bool contactable);
    void exclude(const std::string& fingerprint);
    void block(const std::string& fingerprint);
    void unblock(const std::string& fingerprint);
    std::vector<JoinRequest> requests() const;
    void decide(std::int64_t number, bool allow);
    std::vector<Post> posts(std::int64_t limit) const;
    std::map<std::string, std::int64_t> reactionCounts(const std::string& postId) const;
    void deletePost(const std::string& id);
    void hostPost(const std::string& id, const std::string& text);

    void pumpOnce();
    void refreshMemberCount();
    void dropSpent();

private:
    using Actions = std::vector<std::function<void()>>;

    struct Prefetched {
        std::optional<Bytes> media;
        std::optional<nlohmann::json> offer;
        bool fits = false;
        std::string offeredName;
    };

    void receiptLocked(const client::IncomingMessage& message, Actions& actions);
    void handleLocked(
        const client::IncomingMessage& message, const Prefetched& prefetched, Actions& actions);
    void joinLocked(Member& member, Actions& actions);
    void admitLocked(Member& member);
    void beginHistoryLocked(const Member& member);
    void endHistoryLocked(const std::string& peer);
    void decideLocked(std::int64_t number, bool allow, const std::string& byName, Actions& actions);
    void postLocked(Member& member, const client::IncomingMessage& message,
        const Prefetched& prefetched, Actions& actions);
    void commandLocked(Member& member, const std::string& line, Actions& actions);
    void renameLocked(Member& member, const client::IncomingMessage& message, Actions& actions);
    std::optional<NameCheck> freeNameLocked(
        const std::string& peer, const std::string& wanted, Actions& actions);
    void excludeLocked(const std::string& fingerprint, Actions& actions);
    void blockLocked(const std::string& fingerprint, Actions& actions);
    void deletePostLocked(const std::string& id);
    void askSeedLocked(const std::string& infoHash, Actions& actions);
    void tellLocked(const std::string& peer, Copy key, const std::vector<std::string>& values,
        Actions& actions, const client::InlineKeyboard& keyboard = {});
    void sayLocked(const std::string& peer, const std::string& words, Actions& actions,
        const client::InlineKeyboard& keyboard = {});
    void nameAndJoinLocked(Member& member, const std::string& offered, Actions& actions);
    void offerSettingsLocked(const Member& member, Actions& actions);
    void showSettingsLocked(const Member& member, const std::string& ref, Actions& actions);
    client::InlineKeyboard settingsKeyboardLocked(const Member& member) const;
    std::string chatDescriptor(const Member& member) const;
    std::string text(Copy key, const std::vector<std::string>& values = {}) const;
    bool writesLocked(const Member& member) const;
    bool postAllowedLocked(const std::string& fingerprint, Actions& actions);
    void saveLocked(const Member& member);
    void deliveredLocked(const std::string& fingerprint, std::int64_t seq, bool carriedList,
        const client::OutboundCourier::Outcome& outcome);
    void holdLocked(const std::string& fingerprint);
    bool deadLocked(const std::string& fingerprint) const;
    // True when the member has waited long enough to count as gone.
    bool waitingLocked(const std::string& fingerprint);
    GroupLink::Outcome watchRefusal(const std::string& peer);
    void refusedLocked(const std::string& fingerprint);
    void goneLocked(const std::string& fingerprint);
    void noteRosterLocked(const Member& before, const Member& after);
    std::int64_t memberTotalLocked() const;
    bool contactableLocked(const std::string& fingerprint) const;
    void queueListLocked(const std::string& peer);
    std::optional<std::function<void()>> nextRelayLocked(Member& member);
    client::RelayedPost relayedLocked(const Post& post) const;
    void run(Actions& actions);
    void nudge();
    void markStaleLocked(bool members);
    // Until the member count, the media sweep, a paused or a held member is due; none without one.
    std::optional<std::int64_t> untilDueLocked() const;
    void loop();
    void untilStorageFails(const std::function<void()>& work);

    GroupStore store_;
    GroupLink link_;
    Clock clock_;
    GroupConfig config_;
    std::map<std::string, Member> members_;
    // Relays held until something comes from the member: a full mailbox or a local failure.
    std::set<std::string> held_;
    std::map<std::string, std::int64_t> pausedUntil_;
    std::map<std::string, bool> inFlight_;
    // In flight to a member whose server does not answer: held by the outbox, not by a slot.
    std::set<std::string> waiting_;
    std::set<std::string> renaming_;
    struct HistoryProgress {
        HistoryRun run;
        // Through the relays handed to the outbox, delivered or not.
        std::int64_t done = 0;
    };
    std::map<std::string, HistoryProgress> histories_;
    std::map<std::string, std::string> joinRequests_;
    std::map<std::string, std::int64_t> seedAskedAt_;
    struct PostWindow {
        std::int64_t startedAt = 0;
        std::size_t posts = 0;
        bool told = false;
    };
    std::map<std::string, PostWindow> postWindows_;
    // Member list letters waiting for the member's next relay, and the log seq they reflect.
    std::map<std::string, std::vector<client::RelayedPost>> listOut_;
    std::map<std::string, std::int64_t> listThrough_;
    std::int64_t memberCount_ = 0;
    std::int64_t countedAt_ = 0;
    std::int64_t sweptAt_ = 0;
    bool countStale_ = false;
    bool sweepStale_ = false;
    bool keepsHistory_ = true;

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    bool stopping_ = false;
    bool nudged_ = false;
    bool storageDown_ = false;
    std::thread pump_;
};

}  // namespace bazarish::bot
