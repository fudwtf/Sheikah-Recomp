#pragma once
#include <string>

struct ImFont;

enum class KeyboardAnswer { None, Done, Cancelled };

bool keyboard_open();
void keyboard_show(const std::u16string& text, int most);
void keyboard_hide();
KeyboardAnswer keyboard_poll(std::u16string& text);
void keyboard_draw(ImFont* font);
