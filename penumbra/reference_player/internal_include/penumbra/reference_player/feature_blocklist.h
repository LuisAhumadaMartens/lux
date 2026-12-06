#ifndef PENUMBRA_REFERENCE_PLAYER_FEATURE_BLOCKLIST_H_
#define PENUMBRA_REFERENCE_PLAYER_FEATURE_BLOCKLIST_H_

#include <span>
#include <string>

#include "penumbra/reference_player/decoder_blocklist.h"

namespace penumbra {

enum class BlocklistedFeature {
  kDisplayRefreshRateMatching,
};

struct FeatureBlocklistEntry {
  BlocklistedFeature feature = BlocklistedFeature::kDisplayRefreshRateMatching;
  BlocklistEntry match;
};

const FeatureBlocklistEntry* FindFeatureBlocklistEntry(
    std::span<const FeatureBlocklistEntry> entries, BlocklistedFeature feature,
    const DeviceProfile& device, std::span<const std::string> ignored_entries);

const FeatureBlocklistEntry* FindFeatureBlocklistEntry(
    BlocklistedFeature feature, const DeviceProfile& device,
    std::span<const std::string> ignored_entries);

}

#endif
