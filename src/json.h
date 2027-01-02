#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

/// JSON wire formats shared between the C++ core and the Swift UI.
///
/// Typed JSON payloads exchanged with the UI live here, together with their
/// to_json/from_json conversions, so the boundary format is defined in a single
/// place. Prefer these types over ad-hoc `json` object construction.
namespace fcitx5macos {

using Json = nlohmann::json;

/// Parse UTF-8 JSON without throwing.
///
/// Several entry points are `noexcept` and are called with data coming from
/// the UI or plugins, so malformed input must be reported instead of raising
/// an exception across the C boundary.
inline std::optional<Json> parseJson(std::string_view text) noexcept {
    Json json = Json::parse(text.begin(), text.end(), nullptr, false);
    if (json.is_discarded()) {
        return std::nullopt;
    }
    return json;
}

/// An input method as displayed by the UI.
struct InputMethodInfo {
    std::string name;
    std::string displayName;
    std::string languageCode;
    bool isKeyboard = false;
    std::string layout;
};

inline void to_json(Json &j, const InputMethodInfo &info) {
    j = Json{{"name", info.name},
             {"displayName", info.displayName},
             {"languageCode", info.languageCode},
             {"isKeyboard", info.isKeyboard},
             {"layout", info.layout}};
}

/// An input method group as serialized for the UI.
struct InputMethodGroupInfo {
    std::string name;
    std::string layout;
    std::vector<InputMethodInfo> inputMethods;
};

inline void to_json(Json &j, const InputMethodGroupInfo &group) {
    j = Json{{"name", group.name},
             {"layout", group.layout},
             {"inputMethods", group.inputMethods}};
}

/// A member of an input method group, as sent by the UI.
struct InputMethodGroupItem {
    std::string name;
    std::optional<std::string> layout;
};

inline void from_json(const Json &j, InputMethodGroupItem &item) {
    j.at("name").get_to(item.name);
    if (auto it = j.find("layout"); it != j.end() && it->is_string()) {
        item.layout = it->get<std::string>();
    }
}

/// An input method group, as sent by the UI.
struct InputMethodGroup {
    std::string name;
    std::optional<std::string> layout;
    std::vector<InputMethodGroupItem> inputMethods;
};

inline void from_json(const Json &j, InputMethodGroup &group) {
    j.at("name").get_to(group.name);
    if (auto it = j.find("layout"); it != j.end() && it->is_string()) {
        group.layout = it->get<std::string>();
    }
    j.at("inputMethods").get_to(group.inputMethods);
}

struct AddonInfo {
    std::string id;
    std::string name;
    std::string comment;
};

inline void to_json(Json &j, const AddonInfo &info) {
    j = Json{{"id", info.id}, {"name", info.name}, {"comment", info.comment}};
}

struct AddonCategoryInfo {
    int id = 0;
    std::string name;
    std::vector<AddonInfo> addons;
};

inline void to_json(Json &j, const AddonCategoryInfo &category) {
    j = Json{{"id", category.id},
             {"name", category.name},
             {"addons", category.addons}};
}

/// A keyboard shortcut for a menu item.
struct MenuKey {
    std::string sym;
    uint16_t functionKey = 0;
    uint32_t states = 0;
};

inline void to_json(Json &j, const MenuKey &key) {
    j = Json{{"sym", key.sym},
             {"functionKey", key.functionKey},
             {"states", key.states}};
}

/// An action in the input context menu.
struct ActionInfo {
    int id = 0;
    std::string name;
    std::string description;
    bool separator = false;
    std::optional<bool> checked;
    std::vector<ActionInfo> children;
    std::vector<MenuKey> hotkeys;
};

inline void to_json(Json &j, const ActionInfo &action) {
    j = Json{
        {"id", action.id}, {"name", action.name}, {"desc", action.description}};
    if (action.separator) {
        j["separator"] = true;
    }
    if (action.checked) {
        j["checked"] = *action.checked;
    }
    if (!action.children.empty()) {
        j["children"] = action.children;
    }
    if (!action.hotkeys.empty()) {
        j["hotkey"] = action.hotkeys;
    }
}

/// An entry of the custom phrase dictionary.
struct CustomPhrase {
    std::string keyword;
    std::string phrase;
    int order = 0;
    bool enabled = true;
};

inline void to_json(Json &j, const CustomPhrase &phrase) {
    j = Json{{"keyword", phrase.keyword},
             {"phrase", phrase.phrase},
             {"order", phrase.order},
             {"enabled", phrase.enabled}};
}

inline void from_json(const Json &j, CustomPhrase &phrase) {
    j.at("keyword").get_to(phrase.keyword);
    j.at("phrase").get_to(phrase.phrase);
    j.at("order").get_to(phrase.order);
    j.at("enabled").get_to(phrase.enabled);
}

/// An app-specific input method rule. `appPath` is carried along by the UI,
/// but the frontend only needs the app ID and input method name.
struct AppIMConfig {
    std::string appId;
    std::string imName;
};

inline void from_json(const Json &j, AppIMConfig &config) {
    j.at("appId").get_to(config.appId);
    j.at("imName").get_to(config.imName);
}

} // namespace fcitx5macos
