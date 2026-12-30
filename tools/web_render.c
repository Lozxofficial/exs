// Renders an HTML file with exs's page viewer code (web/html), on the host,
// into a PPM picture: for checking layout changes without booting exs.
//
//     build/host/web-render page.html out.ppm [width]
//
// Pictures are loaded relative to the page's directory.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "html.h"
#include "web_fetch.h"
#include "web_layout.h"

static const char *page_path;

static struct web_image *load(const char *src, void *data) {
    char *full = web_resolve(page_path, src);
    struct web_image *img = web_fetch_image(full);
    free(full);
    return img; // leaked: the tool exits right after
}

static char *fetch_css(const char *href, size_t *len, void *data) {
    char *full = web_resolve(page_path, href);
    char *text = web_fetch(full, len, 0, 0, 0);
    free(full);
    return text;
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: web-render page.html out.ppm [width]\n");
        return 2;
    }
    page_path = argv[1];
    int w = argc > 3 ? atoi(argv[3]) : 800, h = 600;
    size_t n;
    char *err = 0;
    char *src = web_fetch(argv[1], &n, 0, 0, &err);
    if (!src) {
        fprintf(stderr, "web-render: %s\n", err);
        return 1;
    }
    html_document *doc = html_parse(src, n);
    html_style_document(doc, w, h, fetch_css, 0);
    struct web_page *page = web_layout(doc, w, h, load, 0);
    int ph = page->doc_height > 8000 ? 8000 : page->doc_height;
    uint32_t *px = calloc((size_t)w * (size_t)ph, 4);
    struct gfx g;
    gfx_init(&g, px, w, ph, w);
    page->height = ph; // paint all of it at once
    web_paint(page, &g, 0, 0);
    FILE *out = fopen(argv[2], "wb");
    if (!out) {
        perror(argv[2]);
        return 1;
    }
    fprintf(out, "P6 %d %d 255\n", w, ph);
    for (long i = 0; i < (long)w * ph; i++) {
        unsigned char c[3] = {(unsigned char)(px[i] >> 16), (unsigned char)(px[i] >> 8), (unsigned char)px[i]};
        fwrite(c, 1, 3, out);
    }
    fclose(out);
    printf("%s: %dx%d (%s)\n", argv[2], w, ph, doc->title ? doc->title : "no title");
    web_page_free(page);
    html_free(doc);
    free(src);
    free(px);
    return 0;
}
