#include "request-retry.hpp"

#include <gtest/gtest.h>

#include <string_view>

#include "cct_exception.hpp"
#include "httpclient.hpp"
#include "httprequestoptions.hpp"
#include "httprequesttype.hpp"
#include "permanentrequestoptions.hpp"
#include "query-retry-policy.hpp"
#include "runmodes.hpp"
#include "timedef.hpp"

namespace cct {

// Not in an anonymous namespace as glaze needs a type with external linkage
struct RequestRetryTestResponse {
  int code{};
  int value{};
};

class RequestRetryTest : public ::testing::Test {
 protected:
  using TooManyFailuresPolicy = QueryRetryPolicy::TooManyFailuresPolicy;

  RequestRetryTestResponse query(std::string_view endpoint, TooManyFailuresPolicy tooManyFailuresPolicy) {
    nbTries = 0;
    RequestRetry requestRetry(
        httpClient, HttpRequestOptions(HttpRequestType::kGet),
        QueryRetryPolicy{
            .initialRetryDelay = Duration{}, .nbMaxRetries = 2, .tooManyFailuresPolicy = tooManyFailuresPolicy});
    return requestRetry.query<RequestRetryTestResponse>(endpoint, [this](const RequestRetryTestResponse& response) {
      ++nbTries;
      return response.code == 0 ? RequestRetry::Status::kResponseOK : RequestRetry::Status::kResponseError;
    });
  }

  // HttpClient keeps a reference to the URL
  static constexpr std::string_view kTestUrl = "https://this-url-does-not-exist-12345";

  HttpClient httpClient{kTestUrl, nullptr, PermanentRequestOptions(), settings::RunMode::kQueryResponseOverriden};
  int nbTries{};
};

TEST_F(RequestRetryTest, Success) {
  httpClient.setOverridenQueryResponses({{"/ok", R"({"code":0,"value":42})"}});

  for (const auto policy : {TooManyFailuresPolicy::kReturnEmpty, TooManyFailuresPolicy::kThrowException}) {
    EXPECT_EQ(query("/ok", policy).value, 42);
    EXPECT_EQ(nbTries, 1);
  }
}

TEST_F(RequestRetryTest, ErrorsAreReportedAccordingToPolicy) {
  httpClient.setOverridenQueryResponses({{"/error", R"({"code":1,"value":42})"}, {"/invalid", "<html>"}});

  EXPECT_EQ(query("/error", TooManyFailuresPolicy::kReturnEmpty).value, 0);
  EXPECT_EQ(nbTries, 3);

  EXPECT_THROW(query("/error", TooManyFailuresPolicy::kThrowException), exception);
  EXPECT_EQ(nbTries, 3);

  EXPECT_THROW(query("/invalid", TooManyFailuresPolicy::kThrowException), exception);
}

}  // namespace cct
