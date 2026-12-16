// test/test-lgsettings.js, against the native rows and writes.
#include "domain/names.hpp"
#include "service/lg_settings.hpp"
#include <cassert>
#include <string>
#include <vector>

using cleantv::Json;
using namespace cleantv::service;

namespace {
Json row(const Json &rows, const std::string &id) {
    for (const Json &candidate : rows.items())
        if (candidate["id"].string() == id) return candidate;
    return Json();
}

std::vector<std::string> ids(const Json &rows) {
    std::vector<std::string> out;
    for (const Json &candidate : rows.items()) out.push_back(candidate["id"].string());
    return out;
}

Json response(const std::vector<std::string> &sections, const char *settings,
              const char *descriptions = "{}") {
    return lgSettingsRows(sections, Json::parse(settings), Json::parse(descriptions), Json::object());
}
} // namespace

int main() {
    // 1. Only the rows the TV has come back, one read per category of the section.
    // A B8-like TV: no screen saver ads, no smart tips, no Content Recommendation.
    {
        const std::vector<std::string> categories = lgSettingsCategories({"promotions"});
        assert((categories == std::vector<std::string>{"general", "other", "option"}));
        const Json r = response({"promotions"},
            R"({"general":{"homePromotion":"on","adCookie":"on"},"other":{},"option":{"livePromotion":"off"}})");
        assert((ids(r) == std::vector<std::string>{"homePromotion", "livePromotion"}));
        assert(row(r, "homePromotion")["on"].boolean());
        assert(!row(r, "livePromotion")["on"].boolean());
    }

    // 2. Writing stores LG's value for the row.
    {
        Json request = Json::object();
        request.set("id", Json::text("homePromotion"));
        request.set("on", Json::flag(false));
        const LgSettingWrite write = lgSettingWrite(request);
        assert(write.handled && write.valid);
        assert(write.category == "general" && write.key == "homePromotion");
        assert(write.storedValue.string() == "off");
    }

    // 3. Choices and numbers take only their own values, and the TV's own keys.
    {
        const Json r = response({"game"},
            R"({"other":{"gameGenre":"Standard","blackStabilizer":10},"sound":{"aigamesound":"on"}})");
        assert(row(r, "gameGenre")["type"].string() == "choice");
        assert(row(r, "gameGenre")["value"].string() == "Standard");
        assert(row(r, "blackStabilizer")["min"].number() == 0);
        assert(row(r, "aigamesound")["on"].boolean());
        assert(!row(r, "enableALLM").valid());  // a key the TV lacks is left out

        const auto write = [](const char *id, const char *value) {
            return lgSettingWrite(Json::parse(std::string("{\"id\":\"") + id + "\",\"value\":" + value + "}"));
        };
        assert(write("gameGenre", "\"FPS\"").valid);
        assert(write("gameGenre", "\"FPS\"").storedValue.string() == "FPS");
        assert(!write("gameGenre", "\"Racing\"").valid);
        assert(!write("gameGenre", "\"Racing\"").error.empty());
        assert(!write("blackStabilizer", "21").valid);
        assert(!write("blackStabilizer", "1.5").valid);
        assert(!write("blackStabilizer", "\"15\"").valid);
        assert(write("blackStabilizer", "15").valid);
        assert(write("blackStabilizer", "15").storedValue.number() == 15);
    }

    // 4. Choices and ranges follow what the TV describes; text numbers stay text.
    {
        const Json r = response({"sound"},
            R"({"sound":{"soundMode":"standard","audioBalance":"0"}})",
            R"({"sound":[
                {"key":"soundMode","values":{"arrayExt":[{"value":"standard"},{"value":"movie"},{"value":"news","visible":false}]}},
                {"key":"audioBalance","values":{"min":-50,"max":50}}]})");
        const Json choices = row(r, "soundMode")["choices"];
        assert(choices.size() == 2);
        assert(choices.items()[0]["value"].string() == "standard");
        assert(choices.items()[1]["value"].string() == "movie");
        assert(row(r, "audioBalance")["value"].isNumber());
        assert(row(r, "audioBalance")["value"].number() == 0);
        assert(row(r, "audioBalance")["min"].number() == -50);

        const LgSettingWrite balance = lgSettingWrite(Json::parse(R"({"id":"audioBalance","value":-5})"));
        assert(balance.valid && balance.category == "sound");
        assert(balance.storedValue.isNumber() && balance.storedValue.number() == -5);
        assert(!lgSettingWrite(Json::parse(R"({"id":"audioBalance","value":51})")).valid);
    }

    // A value set outside the list is kept, by its own name.
    {
        const Json r = response({"sound"}, R"({"sound":{"soundOutput":"wisa_speaker"}})");
        const Json out = row(r, "soundOutput");
        const std::vector<Json> choices = out["choices"].items();
        assert(choices.back()["value"].string() == "wisa_speaker");
        assert(choices.back()["label"].string() == "wisa_speaker");
        assert(out["value"].string() == "wisa_speaker");
    }

    // 5. Only rows in the table can be written.
    {
        assert(!lgSettingWrite(Json::parse(R"({"id":"systemPin","on":true})")).handled);
        assert(!lgSettingWrite(Json::parse(R"({"on":true})")).handled);
        assert(!lgSettingWrite(Json::parse("[]")).handled);
    }

    // The sound outputs read as the names module names them everywhere else.
    {
        const Json r = response({"sound"}, R"({"sound":{"soundOutput":"tv_speaker"}})");
        for (const Json &choice : row(r, "soundOutput")["choices"].items())
            assert(choice["label"].string() ==
                   cleantv::names::soundOutput(choice["value"].string())["display"].string());
    }

    // A B3 on its speaker: the stored soundOutput is the last HDMI ARC pick, the dimension is the output in use.
    {
        const Json r = lgSettingsRows(
            {"sound"},
            Json::parse(R"({"sound":{"soundOutput":"external_arc","soundMode":"movie"}})"), Json::parse("{}"),
            Json::parse(R"({"sound":{"audioInput":"hdmi1","soundMode":"movie","soundOutput":"tv_speaker"}})"));
        assert(row(r, "soundOutput")["value"].string() == "tv_speaker");
        assert(row(r, "soundMode")["value"].string() == "movie");
        // A key the dimension does not name keeps the stored value.
        const Json other = lgSettingsRows(
            {"sound"}, Json::parse(R"({"sound":{"soundOutput":"external_arc"}})"), Json::parse("{}"),
            Json::parse(R"({"sound":{"audioInput":"hdmi1"}})"));
        assert(row(other, "soundOutput")["value"].string() == "external_arc");
    }

    // A number comes from the TV client as a decimal (11.0) and is kept as the whole number it is, so
    // the TV settings and every screen that reads them show 11, not 11.0.
    {
        for (const char *id : {"blackStabilizer", "audioBalance"}) {
            const LgSettingWrite write = lgSettingWrite(Json::parse(
                std::string("{\"id\":\"") + id + "\",\"value\":" + (std::string(id) == "audioBalance" ? "-5.0" : "11.0") + "}"));
            assert(write.valid);
            assert(write.storedValue.dump() == (std::string(id) == "audioBalance" ? "-5" : "11"));
        }
    }

    // What the TV may upload to LG: stored as true or false, read from the `option` category, and
    // an off is one LG's own start-up writes back on (upstream Glasshouse's test-lgsettings.js).
    {
        assert((lgSettingsCategories({"uploads"}) == std::vector<std::string>{"option"}));
        assert((lgSettingsKeys("option", {"uploads"}) ==
                std::vector<std::string>{"dbgLogUpload", "faultLogUpload"}));
        assert((lgSettingsCategories({"promotions", "uploads"}) ==
                std::vector<std::string>{"general", "other", "option"}));
        const Json r = response({"promotions", "uploads"},
            R"({"option":{"dbgLogUpload":true,"faultLogUpload":false,"livePromotion":"off"}})");
        assert((ids(r) == std::vector<std::string>{"livePromotion", "dbgLogUpload", "faultLogUpload"}));
        assert(row(r, "dbgLogUpload")["section"].string() == "uploads");
        assert(row(r, "dbgLogUpload")["type"].string() == "switch");
        assert(row(r, "dbgLogUpload")["on"].boolean() && !row(r, "faultLogUpload")["on"].boolean());
        assert(!row(r, "livePromotion")["on"].boolean());
        // A TV without the key has no row; the promotions section alone never asks for them.
        assert((ids(response({"uploads"}, R"({"option":{"dbgLogUpload":true}})")) ==
                std::vector<std::string>{"dbgLogUpload"}));
        assert(ids(response({"promotions"}, R"({"option":{"dbgLogUpload":true}})")).empty());
        // A string is not a boolean: the row reads as off rather than as on.
        assert(!row(response({"uploads"}, R"({"option":{"dbgLogUpload":"on"}})"), "dbgLogUpload")["on"].boolean());

        const LgSettingWrite off = lgSettingWrite(Json::parse(R"({"id":"dbgLogUpload","on":false})"));
        assert(off.handled && off.valid && off.category == "option" && off.key == "dbgLogUpload");
        assert(off.storedValue.isBoolean() && !off.storedValue.boolean());
        assert(off.holdsOff && !off.switchedOn);
        const LgSettingWrite on = lgSettingWrite(Json::parse(R"({"id":"faultLogUpload","on":true})"));
        assert(on.valid && on.storedValue.isBoolean() && on.storedValue.boolean());
        assert(on.holdsOff && on.switchedOn);
        // A promotions switch is still "on" or "off" text, and holds nothing.
        const LgSettingWrite promotion = lgSettingWrite(Json::parse(R"({"id":"homePromotion","on":false})"));
        assert(promotion.storedValue.string() == "off" && !promotion.holdsOff && !promotion.switchedOn);

        LgHeldSetting held;
        assert(lgHeldSetting("dbgLogUpload", held));
        assert(held.id == "dbgLogUpload" && held.category == "option" && held.key == "dbgLogUpload" &&
               held.off.isBoolean() && !held.off.boolean());
        assert(lgHeldSetting("faultLogUpload", held));
        assert(!lgHeldSetting("homePromotion", held) && !lgHeldSetting("systemPin", held));
    }

    return 0;
}
