#include "penumbra_conformance/report.h"

#include <string>
#include <vector>

#include "gtest/gtest.h"

namespace penumbra::conformance {
namespace {

TEST(ConformanceReportTest, EscapesJsonControlCharactersInEveryField) {
  const std::vector<ReportEntry> entries = {{.port = "a\tb",
                                             .suite = "c\rd",
                                             .test = std::string("e\0f", 3),
                                             .result = "\"\\\n"}};
  const std::string report = FormatReport(entries, 2);
  EXPECT_NE(report.find("\"name\": \"a\\u0009b\""), std::string::npos);
  EXPECT_NE(report.find("\"suite\": \"c\\u000dd\""), std::string::npos);
  EXPECT_NE(report.find("\"test\": \"e\\u0000f\""), std::string::npos);
  EXPECT_NE(report.find("\"result\": \"\\\"\\\\\\n\""), std::string::npos);
}

}
}
