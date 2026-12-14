// The interface in English or Japanese.
#pragma once
#include <cstddef>
#include <string_view>

void setLanguage(int choice);  // 0 follows the system, 1 English, 2 Japanese
const char* translate(std::string_view english, const char* otherwise);

// Takes the whole array, so lists with \0 separators work too.
template <std::size_t N>
const char* tr(const char (&english)[N]) {
    return translate(std::string_view(english, N - 1), english);
}
