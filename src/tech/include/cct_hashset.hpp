#pragma once

#define AMC_NONSTD_FEATURES
#include <amc/hashset.hpp>
#undef AMC_NONSTD_FEATURES

namespace cct {
using amc::FlatHashSet;
using amc::HashSet;
}  // namespace cct
