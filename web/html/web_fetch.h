// Loading pages and what they use (fetch.c).
#pragma once
#include <stddef.h>
#include "web_layout.h"

// An absolute URL or path for href relative to base (a URL or a file path).
char *web_resolve(const char *base, const char *href);
// Whether url is http:// or https://.
int web_is_http(const char *url);
// Gets url (a path, file://, http:// or data:): the body (malloc'd, NUL
// terminated, length in *len), or 0 with a message in *err (free it). The
// address after redirects goes in *final_url, the Content-Type (without
// parameters) in *content_type, when those are not 0.
char *web_fetch(const char *url, size_t *len, char **final_url, char **content_type, char **err);
// Gets and decodes a picture (BMP, PNG, PPM), or 0.
struct web_image *web_fetch_image(const char *url);
