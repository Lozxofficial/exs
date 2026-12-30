# --- web: the HTML page viewer (web/html), for the `web` package ---
# htmlview shows pages on the desktop, html2text prints them on the console.
# Both use the CSS engine in the UI library (ui/src/css.c); until that is in
# the tree, web/html/css_fallback.c stands in for it (the default look only).

WEB_ROOT      := $(BUILD)/pkgbin/web/root
WEB_PKG_FILES := $(WEB_ROOT)/bin/htmlview $(WEB_ROOT)/bin/html2text
WEB_CFLAGS     = $(UI_CFLAGS) -I web/include -I web/html -I desktop/exsd
WEB_LIB_SRCS  := $(filter-out web/html/htmlview.c web/html/html2text.c $(if $(wildcard ui/src/css.c),web/html/css_fallback.c),$(wildcard web/html/*.c))
WEB_LIB_OBJS  := $(patsubst %.c,$(BUILD)/%.o,$(WEB_LIB_SRCS)) $(BUILD)/desktop/exsd/image.o $(BUILD)/user/pkg/inflate.o

$(BUILD)/web/%.o: web/%.c $(wildcard web/include/*.h web/html/*.h) ui/include/exs_css.h
	@mkdir -p $(dir $@)
	$(CC) $(WEB_CFLAGS) -c $< -o $@

$(WEB_ROOT)/bin/%: $(BUILD)/web/html/%.o $(WEB_LIB_OBJS) $(CRT0) $(UI_LIB) $(LIBC)
	@mkdir -p $(dir $@)
	$(LD) $(USER_LDFLAGS) -o $@ $(CRT0) $< $(WEB_LIB_OBJS) $(UI_LIB) $(LIBC)

# The parser, CSS and layout built for the host: renders a page into a PPM
# picture without booting exs (build/host/web-render page.html out.ppm [width])
HOST_WEB := $(BUILD)/host/web-render
web-render: $(HOST_WEB)
.PHONY: web-render
$(HOST_WEB): $(wildcard web/html/*.c web/html/*.h web/include/*.h ui/src/*.c ui/fonts/*.c) tools/web_render.c desktop/exsd/image.c user/pkg/inflate.c
	@mkdir -p $(dir $@)
	$(HOST_CC) -std=gnu11 -O2 -g $(WARN) -I web/include -I web/html -I ui/include -I ui/fonts -I desktop/exsd -o $@ \
	    tools/web_render.c $(filter-out web/html/htmlview.c web/html/html2text.c $(if $(wildcard ui/src/css.c),web/html/css_fallback.c),$(wildcard web/html/*.c)) \
	    $(wildcard ui/src/css*.c) ui/src/gfx.c $(wildcard ui/fonts/*.c) desktop/exsd/image.c user/pkg/inflate.c -lm
