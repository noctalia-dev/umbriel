#pragma once

#include <sys/socket.h>

namespace umbriel {

  // musl's CMSG_NXTHDR compares an unsigned length with a signed pointer difference.
  inline cmsghdr* nextControlMessage(msghdr& message, cmsghdr* header) {
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
    return CMSG_NXTHDR(&message, header);
#pragma GCC diagnostic pop
  }

} // namespace umbriel
