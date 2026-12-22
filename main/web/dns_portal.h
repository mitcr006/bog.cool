#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Starts a lightweight UDP/53 captive-portal DNS responder resolving queries to 192.168.4.1. */
void dns_portal_start(void);
void dns_portal_stop(void);
bool dns_portal_is_running(void);

#ifdef __cplusplus
}
#endif
