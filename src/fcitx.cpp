#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

#include <fcitx-config/option.h>
#include <fcitx-utils/i18n.h>
#include <fcitx/action.h>
#include <fcitx/inputmethodentry.h>
#include <fcitx/inputmethodmanager.h>
#include <fcitx/menu.h>
#include <fcitx/statusarea.h>
#include <fcitx/userinterfacemanager.h>

#include "fcitx.h"
#include "../fcitx5-beast/src/beast.h"
#include "../keycode/keycode.h"
#include "config/config-public.h"
#include "isocodes.h"
#include "json.h"
#include "nativestreambuf.h"

using fcitx5macos::ActionInfo;
using fcitx5macos::AddonCategoryInfo;
using fcitx5macos::AddonInfo;
using fcitx5macos::InputMethodGroup;
using fcitx5macos::InputMethodGroupInfo;
using fcitx5macos::InputMethodInfo;
using fcitx5macos::Json;
using fcitx5macos::MenuKey;
using fcitx5macos::parseJson;

namespace fs = std::filesystem;

#define APP_CONTENTS_PATH "/Library/Input Methods/Fcitx5.app/Contents"

#define ISO_639_3_DOMAIN "iso_639-3"

FCITX_DEFINE_STATIC_ADDON_REGISTRY(getStaticAddon)

fcitx::WebPanel *webpanel_;

static std::string join_paths(const std::vector<fs::path> &paths,
                              char sep = ':');

static std::thread fcitx_thread;
static std::atomic<bool> fcitx_thread_started;
static std::string current_locale;
static fcitx::IsoCodes isoCodes;

Fcitx &Fcitx::shared() {
    static Fcitx fcitx;
    return fcitx;
}

Fcitx::Fcitx() {
    setupLog();
    setupEnv();
}

Fcitx::~Fcitx() {
    exit();
    teardown();
}

// Collect all ~/Library/fcitx5/share/locale/*/LC_MESSAGES/*.mo
std::set<std::string> getPluginDomains(const fs::path &localedir) {
    std::set<std::string> ret;
    try {
        for (const auto &entry : fs::directory_iterator(localedir)) {
            if (!entry.is_directory()) {
                continue;
            }
            fs::path lcMessagesPath = entry.path() / "LC_MESSAGES";
            try {
                for (const auto &file :
                     fs::directory_iterator(lcMessagesPath)) {
                    if (file.path().extension() == ".mo") {
                        ret.insert(file.path().stem());
                    }
                }
            } catch (const std::exception &e) {
                // LC_MESSAGES not exist.
            }
        }
    } catch (const std::exception &e) {
        // localedir not exist.
    }
    return ret;
}

// Must be executed before creating fcitx instance, i.e. loading addons, because
// addons register compile-time domain path, and only 1st call of registerDomain
// counts. The .mo files must exist.
void setupI18N() {
    isoCodes.read(ISOCODES_ISO639_JSON);
    fs::path home{getenv("HOME")};
    fs::path localedir = home / "Library" / "fcitx5" / "share" / "locale";
    for (const auto &domain : getPluginDomains(localedir)) {
        fcitx::registerDomain(domain.c_str(), localedir);
    }
}

void Fcitx::setup() {
    setupI18N();
    setupInstance();
    frontend_ =
        dynamic_cast<fcitx::MacosFrontend *>(addonMgr().addon("macosfrontend"));
    webpanel_ = dynamic_cast<fcitx::WebPanel *>(addonMgr().addon("webpanel"));
    auto beast_ = dynamic_cast<fcitx::Beast *>(addonMgr().addon("beast"));
    beast_->setConfigGetter(getConfig);
    beast_->setConfigSetter(setConfig);
    beast_->setRemoteHandler(remoteHandler);
}

void Fcitx::teardown() {
    frontend_ = nullptr;
    webpanel_ = nullptr;
    instance_.reset();
}

void Fcitx::setupLog() {
    static native_streambuf log_streambuf;
    static std::ostream stream(&log_streambuf);
    fcitx::Log::setLogStream(stream);
#ifdef NDEBUG
    std::string logRule = "*=4";
#else
    std::string logRule = "*=5";
#endif
#ifndef KEY_LOGGING
    logRule += ",key_trace=0";
#endif
    fcitx::Log::setLogRule(logRule + ",notimedate");
}

void Fcitx::setupEnv() {
    fs::path home{getenv("HOME")};
    fs::path app_contents_path{APP_CONTENTS_PATH};
    fs::path user_prefix = home / "Library" / "fcitx5"; // ~/Library/fcitx5
    std::string fcitx_addon_dirs =
        join_paths({// /Library/Input Methods/Fcitx5.app/Contents/lib/fcitx5
                    app_contents_path / "lib" / "fcitx5",
                    // ~/Library/fcitx5/lib/fcitx5
                    // Install into user_prefix to keep user-installed
                    // plugins when Fcitx.app is reinstalled
                    user_prefix / "lib" / "fcitx5"});
    std::string xdg_data_dirs = join_paths({
        app_contents_path /
            "share", // /Library/Input Methods/Fcitx5.app/Contents/share
        user_prefix / "share" // ~/Library/fcitx5/share
    });
    std::string libime_model_dirs = join_paths({
        user_prefix / "lib" / "libime" // ~/Library/fcitx5/lib/libime
    });
    std::string chewing_path = user_prefix / "share" / "libchewing";
    std::string libkkc_data_path = (user_prefix / "lib" / "libkkc").string() +
                                   ":" +
                                   (user_prefix / "share" / "libkkc").string();
    std::string libskk_data_path = user_prefix / "share" / "libskk";
    std::string m17n_dir = user_prefix / "share" / "m17n";

    setenv("M17NDIR", m17n_dir.c_str(), 1);
    setenv("LIBKKC_DATA_PATH", libkkc_data_path.c_str(), 1);
    setenv("LIBSKK_DATA_PATH", libskk_data_path.c_str(), 1);
    setenv("FCITX_ADDON_DIRS", fcitx_addon_dirs.c_str(), 1);
    setenv("XDG_DATA_DIRS", xdg_data_dirs.c_str(), 1);
    setenv("LIBIME_MODEL_DIRS", libime_model_dirs.c_str(), 1);
    setenv("XKB_CONFIG_ROOT", APP_CONTENTS_PATH "/share/xkeyboard-config-2", 1);
    setenv("CHEWING_PATH", chewing_path.c_str(), 1);

    // Set LANGUAGE for libintl-lite.
    std::string val = current_locale;
    size_t dot_pos = val.find('.');
    if (dot_pos != std::string::npos) {
        val = val.substr(0, dot_pos);
    }
    // For config items.
    setenv("LANGUAGE", val.c_str(), 1);
    // For addon names.
    setenv("FCITX_LOCALE", val.c_str(), 1);
    FCITX_DEBUG() << "Fcitx LANGUAGE " << val.c_str();

    fcitx::registerDomain(FCITX_GETTEXT_DOMAIN, FCITX_INSTALL_LOCALEDIR);
    fcitx::registerDomain(ISO_639_3_DOMAIN, FCITX_INSTALL_LOCALEDIR);
}

void Fcitx::setupInstance() {
    instance_ = std::make_unique<fcitx::Instance>(0, nullptr);
    dispatcher_ = std::make_unique<fcitx::EventDispatcher>();
    auto &addonMgr = instance_->addonManager();
    addonMgr.registerDefaultLoader(&getStaticAddon());
    instance_->initialize();
    dispatcher_->attach(&instance_->eventLoop());
}

void Fcitx::exec() { instance_->eventLoop().exec(); }

void Fcitx::exit() {
    // the fcitx instance may have been destroyed by stop_fcitx_thread.
    if (dispatcher_)
        dispatcher_->detach();
    if (instance_)
        instance_->eventLoop().exit();
}

void Fcitx::schedule(std::function<void()> func) {
    dispatcher_->schedule(func);
}

fcitx::Instance *Fcitx::instance() { return instance_.get(); }

fcitx::AddonManager &Fcitx::addonMgr() { return instance_->addonManager(); }

fcitx::AddonInstance *Fcitx::addon(const std::string &name) {
    return addonMgr().addon(name);
}

fcitx::MacosFrontend *Fcitx::frontend() { return frontend_; }

/// A helper function to convert a vector of std::filesystem::path
/// into a colon-separated string.
static std::string join_paths(const std::vector<fs::path> &paths, char sep) {
    std::string result;
    for (const auto &path : paths) {
        if (!result.empty()) {
            result += sep;
        }
        result += path;
    }
    return result;
}

bool in_fcitx_thread() noexcept {
    FCITX_ASSERT(fcitx_thread_started.load());
    return std::this_thread::get_id() == fcitx_thread.get_id();
}

void start_fcitx_thread(const char *locale) noexcept {
    bool expected = false;
    if (!fcitx_thread_started.compare_exchange_strong(expected, true)) {
        FCITX_FATAL()
            << "Trying to start multiple fcitx threads, which is forbidden";
        std::terminate();
    }
    if (locale) {
        std::string locale_str = locale;
        std::swap(current_locale, locale_str);
    }
    auto &fcitx = Fcitx::shared();
    fcitx.setup();
    // Start the event loop in another thread.
    fcitx_thread = std::thread([&fcitx] { fcitx.exec(); });
}

void stop_fcitx_thread() noexcept {
    auto &fcitx = Fcitx::shared();
    with_fcitx([=](Fcitx &fcitx) { fcitx.exit(); });
    if (fcitx_thread.joinable()) {
        fcitx_thread.join();
    }
    fcitx.teardown();
    fcitx_thread_started = false;
}

void reload() {
    auto instance = Fcitx::shared().instance();
    instance->reloadConfig();
    instance->refresh();
    auto &addonManager = instance->addonManager();
    for (const auto category :
         {fcitx::AddonCategory::InputMethod, fcitx::AddonCategory::Frontend,
          fcitx::AddonCategory::Loader, fcitx::AddonCategory::Module,
          fcitx::AddonCategory::UI}) {
        const auto names = addonManager.addonNames(category);
        for (const auto &name : names) {
            instance->reloadAddonConfig(name);
        }
    }
    instance->inputMethodManager().load();
}

namespace {

InputMethodInfo describeInputMethod(const fcitx::InputMethodEntry &entry,
                                    std::string layout = {}) {
    std::string displayName = entry.nativeName();
    if (displayName.empty()) {
        displayName = entry.name();
    }
    if (displayName.empty()) {
        displayName = entry.uniqueName();
    }
    return {
        .name = entry.uniqueName(),
        .displayName = std::move(displayName),
        .languageCode = entry.languageCode(),
        .isKeyboard = entry.isKeyboard(),
        .layout = std::move(layout),
    };
}

std::string_view addonCategoryName(fcitx::AddonCategory category) {
    switch (category) {
    case fcitx::AddonCategory::InputMethod:
        return "Input Method";
    case fcitx::AddonCategory::Frontend:
        return "Frontend";
    case fcitx::AddonCategory::Loader:
        return "Loader";
    case fcitx::AddonCategory::Module:
        return "Module";
    case fcitx::AddonCategory::UI:
        return "UI";
    }
    return "";
}

} // namespace

std::string imGetGroupNames() noexcept {
    return with_fcitx([](Fcitx &fcitx) {
        return Json(fcitx.instance()->inputMethodManager().groups()).dump();
    });
}

std::string imGetCurrentGroupName() noexcept {
    return with_fcitx([=](Fcitx &fcitx) {
        return fcitx.instance()->inputMethodManager().currentGroup().name();
    });
}

void imSetCurrentGroup(const char *groupName) noexcept {
    return with_fcitx([=](Fcitx &fcitx) {
        fcitx.instance()->inputMethodManager().setCurrentGroup(groupName);
    });
}

std::string imGetCurrentGroup() noexcept {
    return with_fcitx([](Fcitx &fcitx) {
        auto &imMgr = fcitx.instance()->inputMethodManager();
        std::vector<InputMethodInfo> inputMethods;
        for (const auto &im : imMgr.currentGroup().inputMethodList()) {
            if (auto entry = imMgr.entry(im.name())) {
                inputMethods.push_back(describeInputMethod(*entry));
            }
        }
        return Json(inputMethods).dump();
    });
}

int imGroupCount() noexcept {
    return with_fcitx([](Fcitx &fcitx) {
        return fcitx.instance()->inputMethodManager().groupCount();
    });
}

void imAddToCurrentGroup(const char *imName) noexcept {
    return with_fcitx([=](Fcitx &fcitx) {
        auto &imMgr = fcitx.instance()->inputMethodManager();
        auto group = imMgr.currentGroup();
        auto &list = group.inputMethodList();
        if (std::any_of(list.begin(), list.end(), [imName](const auto &item) {
                return item.name() == imName;
            })) {
            return;
        }
        list.emplace_back(imName);
        imMgr.setGroup(group);
        imMgr.save();
    });
}

std::string imGetGroups() noexcept {
    return with_fcitx([](Fcitx &fcitx) {
        auto &imMgr = fcitx.instance()->inputMethodManager();
        std::vector<InputMethodGroupInfo> groups;
        for (const auto &groupName : imMgr.groups()) {
            auto group = imMgr.group(groupName);
            if (!group) {
                continue;
            }
            InputMethodGroupInfo info{.name = groupName,
                                      .layout = group->defaultLayout()};
            for (const auto &im : group->inputMethodList()) {
                if (auto entry = imMgr.entry(im.name())) {
                    info.inputMethods.push_back(
                        describeInputMethod(*entry, im.layout()));
                }
            }
            groups.push_back(std::move(info));
        }
        return Json(groups).dump();
    });
}

void imSetGroups(const char *json) noexcept {
    auto document = parseJson(json ? json : "");
    if (!document || !document->is_array()) {
        FCITX_WARN() << "Ignoring invalid input method groups";
        return;
    }
    std::vector<InputMethodGroup> groups;
    try {
        groups = document->get<std::vector<InputMethodGroup>>();
    } catch (const Json::exception &e) {
        FCITX_WARN() << "Ignoring invalid input method groups: " << e.what();
        return;
    }

    with_fcitx([groups = std::move(groups)](Fcitx &fcitx) {
        auto &imMgr = fcitx.instance()->inputMethodManager();
        std::unordered_set<std::string> liveGroups;
        for (const auto &groupConfig : groups) {
            liveGroups.insert(groupConfig.name);
            if (!imMgr.group(groupConfig.name)) {
                imMgr.addEmptyGroup(groupConfig.name);
            }
            auto group = *imMgr.group(groupConfig.name);
            if (groupConfig.layout) {
                group.setDefaultLayout(*groupConfig.layout);
            }
            auto &inputMethods = group.inputMethodList();
            inputMethods.clear();
            for (const auto &itemConfig : groupConfig.inputMethods) {
                auto &item = inputMethods.emplace_back(itemConfig.name);
                if (itemConfig.layout) {
                    item.setLayout(*itemConfig.layout);
                }
            }
            imMgr.setGroup(std::move(group));
        }
        for (const auto &groupName : imMgr.groups()) {
            if (!liveGroups.contains(groupName)) {
                imMgr.removeGroup(groupName);
            }
        }
        imMgr.save();
    });
}

static fcitx::KeyList imSelectorSwitchKeys(Fcitx &fcitx) {
    auto *addon = fcitx.addonMgr().addon("imselector");
    const auto *config = addon ? addon->getConfig() : nullptr;
    if (!config) {
        return {};
    }
    fcitx::RawConfig raw;
    config->save(raw);
    const auto switchKey = raw.get("SwitchKey");
    fcitx::KeyList keys;
    if (switchKey) {
        fcitx::unmarshallOption(keys, *switchKey, true);
    }
    return keys;
}

void imSetCurrentIM(const char *imName, bool hotkey) noexcept {
    return with_fcitx([=](Fcitx &fcitx) {
        if (hotkey) {
            if (auto *ic = fcitx.instance()->mostRecentInputContext()) {
                const auto &list = fcitx.instance()
                                       ->inputMethodManager()
                                       .currentGroup()
                                       .inputMethodList();
                const auto keys = imSelectorSwitchKeys(fcitx);
                for (size_t i = 0; i < keys.size() && i < list.size(); ++i) {
                    if (list[i].name() == imName) {
                        // Recover the key press intercepted by the menu, as
                        // activateActionById does for status area shortcuts.
                        auto keyEvent = fcitx::KeyEvent(ic, keys[i], false);
                        ic->keyEvent(keyEvent);
                        return;
                    }
                }
            }
        }
        fcitx.instance()->setCurrentInputMethod(imName);
    });
}

void setInputMethodLayout(const char *group, const char *im,
                          const char *layout) noexcept {
    return with_fcitx([=](Fcitx &fcitx) {
        auto &imMgr = fcitx.instance()->inputMethodManager();
        if (auto g = imMgr.group(group)) {
            auto updated = *g;
            for (auto &imEntry : updated.inputMethodList()) {
                if (imEntry.name() == im) {
                    imEntry.setLayout(layout);
                    break;
                }
            }
            imMgr.setGroup(updated);
            imMgr.save();
        }
    });
}

void toggleInputMethod() noexcept {
    return with_fcitx([=](Fcitx &fcitx) { return fcitx.instance()->toggle(); });
}

std::string imGetCurrentIMName() noexcept {
    return with_fcitx(
        [=](Fcitx &fcitx) { return fcitx.instance()->currentInputMethod(); });
}

std::string imGetAvailableIMs() noexcept {
    return with_fcitx([](Fcitx &fcitx) {
        std::vector<InputMethodInfo> inputMethods;
        fcitx.instance()->inputMethodManager().foreachEntries(
            [&inputMethods](const fcitx::InputMethodEntry &entry) {
                inputMethods.push_back(describeInputMethod(entry));
                return true;
            });
        return Json(inputMethods).dump();
    });
}

std::string getAddons() noexcept {
    return with_fcitx([](Fcitx &fcitx) {
        auto *instance = fcitx.instance();
        std::vector<AddonCategoryInfo> categories;
        for (auto category :
             {fcitx::AddonCategory::Frontend, fcitx::AddonCategory::Loader,
              fcitx::AddonCategory::Module}) {
            AddonCategoryInfo info{
                .id = static_cast<int>(category),
                .name = std::string(addonCategoryName(category))};
            for (const auto &name :
                 instance->addonManager().addonNames(category)) {
                const auto *addon = instance->addonManager().addonInfo(name);
                if (!addon || !addon->isConfigurable()) {
                    continue;
                }
                info.addons.push_back(
                    AddonInfo{.id = addon->uniqueName(),
                              .name = addon->name().match(),
                              .comment = addon->comment().match()});
            }
            if (!info.addons.empty()) {
                categories.push_back(std::move(info));
            }
        }
        return Json(categories).dump();
    });
}

std::string isoName(const char *code) noexcept {
    auto entry = isoCodes.entry(code);
    if (!entry) {
        return "";
    }
    return D_(ISO_639_3_DOMAIN, entry->name);
}

bool isRegexValid(const char *regex) noexcept {
    return fcitx::RegexConstrain().check(regex);
}

namespace {

/// Serialize a key as a menu shortcut, or nothing if it cannot be represented.
std::optional<MenuKey> keyToJson(const fcitx::Key &key) {
    auto [sym, functionKey] = fcitx_keysym_to_osx_menu_key(key.sym());
    if (sym.empty() && functionKey == 0) {
        return std::nullopt;
    }
    return MenuKey{.sym = std::move(sym),
                   .functionKey = functionKey,
                   .states = fcitx_keystates_to_osx_modifiers(key.states())};
}

ActionInfo describeAction(fcitx::Action &action, fcitx::InputContext *ic) {
    ActionInfo info{
        .id = action.id(),
        .name = action.name(),
        .description = action.shortText(ic),
        .separator = action.isSeparator(),
    };
    if (action.isCheckable()) {
        info.checked = action.isChecked(ic);
    }
    if (auto *menu = action.menu()) {
        for (auto *subaction : menu->actions()) {
            info.children.push_back(describeAction(*subaction, ic));
        }
    }
    for (const auto &key : action.hotkey()) {
        if (auto hotkey = keyToJson(key)) {
            info.hotkeys.push_back(std::move(*hotkey));
        }
    }
    return info;
}

} // namespace

std::string imGetToggleKey() noexcept {
    return with_fcitx([](Fcitx &fcitx) {
        const auto &keys = fcitx.instance()->globalConfig().triggerKeys();
        if (keys.empty()) {
            return Json(nullptr).dump();
        }
        const auto &key = keys.front();
        Json keySpec = nullptr;
        if (auto menuKey = keyToJson(key)) {
            keySpec = Json(*menuKey);
        }
        return Json{{"key", std::move(keySpec)},
                    {"modifierOnly",
                     key.isModifier() ? Json(key.toString()) : Json(nullptr)}}
            .dump();
    });
}

std::string imGetSwitchKeys() noexcept {
    return with_fcitx([](Fcitx &fcitx) {
        Json keysByName = Json::object();
        const auto keys = imSelectorSwitchKeys(fcitx);
        const auto &list = fcitx.instance()
                               ->inputMethodManager()
                               .currentGroup()
                               .inputMethodList();
        for (size_t i = 0; i < keys.size() && i < list.size(); ++i) {
            if (auto key = keyToJson(keys[i])) {
                keysByName[list[i].name()] = Json(*key);
            }
        }
        return keysByName.dump();
    });
}

/// Return a json array that describes the menu structure, if the most
/// recent IC has some actions.
///
/// type Item = { id: int, name: str, desc: str, separator?: bool,
///               checked?: bool, children: Array<Item>?, hotkey: Array<Key>? }
std::string getActions() noexcept {
    return with_fcitx([](Fcitx &fcitx) {
        std::vector<ActionInfo> actions;
        if (auto *ic = fcitx.instance()->mostRecentInputContext()) {
            auto &statusArea = ic->statusArea();
            for (auto *action : statusArea.allActions()) {
                if (!action->id()) {
                    // Not registered with UI manager.
                    continue;
                }
                actions.push_back(describeAction(*action, ic));
            }
        }
        return Json(actions).dump();
    });
}

void activateActionById(int id, bool hotkey) noexcept {
    with_fcitx([=](Fcitx &fcitx) {
        auto *action =
            fcitx.instance()->userInterfaceManager().lookupActionById(id);
        if (!action) {
            FCITX_ERROR() << "Cannot activate unknown action ID " << id;
            return;
        }
        if (auto *ic = fcitx.instance()->mostRecentInputContext()) {
            // Binding a shortcut to a menu item will let system intercept the
            // key event, and send leftover key release to fcitx. e.g. On
            // Pinyin, Ctrl+Shift+F switches simplified/traditional Chinese, but
            // the release of Ctrl+Shift is sent to fcitx, which switches to
            // English. As a workaround, we detect the source of activation, and
            // if it's triggered by hotkey we recover a key event. It also
            // ensures the notification of Ctrl+Shift+F is shown.
            auto &keyList = action->hotkey();
            if (!keyList.empty() && hotkey) {
                auto keyEvent = fcitx::KeyEvent(ic, keyList.front(), false);
                ic->keyEvent(keyEvent);
            } else {
                action->activate(ic);
            }
        }
    });
}
