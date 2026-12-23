#include <algorithm>
#include <optional>
#include <string>
#include <utility>
#include <format>

#include <fcitx-config/configuration.h>
#include <fcitx-config/rawconfig.h>
#include <fcitx-utils/stringutils.h>
#include <fcitx/inputmethodengine.h>
#include <fcitx/inputmethodentry.h>
#include <fcitx/inputmethodmanager.h>

#include "fcitx.h"
#include "config-public.h"
#include "config.h"
#include "json.h"

using fcitx5macos::Json;
using fcitx5macos::parseJson;

namespace {

constexpr char globalConfigPath[] = "fcitx://config/global";
constexpr char addonConfigPrefix[] = "fcitx://config/addon/";
constexpr char imConfigPrefix[] = "fcitx://config/inputmethod/";

Json configError(std::string message) {
    return Json{{"ERROR", std::move(message)}};
}

/// Find or create the spec object for an option.
///
/// Group paths from fcitx use '$' as separator and end with the config type,
/// e.g. "Behavior$BehaviorConfig". Parent components usually already exist as
/// options of the parent config, so they are reused and only missing ones are
/// created.
Json &jsonLocate(Json &root, const std::string &groupPath,
                 const std::string &option) {
    auto paths = fcitx::stringutils::split(groupPath, "$");
    paths.pop_back(); // Remove the config type.
    paths.push_back(option);

    Json *current = &root;
    for (const auto &name : paths) {
        Json &children = (*current)["Children"];
        if (children.is_null()) {
            children = Json::array();
        }
        auto child = std::find_if(
            children.begin(), children.end(), [&name](const Json &candidate) {
                auto it = candidate.find("Option");
                return it != candidate.end() && *it == name;
            });
        if (child == children.end()) {
            current = &children.emplace_back(Json{{"Option", name}});
        } else {
            current = &*child;
        }
    }
    return *current;
}

Json configValueToJson(const fcitx::RawConfig &config) {
    if (!config.hasSubItems()) {
        return Json(config.value());
    }
    Json values = Json::object();
    for (const auto &subItem : config.subItems()) {
        if (auto subConfig = config.get(subItem)) {
            values[subItem] = configValueToJson(*subConfig);
        }
    }
    return values;
}

Json configSpecToJson(const fcitx::RawConfig &config) {
    // dumpDescription groups options as "Path1$...$ConfigType" => option name.
    Json spec = Json::object();
    for (const auto &group : config.subItems()) {
        auto groupConfig = config.get(group);
        for (const auto &option : groupConfig->subItems()) {
            auto optionConfig = groupConfig->get(option);
            Json &optionSpec = jsonLocate(spec, group, option);
            optionSpec["Option"] = option;
            optionConfig->visitSubItems(
                [&optionSpec](const fcitx::RawConfig &value,
                              const std::string &path) {
                    optionSpec[path] = configValueToJson(value);
                    return true;
                });
        }
    }
    return spec;
}

/// Merge the actual option values into the spec tree.
void mergeSpecAndValue(Json &spec, const Json &values) {
    if (spec.find("Type") != spec.end()) {
        spec["Value"] = values;
    }
    auto children = spec.find("Children");
    if (children == spec.end() || !children->is_array() ||
        !values.is_object()) {
        return;
    }
    for (auto &child : *children) {
        auto option = child.find("Option");
        if (option == child.end() || !option->is_string()) {
            continue;
        }
        auto value = values.find(option->get_ref<const std::string &>());
        if (value != values.end()) {
            mergeSpecAndValue(child, *value);
        }
    }
}

Json configToJson(const fcitx::Configuration &config) {
    fcitx::RawConfig description;
    config.dumpDescription(description);
    Json spec = configSpecToJson(description);

    fcitx::RawConfig values;
    config.save(values);
    mergeSpecAndValue(spec, configValueToJson(values));
    return spec;
}

bool jsonFillRawConfigValues(const Json &j, fcitx::RawConfig &config) {
    if (j.is_string()) {
        config = j.get<std::string>();
        return true;
    }
    if (!j.is_object()) {
        return false;
    }
    for (const auto &[key, subJson] : j.items()) {
        auto subConfig = config.get(key, true);
        if (!subConfig || !jsonFillRawConfigValues(subJson, *subConfig)) {
            return false;
        }
    }
    return true;
}

std::optional<fcitx::RawConfig> jsonToRawConfig(const Json &j) {
    fcitx::RawConfig config;
    if (!jsonFillRawConfigValues(j, config)) {
        return std::nullopt;
    }
    return config;
}

struct AddonUri {
    std::string name;
    std::string subPath;
};

AddonUri parseAddonUri(const std::string &uri) {
    auto addon = uri.substr(sizeof(addonConfigPrefix) - 1);
    auto pos = addon.find('/');
    if (pos == std::string::npos) {
        return {std::move(addon), {}};
    }
    return {addon.substr(0, pos), addon.substr(pos + 1)};
}

std::string getConfig(const std::string &uri) {
    FCITX_DEBUG() << "getConfig " << uri;
    return with_fcitx([&](Fcitx &fcitx) -> Json {
               if (uri == globalConfigPath) {
                   return configToJson(
                       fcitx.instance()->globalConfig().config());
               }
               if (uri.starts_with(addonConfigPrefix)) {
                   auto [addonName, subPath] = parseAddonUri(uri);
                   auto *addonInfo = fcitx.addonMgr().addonInfo(addonName);
                   if (!addonInfo) {
                       return configError(std::format(
                           R"(Addon "{}" does not exist)", addonName));
                   }
                   if (!addonInfo->isConfigurable()) {
                       return configError(std::format(
                           R"(Addon "{}" is not configurable)", addonName));
                   }
                   auto *addon = fcitx.addonMgr().addon(addonName, true);
                   const auto *config =
                       addon ? (subPath.empty() ? addon->getConfig()
                                                : addon->getSubConfig(subPath))
                             : nullptr;
                   if (!config) {
                       return configError(
                           std::format(R"(Failed to get config for addon "{}")",
                                       addonName));
                   }
                   return configToJson(*config);
               }
               if (uri.starts_with(imConfigPrefix)) {
                   auto imName = uri.substr(sizeof(imConfigPrefix) - 1);
                   auto *entry =
                       fcitx.instance()->inputMethodManager().entry(imName);
                   if (!entry) {
                       return configError(std::format(
                           R"(Input method "{}" doesn't exist)", imName));
                   }
                   if (!entry->isConfigurable()) {
                       return configError(std::format(
                           R"(Input method "{}" is not configurable)", imName));
                   }
                   auto *engine = fcitx.instance()->inputMethodEngine(imName);
                   if (!engine) {
                       return configError(std::format(
                           R"(Failed to get engine for input method "{}")",
                           imName));
                   }
                   const auto *config = engine->getConfigForInputMethod(*entry);
                   if (!config) {
                       return configError(std::format(
                           R"(Failed to get config for input method "{}")",
                           imName));
                   }
                   return configToJson(*config);
               }
               return configError(std::format(R"(Bad config URI "{}")", uri));
           })
        .dump();
}

} // namespace

Json configValueToJson(const fcitx::Configuration &config) {
    fcitx::RawConfig values;
    config.save(values);
    return configValueToJson(values);
}

std::string getConfig(const char *uri) { return getConfig(std::string(uri)); }

bool setConfig(const char *uri_, const char *json_) {
    FCITX_DEBUG() << "setConfig " << uri_ << " to " << json_;
    auto document = parseJson(json_ ? json_ : "");
    if (!document) {
        FCITX_ERROR() << "Invalid config JSON for " << uri_;
        return false;
    }
    auto config = jsonToRawConfig(*document);
    if (!config) {
        FCITX_ERROR() << "Unsupported config JSON for " << uri_;
        return false;
    }
    auto uri = std::string(uri_);
    if (uri == globalConfigPath) {
        return with_fcitx([&](Fcitx &fcitx) {
            auto &gc = fcitx.instance()->globalConfig();
            gc.load(*config, true);
            if (!gc.safeSave()) {
                return false;
            }
            fcitx.instance()->reloadConfig();
            return true;
        });
    }
    if (uri.starts_with(addonConfigPrefix)) {
        return with_fcitx([&](Fcitx &fcitx) {
            auto [addonName, subPath] = parseAddonUri(uri);
            auto *addon =
                fcitx.instance()->addonManager().addon(addonName, true);
            if (!addon) {
                FCITX_ERROR() << "Failed to get addon";
                return false;
            }
            FCITX_DEBUG() << "Saving addon config to: " << uri;
            if (subPath.empty()) {
                addon->setConfig(*config);
            } else {
                addon->setSubConfig(subPath, *config);
            }
            return true;
        });
    }
    if (uri.starts_with(imConfigPrefix)) {
        return with_fcitx([&](Fcitx &fcitx) {
            auto im = uri.substr(sizeof(imConfigPrefix) - 1);
            const auto *entry =
                fcitx.instance()->inputMethodManager().entry(im);
            auto *engine = fcitx.instance()->inputMethodEngine(im);
            if (!entry || !engine) {
                FCITX_ERROR() << "Failed to get input method";
                return false;
            }
            FCITX_DEBUG() << "Saving input method config to: " << uri;
            engine->setConfigForInputMethod(*entry, *config);
            return true;
        });
    }
    return false;
}
