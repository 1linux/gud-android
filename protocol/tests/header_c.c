/* SPDX-License-Identifier: MIT */
/* The wire header must stay usable from C. */
#include "gud_tunnel.h"

typedef char hdr_is_20_bytes[sizeof(struct gud_tunnel_hdr) == GUD_TUNNEL_HDR_SIZE ? 1 : -1];

int gud_tunnel_c_ok(void);
int gud_tunnel_c_ok(void) { return (int)sizeof(hdr_is_20_bytes); }
