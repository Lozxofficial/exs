// Shared between the files of web/html; not part of the interface (html.h).
#pragma once
#include <stddef.h>
#include "html.h"

// entities.c
// Decodes the reference after '&' at s (n bytes): returns the bytes it used
// (with the ';') and the code point in *code, or 0 if it is not one.
int html_entity(const char *s, size_t n, unsigned *code);
// s with its character references decoded (malloc'd).
char *html_decode(const char *s, size_t n);
// Writes code as UTF-8 (1-4 bytes); invalid code points become U+FFFD.
int html_utf8_put(unsigned code, char *out);

// dom.c
html_node *html_node_new(enum html_node_type type);
void html_append(html_node *parent, html_node *child);
void html_insert_before(html_node *parent, html_node *child, html_node *ref);
void html_remove(html_node *n);
void html_node_free(html_node *n); // and its children
int html_is_void(const char *tag);
char *html_strdup(const char *s);
char *html_strndup(const char *s, size_t n);
