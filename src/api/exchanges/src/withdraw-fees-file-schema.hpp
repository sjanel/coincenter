#pragma once

#include "cct_hashmap.hpp"
#include "currencycode.hpp"
#include "exchange-name-enum.hpp"
#include "monetaryamount.hpp"

namespace cct::schema {

using WithdrawFeesFilePerExchange = HashMap<CurrencyCode, MonetaryAmount>;
using WithdrawFeesFile = HashMap<ExchangeNameEnum, WithdrawFeesFilePerExchange>;

}  // namespace cct::schema