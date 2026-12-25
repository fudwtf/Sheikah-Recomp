#pragma once
#include <cstdint>
#include <string>

bool crash_debugged();
[[noreturn]] void crash_end(int code);
[[noreturn]] void crash_stop();
void crash_open();
void crash_keep_log();
uint64_t crash_place(void* address);
void crash_test_hang(unsigned long keep);
void crash_test_heap();
void crash_test_fail();
