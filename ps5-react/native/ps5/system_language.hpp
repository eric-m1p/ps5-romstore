// Copyright (C) 2026 half144 and PS5 React contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional attribution term: see LICENSE-ATTRIBUTION.
#pragma once
#include <iterator>

inline constexpr int kSystemParamLanguage = 1; // SCE_SYSTEM_SERVICE_PARAM_ID_LANG
// The BCP 47 tag of an SCE_SYSTEM_PARAM_LANG_* value, or "" for one not known here.
inline const char* language_tag(int id) {
  static constexpr const char* kLanguages[] = {
    "ja", "en-US", "fr", "es", "de", "it", "nl", "pt-PT", "ru", "ko", "zh-Hant", "zh-Hans", "fi", "sv", "da",
    "no", "pl", "pt-BR", "en-GB", "tr", "es-419", "ar", "fr-CA", "cs", "hu", "el", "ro", "th", "vi", "id", "uk",
  };
  return id >= 0 && id < static_cast<int>(std::size(kLanguages)) ? kLanguages[id] : "";
}
