#pragma once

#include <functional>

#include "cct_allocator.hpp"
#include "cct_flatset.hpp"
#include "cct_hashmap.hpp"
#include "cct_smallvector.hpp"
#include "currencycode.hpp"
#include "market-vector.hpp"
#include "market.hpp"
#include "marketorderbook.hpp"
#include "monetaryamount.hpp"

namespace cct {

using MarketSet = FlatSet<Market, std::less<Market>, allocator<Market>, MarketVector>;
using MarketOrderBookMap = HashMap<Market, MarketOrderBook>;
using MarketPriceMap = FlatHashMap<Market, MonetaryAmount>;
using MarketsPath = SmallVector<Market, 3>;

}  // namespace cct
