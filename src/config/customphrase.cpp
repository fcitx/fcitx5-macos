#include <dlfcn.h>

#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include "customphrase-public.h"
#include "json.h"

using fcitx5macos::CustomPhrase;
using fcitx5macos::Json;
using fcitx5macos::parseJson;

using CustomPhraseCreate = void *(*)();
using CustomPhraseDestroy = void (*)(void *);
using CustomPhraseLoad = void (*)(void *, const char *);
using CustomPhraseSave = void (*)(void *, const char *);
using CustomPhraseAdd = void (*)(void *, const char *, const char *, int);
using CustomPhraseForeachCallback = void (*)(const char *, const char *, int,
                                             void *);
using CustomPhraseForeach = void (*)(void *, CustomPhraseForeachCallback,
                                     void *);

namespace {

template <typename Function>
Function resolve(const char *name) noexcept {
    return reinterpret_cast<Function>(dlsym(RTLD_DEFAULT, name));
}

void collectPhrase(const char *keyword, const char *phrase, int order,
                   void *userData) {
    auto *phrases = static_cast<std::vector<CustomPhrase> *>(userData);
    phrases->push_back(CustomPhrase{.keyword = keyword,
                                    .phrase = phrase,
                                    .order = std::abs(order),
                                    .enabled = order > 0});
}

} // namespace

std::string customphrase_get(const char *path) noexcept {
    try {
        auto create = resolve<CustomPhraseCreate>("customphrase_create");
        auto load = resolve<CustomPhraseLoad>("customphrase_load");
        auto forEach = resolve<CustomPhraseForeach>("customphrase_foreach");
        auto destroy = resolve<CustomPhraseDestroy>("customphrase_destroy");

        std::vector<CustomPhrase> phrases;
        if (create && load && forEach && destroy) {
            auto dictionary =
                std::unique_ptr<void, CustomPhraseDestroy>(create(), destroy);
            load(dictionary.get(), path);
            forEach(dictionary.get(), collectPhrase, &phrases);
        }
        return Json(phrases).dump();
    } catch (...) {
        return "[]";
    }
}

bool customphrase_set(const char *path, const char *json) noexcept {
    try {
        auto create = resolve<CustomPhraseCreate>("customphrase_create");
        auto add = resolve<CustomPhraseAdd>("customphrase_add");
        auto save = resolve<CustomPhraseSave>("customphrase_save");
        auto destroy = resolve<CustomPhraseDestroy>("customphrase_destroy");
        if (!create || !add || !save || !destroy) {
            return false;
        }

        auto document = parseJson(json ? json : "");
        if (!document || !document->is_array()) {
            return false;
        }
        auto phrases = document->get<std::vector<CustomPhrase>>();

        auto dictionary =
            std::unique_ptr<void, CustomPhraseDestroy>(create(), destroy);
        for (const auto &phrase : phrases) {
            auto order = phrase.enabled ? phrase.order : -phrase.order;
            add(dictionary.get(), phrase.keyword.c_str(), phrase.phrase.c_str(),
                order);
        }
        save(dictionary.get(), path);
        return true;
    } catch (...) {
        return false;
    }
}
