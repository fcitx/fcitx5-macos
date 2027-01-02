#include "fcitx.h"

#include <string>
#include <string_view>
#include <utility>
#include <format>

#include "json.h"

using fcitx5macos::parseJson;

std::pair<bool, std::string> remoteHandler(const std::string_view command,
                                           const char *body) {
    return with_fcitx([&](Fcitx &fcitx) -> std::pair<bool, std::string> {
        if (command == "") {
            return {true, std::format("{}\n", fcitx.instance()->state())};
        }
        if (command == "c") {
            fcitx.instance()->deactivate();
            return {true, ""};
        }
        if (command == "o") {
            fcitx.instance()->activate();
            return {true, ""};
        }
        if (command == "t" || command == "T") {
            toggleInputMethod();
            return {true, ""};
        }
        if (command == "n") {
            return {true, imGetCurrentIMName() + "\n"};
        }
        if (command == "s") {
            auto document = parseJson(body ? body : "");
            if (!document) {
                return {false, "Invalid JSON\n"};
            }
            if (!document->is_array() || document->size() != 1 ||
                !(*document)[0].is_string()) {
                return {false, "Invalid array\n"};
            }
            imSetCurrentIM((*document)[0].get<std::string>().c_str());
            return {true, ""};
        }
        return {false, "Unknown command\n"};
    });
}
