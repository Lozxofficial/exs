// Settings the build writes into /etc from exs.conf: the host name
// (/etc/hostname) and how the network card gets its address (/etc/net.conf).
// The parsers here use nothing but the kernel's string functions, so the host
// unit tests (tests/unit) can run them.
#pragma once
#include "kernel.h"

#define HOSTNAME_MAX 64

struct netconf {
    bool is_static;                  // false: ask DHCP
    uint32_t ip, mask, gateway, dns; // host byte order, for a static address
};

// The host name: uname's nodename and what DHCP is told. "exs" until
// /etc/hostname or sethostname changes it.
extern char hostname[HOSTNAME_MAX + 1];

// Parses net.conf: "key = value" lines, # comments. Keys: mode (dhcp or
// static), address (a.b.c.d or a.b.c.d/prefix, /24 if left out), gateway and
// dns. Returns 0, the number of the first line it cannot use, or -1 for a
// static mode without an address. On an error *out is DHCP.
int netconf_parse(const char *text, struct netconf *out);

// Takes the host name from the first line of /etc/hostname: 1 to 64 letters,
// digits, '-' and '.', surrounding blanks ignored. Returns its length, or -1
// (and leaves out alone) if the line is not a valid name.
int hostname_parse(const char *text, char out[HOSTNAME_MAX + 1]);
