#pragma once

#include <fcitx-config/configuration.h>

#include "json.h"

/// Convert the current values of a configuration into a JSON object.
fcitx5macos::Json configValueToJson(const fcitx::Configuration &config);
