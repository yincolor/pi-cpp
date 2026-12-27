#include "pi/ai/zstd.hpp"

#include <cstddef>

#ifdef PI_CPP_HAS_ZSTD
#include <zstd.h>
#endif

namespace pi::ai {

bool zstdAvailable() {
#ifdef PI_CPP_HAS_ZSTD
  return true;
#else
  return false;
#endif
}

bool zstdCompress(const std::string& input, std::string* output) {
#ifdef PI_CPP_HAS_ZSTD
  if (!output) return false;
  const size_t bound = ZSTD_compressBound(input.size());
  output->resize(bound);
  const size_t written = ZSTD_compress(output->data(), bound, input.data(), input.size(), 3);
  if (ZSTD_isError(written)) {
    output->clear();
    return false;
  }
  output->resize(written);
  return true;
#else
  (void)input;
  if (output) output->clear();
  return false;
#endif
}

}  // namespace pi::ai
