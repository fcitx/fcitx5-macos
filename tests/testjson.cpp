#include <iostream>
#include <vector>

#include "../src/json.h"

using namespace fcitx5macos;

int main() {
    int failures = 0;
    auto check = [&failures](bool condition, const char *message) {
        if (!condition) {
            std::cerr << "FAIL: " << message << std::endl;
            ++failures;
        }
    };

    // Malformed JSON is reported, not thrown.
    check(!parseJson("{"), "malformed JSON is rejected");
    check(parseJson("null").has_value(), "null is valid JSON");
    check(!parseJson("").has_value(), "empty input is rejected");

    // Input method contract used by Swift InputMethod/GroupItem.
    InputMethodInfo keyboard{
        .name = "keyboard-us",
        .displayName = "Keyboard - English (US)",
        .languageCode = "en",
        .isKeyboard = true,
        .layout = "us",
    };
    check(Json(keyboard) == Json{{"name", "keyboard-us"},
                                 {"displayName", "Keyboard - English (US)"},
                                 {"languageCode", "en"},
                                 {"isKeyboard", true},
                                 {"layout", "us"}},
          "input method keys");

    // Group contract: output always carries layout and input methods.
    InputMethodGroupInfo group{.name = "Default", .layout = "us"};
    group.inputMethods.push_back(keyboard);
    check(Json(group) == Json{{"name", "Default"},
                              {"layout", "us"},
                              {"inputMethods", group.inputMethods}},
          "group keys");

    // Group input keeps optional layouts distinct from empty layouts.
    auto document = parseJson(R"([{"name":"Default","inputMethods":[
        {"name":"keyboard-us"}]}])");
    check(document.has_value(), "group JSON parses");
    auto groups = document->get<std::vector<InputMethodGroup>>();
    check(groups.size() == 1, "group count");
    check(!groups[0].layout.has_value(), "missing group layout stays unset");
    check(groups[0].inputMethods.size() == 1, "group items");
    check(!groups[0].inputMethods[0].layout.has_value(),
          "missing item layout stays unset");

    auto missingMethods = parseJson(R"([{"name":"Default"}])");
    check(missingMethods.has_value(), "group without inputMethods parses");
    bool groupRejected = false;
    try {
        (void)missingMethods->get<std::vector<InputMethodGroup>>();
    } catch (const Json::exception &) {
        groupRejected = true;
    }
    check(groupRejected, "group without inputMethods is rejected");

    // Actions only emit optional fields when meaningful.
    ActionInfo action{.id = 7, .name = "trigger", .description = "Trigger"};
    auto actionJson = Json(action);
    check(actionJson ==
              Json{{"id", 7}, {"name", "trigger"}, {"desc", "Trigger"}},
          "minimal action keys");

    action.separator = true;
    action.checked = false;
    action.children.push_back(
        ActionInfo{.id = 8, .name = "child", .description = "Child"});
    action.hotkeys.push_back(
        MenuKey{.sym = "a", .functionKey = 0, .states = 1});
    actionJson = Json(action);
    check(actionJson["separator"] == true, "separator field");
    check(actionJson["checked"] == false, "false checked is preserved");
    check(actionJson["children"].size() == 1, "child action");
    check(actionJson["children"][0]["id"] == 8, "child id");
    check(actionJson["hotkey"].size() == 1, "hotkey");
    check(actionJson["hotkey"][0]["states"] == 1, "hotkey states");

    // Menu keys use the shape expected by Swift FcitxKey.
    MenuKey menuKey{.sym = "", .functionKey = 0xF704, .states = 0x100000};
    check(Json(menuKey) ==
              Json{{"sym", ""}, {"functionKey", 0xF704}, {"states", 0x100000}},
          "menu key keys");

    // Addons keep the category ID as an integer.
    AddonCategoryInfo category{.id = 1, .name = "Frontend"};
    category.addons.push_back(
        AddonInfo{.id = "keyboard", .name = "Keyboard", .comment = "Keyboard"});
    auto categoryJson = Json(category);
    check(categoryJson["id"] == 1, "addon category id");
    check(categoryJson["addons"][0]["id"] == "keyboard", "addon id");

    // Custom phrases round-trip.
    CustomPhrase phrase{
        .keyword = "kw", .phrase = "值", .order = 3, .enabled = false};
    auto phraseJson = Json(phrase);
    auto phraseArray = Json(std::vector<CustomPhrase>{phrase});
    check(phraseArray.is_array() && phraseArray[0] == phraseJson,
          "phrase array");
    auto roundTrip = phraseJson.get<CustomPhrase>();
    check(roundTrip.keyword == "kw", "phrase keyword");
    check(roundTrip.phrase == "值", "phrase value");
    check(roundTrip.order == 3, "phrase order");
    check(!roundTrip.enabled, "phrase enabled");

    // App-specific input methods ignore appPath but require both used fields.
    auto appDocument = parseJson(
        R"({"appId":"com.apple.Safari","appPath":"/Applications/Safari.app","imName":"keyboard-us"})");
    check(appDocument.has_value(), "app IM JSON parses");
    auto app = appDocument->get<AppIMConfig>();
    check(app.appId == "com.apple.Safari", "app IM app id");
    check(app.imName == "keyboard-us", "app IM name");

    auto missingApp = parseJson(R"({"appPath":"/"})");
    check(missingApp.has_value(), "app IM without appId parses");
    bool rejected = false;
    try {
        (void)missingApp->get<AppIMConfig>();
    } catch (const Json::exception &) {
        rejected = true;
    }
    check(rejected, "app IM without appId is rejected");

    if (failures == 0) {
        std::cout << "json tests passed" << std::endl;
    }
    return failures == 0 ? 0 : 1;
}
