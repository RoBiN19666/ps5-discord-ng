#include "stream_notify.h"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>

namespace {

using json = nlohmann::json;

uint64_t notification_id(const std::string &key) {
    uint64_t h = 1469598103934665603ULL;
    for (unsigned char c : key) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    return h ? h : 1;
}

void parse_stream_key(const std::string &key, std::string &channel, std::string &guild) {
    channel.clear();
    guild.clear();
    if (key.rfind("call:", 0) == 0) {
        size_t a = 5;
        size_t b = key.find(':', a);
        if (b != std::string::npos) channel = key.substr(a, b - a);
    } else if (key.rfind("guild:", 0) == 0) {
        size_t a = 6;
        size_t b = key.find(':', a);
        if (b != std::string::npos) {
            guild = key.substr(a, b - a);
            size_t c = key.find(':', b + 1);
            if (c != std::string::npos) channel = key.substr(b + 1, c - b - 1);
        }
    }
}

} // namespace

extern "C" int stream_notify_build_json(const char *name, const char *stream_key,
                                        const char *token_full, const char *token_pip,
                                        int have_icon,
                                        char *out, size_t cap) {
    if (!name || !*name || !stream_key || !*stream_key || !out || cap == 0) return -1;
    try {
        json view;
        if (have_icon) {
            view["icon"] = {
                {"type", "Url"},
                {"parameters", {{"url", "/user/data/notifi/dng_discord.png"}}}
            };
        } else {
            view["icon"] = {
                {"type", "Predefined"},
                {"parameters", {{"icon", "share_screen"}}}
            };
        }
        view["subMessage"] = {{"body", "Discord"}};
        view["message"] = {{"body", std::string(name) + " started streaming"}};
        view["extraMessage"] = {{"body", "Watch full screen or in the PiP window"}};

        json actions = json::array();
        if (token_full && *token_full) {
            std::string url = "http://127.0.0.1:8099/api/notify/watch?t=" +
                              std::string(token_full) + "&mode=full";
            actions.push_back({
                {"actionName", "Watch stream"},
                {"actionType", "DeepLink"},
                {"defaultFocus", true},
                {"parameters", {{"actionUrl", url}}}
            });
        }
        if (token_pip && *token_pip) {
            std::string url = "http://127.0.0.1:8099/api/notify/watch?t=" +
                              std::string(token_pip) + "&mode=pip";
            actions.push_back({
                {"actionName", "Watch in PiP"},
                {"actionType", "DeepLink"},
                {"defaultFocus", false},
                {"parameters", {{"actionUrl", url}}}
            });
        }
        actions.push_back({
            {"actionName", "Open Discord"},
            {"actionType", "ActionCardLink"},
            {"defaultFocus", !((token_full && *token_full) || (token_pip && *token_pip))},
            {"parameters", {{"type", "ActionCardDiscordInfo"},
                            {"param", [&]() {
                                std::string channel, guild;
                                parse_stream_key(stream_key, channel, guild);
                                return json{
                                    {"discordChannelId", channel},
                                    {"discordVoiceChatChannelId", channel},
                                    {"discordVoiceChatGuildId", guild},
                                    {"discordGuildId", guild},
                                    {"discordChannelName", name},
                                    {"screen", guild.empty() ? "dm-info" : "server-info"}
                                };
                            }()}}}
        });
        view["actions"] = actions;

        time_t now = time(nullptr);
        struct tm tmv;
        gmtime_r(&now, &tmv);
        char created[40];
        strftime(created, sizeof(created), "%Y-%m-%dT%H:%M:%S.000Z", &tmv);
        std::string id = std::to_string(notification_id(stream_key));

        json raw = {
            {"viewTemplateType", "InteractiveToastTemplateB"},
            {"channelType", "Downloads"},
            {"useCaseId", "IDC"},
            {"toastOverwriteType", "No"},
            {"isImmediate", true},
            {"priority", 100},
            {"viewData", view},
        };
        json root = {
            {"rawData", raw},
            {"createdDateTime", created},
            /* Keep each stream alert standalone; these fields are read from the
             * top-level notification model, not from rawData. */
            {"soundEffect", "none"},
            {"isSummaryProhibited", true},
            {"localNotificationId", id}
        };
        std::string payload = root.dump(-1, ' ', false, json::error_handler_t::replace);
        if (payload.size() + 1 > cap) return -1;
        memcpy(out, payload.c_str(), payload.size() + 1);
        return 0;
    } catch (...) {
        return -1;
    }
}
