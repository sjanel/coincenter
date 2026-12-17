#pragma once

#include "cct_hashmap.hpp"
#include "cct_string.hpp"
#include "currencycode.hpp"

namespace cct::schema {

struct FreeCurrencyConverterResponse {
  struct Quote {
    string id;
    double val;
    string to;
    string fr;
  };

  HashMap<string, Quote> results;
};

struct FiatRatesSource2Response {
  string date;
  CurrencyCode base;
  HashMap<CurrencyCode, double> rates;
};

}  // namespace cct::schema