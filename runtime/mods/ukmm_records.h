#pragma once
#include "cbor.h"
#include "formats.h"

formats::Bytes raw_bytes(const Cbor& v);
formats::Bytes ukmm_apply(const std::string& kind, const Cbor& record, const formats::Bytes* base, bool only_new);
