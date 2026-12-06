#include "gtest/gtest.h"
#include "penumbra_conformance/report.h"

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  bool report_write_failed = false;
  penumbra::conformance::InstallReportFromArguments(argc, argv,
                                                    report_write_failed);
  const int result = RUN_ALL_TESTS();
  return report_write_failed ? 1 : result;
}
