#include "stream_notify.h"

#include <nlohmann/json.hpp>

#include <cstdio>
#include <cstring>
#include <string>

static int fails;

static void check(int ok, const char *what) {
    if (!ok) {
        std::fprintf(stderr, "notify json self-test FAILED: %s\n", what);
        fails++;
    }
}

int main() {
    char buf[8192];
    const char *name = "Alice \"A\"";
    if (stream_notify_build_json(name, "call:123:456", "deadbeef", "cafebabe",
                                 1, buf, sizeof(buf))) {
        std::fprintf(stderr, "notify json self-test: build failed\n");
        return 1;
    }
    auto j = nlohmann::json::parse(buf, nullptr, false);
    check(!j.is_discarded(), "valid JSON");
    if (j.is_object()) {
        const auto &raw = j["rawData"];
        check(raw["viewTemplateType"] == "InteractiveToastTemplateB", "template");
        check(raw["channelType"] == "Downloads", "channel type");
        check(raw["useCaseId"] == "IDC", "use case");
        check(!raw.contains("soundEffect"), "rawData is not the sound owner");
        check(j["soundEffect"] == "none", "silent top-level platform cue");
        check(!raw.contains("platformViews"), "optional preview view omitted");
        const auto &view = raw["viewData"];
        check(!view["icon"]["parameters"].contains("iconSize"), "default icon size");
        check(view["subMessage"]["body"] == "Discord", "discord sub-message");
        check(view["message"]["body"] == std::string("Alice \"A\" started streaming"), "message");
        check(view["icon"]["type"] == "Url", "icon url");
        check(view["icon"]["parameters"]["url"] == "/user/data/notifi/dng_discord.png", "icon path");
        check(view["actions"].is_array() && view["actions"].size() == 3, "three actions");
        check(view["actions"][0]["actionType"] == "DeepLink", "watch action type");
        check(view["actions"][0]["defaultFocus"] == true, "watch focus");
        check(view["actions"][0]["parameters"]["actionUrl"] ==
              "http://127.0.0.1:8099/api/notify/watch?t=deadbeef&mode=full",
              "watch action URL");
        check(view["actions"][1]["actionName"] == "Watch in PiP", "PiP action");
        check(view["actions"][1]["parameters"]["actionUrl"] ==
              "http://127.0.0.1:8099/api/notify/watch?t=cafebabe&mode=pip",
              "PiP action URL");
        check(view["actions"][2]["actionName"] == "Open Discord", "open discord action");
        check(view["actions"][2]["parameters"]["type"] == "ActionCardDiscordInfo",
              "open discord action card type");
        check(view["actions"][2]["parameters"]["param"]["discordChannelId"] == "123",
              "open discord channel param");
        check(j["createdDateTime"].is_string(), "timestamp");
        check(j["isSummaryProhibited"] == true, "notification stays standalone");
        check(j["localNotificationId"].is_string() && !j["localNotificationId"].get<std::string>().empty(),
              "local id");
    }

    if (stream_notify_build_json("Bob", "guild:1:2", "", "", 0, buf, sizeof(buf))) {
        std::fprintf(stderr, "notify json self-test: second build failed\n");
        return 1;
    }
    auto j2 = nlohmann::json::parse(buf, nullptr, false);
    check(!j2.is_discarded(), "valid JSON without a watch token");
    if (j2.is_object()) {
        const auto &view = j2["rawData"]["viewData"];
        check(view["icon"]["type"] == "Predefined", "fallback icon");
        check(view["icon"]["parameters"]["icon"] == "share_screen", "fallback icon name");
        check(view["actions"].size() == 1, "only open discord without token");
        check(view["actions"][0]["defaultFocus"] == true, "open discord focused without token");
    }

    char tiny[8];
    check(stream_notify_build_json("Bob", "guild:1:2", "x", "y", 1, tiny, sizeof(tiny)) != 0,
          "small output buffer rejected");

    if (fails) return 1;
    std::puts("notify json self-test ok");
    return 0;
}
