#ifndef UMBRA_PIPELINE_CMCD_OPTIONS_H_
#define UMBRA_PIPELINE_CMCD_OPTIONS_H_

#include <string>

namespace umbra::pipeline {

struct CmcdOptions {
  bool enabled = false;
  bool query = false;
  std::string content_id;
};

}

#endif
