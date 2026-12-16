#include "daemon/ha_entity_catalogue.hpp"
#include <cstdlib>
#include <iostream>
#include <set>
#include <string>

using cleantv::Json;
using namespace cleantv::daemon;

namespace {
void check(bool condition, const std::string &message) {
    if (condition)
        return;
    std::cerr << "FAIL: " << message << '\n';
    std::exit(1);
}
}

int main(int argc, char **argv) {
    const Json catalogue = haEntityCatalogue();
    if (argc == 2 && std::string(argv[1]) == "--dump") {
        std::cout << catalogue.dump() << '\n';
        return 0;
    }
    if (argc == 3 && std::string(argv[1]) == "--filter") {
        const Json capabilities = Json::parse(argv[2]);
        if (!capabilities.isObject())
            return 2;
        std::cout << filterHaEntityCatalogue(catalogue, capabilities).published.dump()
                  << '\n';
        return 0;
    }
    check(catalogue.isArray() && catalogue.size() == 68,
          "native entity catalogue does not match the current legacy catalogue");

    // The categories mqtt.entities can switch off.
    const std::set<std::string> knownCategories = {"controls", "oled", "video", "system",
                                                   "diagnostics"};

    std::set<std::string> seen;
    for (const Json &entity : catalogue.items()) {
        const Json id = entity["id"];
        const Json type = entity["type"];
        const Json name = entity["name"];
        const Json category = entity["cat"];
        check(id.isString() && type.isString() && name.isString() && category.isString(),
              "entity metadata is incomplete");
        check(knownCategories.count(category.string()) != 0,
              "entity references an unknown category: " + id.string());
        check(seen.insert(type.string() + "." + id.string()).second,
              "duplicate entity type and id: " + type.string() + "." + id.string());
    }

    check(catalogue[0]["id"].string() == "display_panel" &&
              catalogue[catalogue.size() - 1]["id"].string() == "smart_tips_in_settings",
          "entity catalogue ordering changed");
    std::cout << "native Home Assistant catalogue: " << catalogue.size() << " entities\n";
    return 0;
}
