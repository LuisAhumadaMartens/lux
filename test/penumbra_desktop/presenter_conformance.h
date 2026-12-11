#ifndef TEST_PENUMBRA_DESKTOP_PRESENTER_CONFORMANCE_H_
#define TEST_PENUMBRA_DESKTOP_PRESENTER_CONFORMANCE_H_

#include <functional>
#include <memory>
#include <ostream>
#include <string>

#include "absl/status/status.h"
#include "gtest/gtest.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/media_time.h"

namespace penumbra::desktop::conformance {

class PresenterHarness {
 public:
  virtual ~PresenterHarness() = default;
  virtual Presenter& GetPresenter() = 0;
  virtual absl::Status Refresh(const PresentRequest& request) = 0;
  virtual void SettleFeedback() = 0;
  [[nodiscard]] virtual bool ExpectsNoPresentationTimes() const {
    return false;
  }
  virtual DecodedVideoFrame MakeCpuFrame(MediaTime presentation_time) = 0;
};

struct PresenterCase {
  std::string name;
  std::function<std::unique_ptr<PresenterHarness>()> make;

  friend std::ostream& operator<<(std::ostream& stream,
                                  const PresenterCase& value) {
    return stream << value.name;
  }
};

class PresenterConformanceTest
    : public ::testing::TestWithParam<PresenterCase> {
 protected:
  void SetUp() override;

  std::unique_ptr<PresenterHarness> harness_;
};

DecodedVideoFrame MakeUniformI420Frame(MediaTime presentation_time);

std::string PresenterCaseName(
    const ::testing::TestParamInfo<PresenterCase>& info);

}

#endif
