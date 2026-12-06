#ifndef UMBRA_PIPELINE_DASH_INDEX_RESOLVER_H_
#define UMBRA_PIPELINE_DASH_INDEX_RESOLVER_H_

#include <memory>

#include "umbra/fetch/fetch_types.h"

namespace umbra::pipeline {

[[nodiscard]] std::shared_ptr<fetch::IndexResolver> CreateDashIndexResolver();

}

#endif
