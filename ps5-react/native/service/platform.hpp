// Copyright (C) 2026 Overdrive contributors
// Copyright (C) 2026 half144 and PS5 React contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional attribution term: see LICENSE-ATTRIBUTION.
// Adapted from the Overdrive independent service (native/service).
#pragma once
#include <string>
namespace service {
// Real paths: the service's own folder, and the packaged files it has written out for this build.
extern std::string data, resources;
// One line in <data>/service.log, without links or credentials. Any thread.
void log(const char* line);
// About a hundred times a second on the service thread: restarts the idle timer while Power.keepAwake is on.
void tick();
// Writes out the packaged file `name`, or every file under the folder `name` with `list_directory`, unless
// it is there already. True when nothing by that name is packaged; opening it then fails as usual.
bool prepare_resource(const std::string& name, bool list_directory = false);
// Where a console path (/data/..., /mnt/...) really is: itself on the PS5, under a test folder elsewhere.
std::string console_path(const std::string& path);
}
