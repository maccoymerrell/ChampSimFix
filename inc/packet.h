#ifndef CHAMPSIM_PACKET_H
#define CHAMPSIM_PACKET_H

#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

#include "access_type.h"
#include "address.h"
#include "origin.h"

namespace champsim
{
struct request {
  bool is_translated = true;
  bool response_requested = true;
  // True when `address` is a virtual address that only means something together with origin.asid()
  // (a TLB lookup). Whatever holds such a request matches it on both the address and the address space.
  bool virtual_key = false;

  access_type type{access_type::LOAD};

  uint32_t pf_metadata = 0;
  // Provenance: which consumer issued this request, and which producer
  // (address space) it belongs to. See origin.h.
  champsim::origin origin{};

  champsim::address address{};
  champsim::address v_address{};
  champsim::address data{};
  uint64_t instr_id = 0;
  champsim::address ip{};

  std::vector<uint64_t> instr_depend_on_me{};
};

struct response {
  champsim::address address{};
  champsim::address v_address{};
  champsim::address data{};
  uint32_t pf_metadata = 0;
  std::vector<uint64_t> instr_depend_on_me{};
  // Provenance of the request this answers, so a receiver holding requests from several address
  // spaces can tell whose answer it is. Invalid when the responder does not say.
  champsim::origin origin{};

  response(champsim::address addr, champsim::address v_addr, champsim::address data_, uint32_t pf_meta, std::vector<uint64_t> deps,
           champsim::origin origin_ = {})
      : address(addr), v_address(v_addr), data(data_), pf_metadata(pf_meta), instr_depend_on_me(std::move(deps)), origin(origin_)
  {
  }
  explicit response(request req) : response(req.address, req.v_address, req.data, req.pf_metadata, req.instr_depend_on_me, req.origin) {}
};
}; // namespace champsim

#endif // CHAMPSIM_PACKET_H