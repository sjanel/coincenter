#pragma once

#define AMC_NONSTD_FEATURES
#include <amc/hashmap.hpp>
#undef AMC_NONSTD_FEATURES

namespace cct {
using amc::FlatHashMap;
using amc::HashMap;
}  // namespace cct
