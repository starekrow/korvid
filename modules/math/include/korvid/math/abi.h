// Korvid math: the C types (korvid_abi/math/kv_math.h) as the ABI's tables name them. For
// the .cc behind another module's C header, whose records and signatures hold a kv_vec2 or
// a kv_color: include this and they are known (korvid/core/abi_table.h).
#pragma once
#include "korvid/core/abi_table.h"
#include "korvid_abi/math/kv_math.h"

KV_ABI_TYPE_RECORD(kv_vec2);
KV_ABI_TYPE_RECORD(kv_point2);
KV_ABI_TYPE_RECORD(kv_rect2);
KV_ABI_TYPE_RECORD(kv_color);
