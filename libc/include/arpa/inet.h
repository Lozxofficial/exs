// Converting IPv4 addresses between text and binary.
#pragma once
#include <netinet/in.h>

int inet_pton(int af, const char *src, void *dst);                       // 1 ok, 0 not an address
const char *inet_ntop(int af, const void *src, char *dst, socklen_t size); // 0 with errno on failure
int inet_aton(const char *s, struct in_addr *out);
in_addr_t inet_addr(const char *s); // INADDR_NONE if it is not an address
char *inet_ntoa(struct in_addr a);  // a static buffer
