#pragma once
#include <initializer_list>
#include <string>

void words_language(const std::string& code);
const char* tr(const char* text);
std::string tr(const std::string& text);
std::string trf(const char* text, std::initializer_list<std::string> parts);
std::string words_of(const std::string& code);
std::string words_lower(const std::string& text);
