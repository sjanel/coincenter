#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <variant>

#include "cct_fixedcapacityvector.hpp"
#include "cct_smallvector.hpp"
#include "cct_string.hpp"
#include "cct_type_traits.hpp"
#include "cct_vector.hpp"
#include "duration-schema.hpp"
#include "exchange-name-enum.hpp"
#include "generic-object-json.hpp"
#include "market.hpp"
#include "monetaryamount.hpp"
#include "timedef.hpp"
#include "tradedefinitions.hpp"

namespace cct::schema {

#define CCT_AUTO_TRADE_STOP_CRITERIA_TYPES duration, protectLoss, secureProfit

enum class AutoTradeStopCriteriaType : int8_t { CCT_AUTO_TRADE_STOP_CRITERIA_TYPES };

class AutoTradeStopCriteriaValue {
 public:
  AutoTradeStopCriteriaValue() = default;

  explicit AutoTradeStopCriteriaValue(std::string_view valueStr);

  /// Tells whether this value is a duration, otherwise it is a percentage.
  bool isDuration() const { return std::holds_alternative<::cct::Duration>(_value); }

  ::cct::Duration duration() const { return std::get<::cct::Duration>(_value); }

  int maxEvolutionPercentage() const { return std::get<int>(_value); }

  std::size_t strLen() const;

  char* appendTo(char* buf) const;

  auto operator<=>(const AutoTradeStopCriteriaValue&) const = default;

 private:
  using Value = std::variant<int, ::cct::Duration>;

  Value _value;
};

struct AutoTradeStopCriterion {
  auto operator<=>(const AutoTradeStopCriterion&) const = default;

  AutoTradeStopCriteriaType type;
  AutoTradeStopCriteriaValue value;
};

/// Start amount in a given currency. It can be either:
///  - an absolute amount, for instance "0.5BTC"
///  - a percentage of the available amount of the accounts, for instance "50%EUR"
class AutoTradeStartAmount {
 public:
  AutoTradeStartAmount() noexcept = default;

  explicit AutoTradeStartAmount(std::string_view startAmountStr);

  /// Returns the absolute amount, or the percentage (with its currency) if 'isPercentage' is true.
  MonetaryAmount amount() const { return _amount; }

  bool isPercentage() const { return _isPercentage; }

 private:
  MonetaryAmount _amount;
  bool _isPercentage{};
};

struct AutoTradeMarketConfig {
  using trivially_relocatable = is_trivially_relocatable<string>::type;

  SmallVector<string, 2> accounts;
  string algorithmName;
  Duration repeatTime{std::chrono::seconds(5)};
  AutoTradeStartAmount baseStartAmount;
  AutoTradeStartAmount quoteStartAmount;

  vector<AutoTradeStopCriterion> stopCriteria;

  /// Orders are placed on the accounts only in real mode
  TradeMode tradeMode{TradeMode::simulation};
};

using AutoTradeExchangeConfig = std::unordered_map<Market, AutoTradeMarketConfig>;

using AutoTradeConfig =
    FixedCapacityVector<std::pair<ExchangeNameEnum, AutoTradeExchangeConfig>, kNbSupportedExchanges>;

}  // namespace cct::schema

template <>
struct glz::meta<::cct::schema::AutoTradeStopCriteriaType> {
  using enum ::cct::schema::AutoTradeStopCriteriaType;

  static constexpr auto value = enumerate(CCT_AUTO_TRADE_STOP_CRITERIA_TYPES);
};

#undef CCT_AUTO_TRADE_STOP_CRITERIA_TYPES

namespace glz {
template <>
struct from<JSON, ::cct::schema::AutoTradeStopCriteriaValue> {
  template <auto Opts, class It, class End>
  static void op(auto&& value, is_context auto&&, It&& it, End&& end) {
    // used as a value. As a key, the first quote will not be present.
    auto endIt = std::find(*it == '"' ? ++it : it, end, '"');
    value = ::cct::schema::AutoTradeStopCriteriaValue(std::string_view(it, endIt));
    it = ++endIt;
  }
};

template <>
struct to<JSON, ::cct::schema::AutoTradeStopCriteriaValue> {
  template <auto Opts, is_context Ctx, class B, class IX>
  static void op(auto&& value, Ctx&&, B&& b, IX&& ix) {
    ::cct::details::ToStrLikeJson<Opts>(value, b, ix);
  }
};

template <>
struct from<JSON, ::cct::schema::AutoTradeStartAmount> {
  template <auto Opts, class It, class End>
  static void op(auto&& value, is_context auto&&, It&& it, End&& end) {
    // used as a value. As a key, the first quote will not be present.
    auto endIt = std::find(*it == '"' ? ++it : it, end, '"');
    value = ::cct::schema::AutoTradeStartAmount(std::string_view(it, endIt));
    it = ++endIt;
  }
};
}  // namespace glz
