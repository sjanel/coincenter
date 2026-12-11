#include "metricsexporter.hpp"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <optional>

#include "abstractmetricgateway.hpp"
#include "exchange-name-enum.hpp"
#include "market.hpp"
#include "marketorderbook.hpp"
#include "metric.hpp"
#include "monetaryamount.hpp"
#include "monitoringinfo.hpp"
#include "order-book-line.hpp"
#include "queryresulttypes.hpp"
#include "timedef.hpp"

namespace cct {

namespace {
class MockMetricGateway : public AbstractMetricGateway {
 public:
  explicit MockMetricGateway(const MonitoringInfo& monitoringInfo) : AbstractMetricGateway(monitoringInfo) {}

  MOCK_METHOD(void, add, (MetricType metricType, MetricOperation op, const MetricKey& key, double val), (override));
  MOCK_METHOD(void, createHistogram, (const MetricKey& key, BucketBoundaries buckets), (override));
  MOCK_METHOD(void, createSummary, (const MetricKey& key, const MetricSummaryInfo& metricSummaryInfo), (override));
};
}  // namespace

class MetricsExporterTest : public ::testing::Test {
 protected:
  MonitoringInfo monitoringInfo;
  testing::NiceMock<MockMetricGateway> metricGateway{monitoringInfo};
  MetricsExporter metricsExporter{&metricGateway};
  Market market{"ETH", "EUR"};
  TimePoint ts{Clock::now()};
};

// A failed query returns an empty order book, for which there is no limit price to export.
TEST_F(MetricsExporterTest, OrderBooksWithoutBothBidsAndAsksAreNotExported) {
  MarketOrderBookLines bidLines;
  bidLines.pushBid(MonetaryAmount("3ETH"), MonetaryAmount("1300EUR"));
  bidLines.pushBid(MonetaryAmount("3ETH"), MonetaryAmount("1301EUR"));

  const MarketOrderBookConversionRates marketOrderBookConversionRates{
      {ExchangeNameEnum::binance, MarketOrderBook{}, std::nullopt},
      {ExchangeNameEnum::huobi, MarketOrderBook(ts, market, bidLines), std::nullopt},
      {ExchangeNameEnum::kraken,
       MarketOrderBook(ts, MonetaryAmount("1302EUR"), MonetaryAmount("1ETH"), MonetaryAmount("1301EUR"),
                       MonetaryAmount("2ETH"), {2, 2}),
       std::nullopt}};

  EXPECT_CALL(metricGateway, add(MetricType::kGauge, MetricOperation::kSet, testing::_, testing::_)).Times(0);
  for (const double val : {1302.0, 1301.0, 1.0, 2.0}) {
    EXPECT_CALL(metricGateway, add(MetricType::kGauge, MetricOperation::kSet, testing::_, val));
  }

  metricsExporter.exportOrderbookMetrics(marketOrderBookConversionRates);
}

}  // namespace cct
