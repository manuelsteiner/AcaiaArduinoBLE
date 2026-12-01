// Firmware version: the only number to change for a release. It counts on from upstream's 3.3.0
// (3.3.1, 3.3.2, ...), and every image published is a new version.
#define FW_VERSION "3.3.7"

#include <stdint.h>
// Build number for the update check, computed from the version (the hub uses the same rule):
// (major*1000 + minor)*1000 + patch, each part 0-999, e.g. 3.3.2 -> 3003002. 0 = not x.y.z.
// A device installs only a higher build. Releases up to 3.3.1 had hand-counted builds (up to 7),
// so every computed build is higher than those.
constexpr uint32_t fwBuildOf(const char* v){
  uint32_t build = 0, part = 0;
  int parts = 0, digits = 0;
  for(;; v++){
    if(*v >= '0' && *v <= '9'){
      part = part * 10 + (*v - '0');
      if(++digits > 3) return 0;
    }else if(*v == '.' || *v == 0){
      if(!digits || ++parts > 3) return 0;
      build = build * 1000 + part;
      part = 0; digits = 0;
      if(*v == 0) break;
    }else{
      return 0;
    }
  }
  return parts == 3 ? build : 0;
}
#define FW_BUILD fwBuildOf(FW_VERSION)
static_assert(FW_BUILD > 0, "FW_VERSION must be x.y.z with each part 0-999");
