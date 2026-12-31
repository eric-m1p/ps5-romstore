// Copyright (C) 2026 half144 and PS5 React contributors
// SPDX-License-Identifier: MIT
#pragma once

namespace sevenzip {
// Reads the rest of a "7ZX1" request from standard input, extracts the 7z and reports on standard output.
// False when the request could not be read, so what follows it on standard input cannot be either.
bool run();
}
