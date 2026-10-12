// The compiler's <limits.h> plus the POSIX path limits.
#pragma once
#include_next <limits.h>
#ifndef PATH_MAX
#define PATH_MAX 1024
#endif
#ifndef NAME_MAX
#define NAME_MAX 255
#endif
#ifndef PIPE_BUF
#define PIPE_BUF 4096
#endif
#ifndef SSIZE_MAX
#define SSIZE_MAX LONG_MAX
#endif
