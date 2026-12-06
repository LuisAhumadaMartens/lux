#include "../../../tools/path_validation.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <system_error>

#include "gtest/gtest.h"

namespace {

namespace fs = std::filesystem;

class PathValidationTest : public testing::Test {
 protected:
  void SetUp() override {
    original_ = fs::current_path();
    const auto suffix =
        std::chrono::steady_clock::now().time_since_epoch().count();
    directory_ = original_ / ("path-validation-" + std::to_string(suffix));
    created_ = fs::create_directory(directory_);
    ASSERT_TRUE(created_);
    ASSERT_TRUE(fs::create_directory(directory_ / "root"));
    ASSERT_TRUE(fs::create_directory(directory_ / "outside"));
    std::ofstream(directory_ / "root" / "input.csv") << "input";
    std::ofstream(directory_ / "outside" / "secret.csv") << "secret";
    fs::current_path(directory_ / "root");
  }

  void TearDown() override {
    fs::current_path(original_);
    if (created_) {
      fs::remove_all(directory_);
    }
  }

  fs::path original_;
  fs::path directory_;
  bool created_ = false;
};

TEST_F(PathValidationTest, AcceptsContainedInputsAndOutputs) {
  EXPECT_EQ(lux::tools::ValidatePath("input.csv"), fs::canonical("input.csv"));
  EXPECT_EQ(lux::tools::ValidatePath("new.csv", true),
            fs::canonical(".") / "new.csv");
  EXPECT_EQ(lux::tools::ValidatePath("input.csv", true),
            fs::canonical("input.csv"));
  EXPECT_EQ(lux::tools::ValidatePath("."), fs::canonical("."));
}

TEST_F(PathValidationTest, RejectsTraversalAndOutsidePaths) {
  EXPECT_THROW(lux::tools::ValidatePath("../outside/secret.csv"),
               std::runtime_error);
  EXPECT_THROW(lux::tools::ValidatePath("sub/../input.csv"),
               std::runtime_error);
  EXPECT_THROW(lux::tools::ValidatePath(directory_ / "outside" / "secret.csv"),
               std::runtime_error);
  EXPECT_THROW(
      lux::tools::ValidatePath(directory_ / "outside" / "new.csv", true),
      std::runtime_error);
}

TEST_F(PathValidationTest, RejectsSymlinkEscapesAndOutputSymlinks) {
  std::error_code error;
  fs::create_directory_symlink(directory_ / "outside", "escape", error);
  if (error) {
    GTEST_SKIP() << "symlinks unavailable: " << error.message();
  }
  fs::create_symlink(directory_ / "outside" / "secret.csv", "link.csv");
  fs::create_symlink("missing.csv", "dangling.csv");
  fs::create_symlink("input.csv", "inside.csv");
  EXPECT_EQ(lux::tools::ValidatePath("inside.csv"), fs::canonical("input.csv"));
  EXPECT_THROW(lux::tools::ValidatePath("inside.csv", true),
               std::runtime_error);
  EXPECT_THROW(lux::tools::ValidatePath("escape/secret.csv"),
               std::runtime_error);
  EXPECT_THROW(lux::tools::ValidatePath("escape/new.csv", true),
               std::runtime_error);
  EXPECT_THROW(lux::tools::ValidatePath("link.csv"), std::runtime_error);
  EXPECT_THROW(lux::tools::ValidatePath("link.csv", true), std::runtime_error);
  EXPECT_THROW(lux::tools::ValidatePath("dangling.csv", true),
               std::runtime_error);
}

}
