/* libgui_abi_test — the editor's UI library, called through its C ABI from C (WO-104).
 *
 * libgui is Rust behind libgui.h. A header that disagrees with the library
 * about a struct's layout, a missing system library, or a crate that no longer
 * builds shows up here, on every CI leg that builds the editor, rather than as
 * an editor that draws nothing. One frame is laid out and one button clicked:
 * the smallest use that crosses every part of the boundary the editor uses
 * (lifecycle, font, layout, input, responses, frame output).
 *
 * Linked with engine_core as the editor is, so the Rust library's maths calls
 * resolve against the engine's CORE-MATH (DR-0044) without a clash.
 */
#include <libgui.h>

#include <stdio.h>
#include <stdlib.h>

#ifndef LIBGUI_FONT_PATH
#error "LIBGUI_FONT_PATH: the build passes the bundled font's path"
#endif

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { \
    fprintf(stderr, "FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond); \
    fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); failures++; } } while (0)

static unsigned char* read_file(const char* path, long* len) {
    FILE* f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    *len = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char* buf = (unsigned char*)malloc((size_t)*len);
    if (buf && fread(buf, 1, (size_t)*len, f) != (size_t)*len) { free(buf); buf = NULL; }
    fclose(f);
    return buf;
}

/* One frame with one button; returns the button's response. */
static LibguiResponse frame(LibguiUi* ui) {
    libgui_begin_frame(ui, 320.0f, 200.0f, 1.0f, 1.0f / 60.0f);
    LibguiResponse r = libgui_button(ui, "OK");
    libgui_end_frame(ui);
    return r;
}

int main(void) {
    CHECK(libgui_abi_version() == LIBGUI_ABI_VERSION,
          "library ABI %u, header %u", libgui_abi_version(), LIBGUI_ABI_VERSION);
    CHECK(libgui_contract_version() >= 1, "contract version %u", libgui_contract_version());

    long font_len = 0;
    unsigned char* font = read_file(LIBGUI_FONT_PATH, &font_len);
    if (!font) { fprintf(stderr, "FAIL: cannot read %s\n", LIBGUI_FONT_PATH); return 1; }

    LibguiUi* ui = libgui_ui_new(font, (uint64_t)font_len);
    if (!ui) { fprintf(stderr, "FAIL: libgui_ui_new: %s\n", libgui_last_error()); return 1; }

    /* Laid out: the button has a rect this frame, and the frame has instances. */
    LibguiResponse r = frame(ui);
    LibguiRect rect = {0, 0, 0, 0};
    CHECK(libgui_rect_of(ui, r.id, &rect), "no rect for the button (id %llu)",
          (unsigned long long)r.id);
    CHECK(rect.w > 0.0f && rect.h > 0.0f, "button rect %gx%g", rect.w, rect.h);
    uint64_t instances = 0, batches = 0;
    libgui_frame_instances(ui, &instances);
    libgui_frame_batches(ui, &batches);
    CHECK(instances > 0 && batches > 0, "%llu instances, %llu batches",
          (unsigned long long)instances, (unsigned long long)batches);
    CHECK(libgui_instance_stride() > 0, "instance stride 0");

    /* Hit: press and release over the button's centre; exactly one click. */
    int clicks = 0;
    libgui_push_pointer_moved(ui, rect.x + rect.w * 0.5f, rect.y + rect.h * 0.5f);
    clicks += frame(ui).clicked;
    libgui_push_pointer_button(ui, LIBGUI_BUTTON_PRIMARY, 1);
    clicks += frame(ui).clicked;
    libgui_push_pointer_button(ui, LIBGUI_BUTTON_PRIMARY, 0);
    clicks += frame(ui).clicked;
    clicks += frame(ui).clicked;
    CHECK(clicks == 1, "%d clicks for one press and release", clicks);

    /* A press outside it is not a click. */
    libgui_push_pointer_moved(ui, 319.0f, 199.0f);
    clicks = frame(ui).clicked;
    libgui_push_pointer_button(ui, LIBGUI_BUTTON_PRIMARY, 1);
    clicks += frame(ui).clicked;
    libgui_push_pointer_button(ui, LIBGUI_BUTTON_PRIMARY, 0);
    clicks += frame(ui).clicked;
    CHECK(clicks == 0, "%d clicks for a press outside the button", clicks);

    CHECK(!libgui_ui_poisoned(ui), "ui poisoned: %s", libgui_last_error());
    libgui_ui_free(ui);
    free(font);

    if (failures) { fprintf(stderr, "%d failure(s)\n", failures); return 1; }
    printf("libgui ABI %u, contract %u: one frame laid out, one button clicked\n",
           libgui_abi_version(), libgui_contract_version());
    return 0;
}
