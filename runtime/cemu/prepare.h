#pragma once
#include <cstdint>

void prepare_open();
void prepare_device(uint64_t id);
bool prepare_allowed();
int prepare_begin(uint64_t id);
void prepare_end(int slot);
void prepare_leave();
void prepare_active(bool on);
bool prepare_is_active();
void prepare_skip();
bool prepare_skipped();
void prepare_everything_now();
bool prepare_everything();
bool prepare_only();
void prepare_finished();
