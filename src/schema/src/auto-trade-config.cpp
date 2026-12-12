#include "auto-trade-config.hpp"

#include <cstring>
#include <string_view>
#include <type_traits>
#include <variant>

#include "cct_invalid_argument_exception.hpp"
#include "currencycode.hpp"
#include "durationstring.hpp"
#include "monetaryamount.hpp"
#include "nchars.hpp"
#include "stringconv.hpp"
#include "timedef.hpp"

namespace cct::schema {

namespace {
constexpr int kNbSignificantUnitsDuration = 10;
}

AutoTradeStopCriteriaValue::AutoTradeStopCriteriaValue(std::string_view valueStr) {
  if (valueStr.empty()) {
    throw invalid_argument("Unexpected str {} to parse AutoTradeStopCriteriaValue", valueStr);
  }
  if (valueStr.back() == '%') {
    valueStr.remove_suffix(1);
    _value = StringToIntegral(valueStr);
  } else {
    _value = ParseDuration(valueStr);
  }
}

char* AutoTradeStopCriteriaValue::appendTo(char* buf) const {
  return std::visit(
      [&buf](const auto& value) -> char* {
        if constexpr (std::is_same_v<std::decay_t<decltype(value)>, ::cct::Duration>) {
          auto str = DurationToString(value, kNbSignificantUnitsDuration);
          std::memcpy(buf, str.data(), str.size());
          return buf + str.size();
        } else if constexpr (std::is_same_v<std::decay_t<decltype(value)>, int>) {
          auto str = IntegralToCharVector(value);
          std::memcpy(buf, str.data(), str.size());
          buf += str.size();
          *buf = '%';
          return buf + 1;
        } else {
          return buf;
        }
      },
      _value);
}

std::size_t AutoTradeStopCriteriaValue::strLen() const {
  return std::visit(
      [](const auto& value) -> std::size_t {
        if constexpr (std::is_same_v<std::decay_t<decltype(value)>, ::cct::Duration>) {
          return DurationToString(value, kNbSignificantUnitsDuration).size();
        } else if constexpr (std::is_same_v<std::decay_t<decltype(value)>, int>) {
          return static_cast<std::size_t>(nchars(value)) + 1U;  // + 1 for the '%' suffix
        } else {
          return 0;
        }
      },
      _value);
}

AutoTradeStartAmount::AutoTradeStartAmount(std::string_view startAmountStr) {
  // '%' is a valid character for a currency code, so it should not be given to the MonetaryAmount parser
  const auto percentPos = startAmountStr.find('%');
  if (percentPos == std::string_view::npos) {
    _amount = MonetaryAmount(startAmountStr);
  } else {
    _amount = MonetaryAmount(startAmountStr.substr(0, percentPos), CurrencyCode(startAmountStr.substr(percentPos + 1)));
    _isPercentage = true;
    if (_amount.toNeutral() > MonetaryAmount(100)) {
      throw invalid_argument("Start amount '{}' should not be larger than 100%", startAmountStr);
    }
  }
  if (_amount < 0) {
    throw invalid_argument("Start amount '{}' should not be negative", startAmountStr);
  }
}

}  // namespace cct::schema