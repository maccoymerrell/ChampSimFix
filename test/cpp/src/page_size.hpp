#ifndef TEST_PAGE_SIZE_HPP
#define TEST_PAGE_SIZE_HPP

#include "champsim.h"
#include "util/bits.h"
#include "util/units.h"

namespace champsim::test
{
/**
 * Changes the page size of the simulation as long as this object exists.
 */
class with_page_size
{
  unsigned old_size = PAGE_SIZE;
  unsigned old_log2 = LOG2_PAGE_SIZE;

public:
  explicit with_page_size(champsim::data::bytes size)
  {
    PAGE_SIZE = static_cast<unsigned>(size.count());
    LOG2_PAGE_SIZE = champsim::lg2(PAGE_SIZE);
  }
  ~with_page_size()
  {
    PAGE_SIZE = old_size;
    LOG2_PAGE_SIZE = old_log2;
  }
  with_page_size(const with_page_size&) = delete;
  with_page_size& operator=(const with_page_size&) = delete;
};

/**
 * The size of 2^order pages
 */
inline champsim::data::bytes pages(std::size_t order) { return champsim::data::bytes{PAGE_SIZE} * (1ll << order); }
} // namespace champsim::test

#endif
