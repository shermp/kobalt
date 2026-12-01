#define KOBALT_WPE_NATIVE_PAGINATION
#include "../retained/reader-style.h"
#undef KOBALT_WPE_NATIVE_PAGINATION
#define retained control
#include "control-style.h"
#undef retained
#include "location-script.h"
#include "probe-view.h"
#include <string>

namespace {
constexpr char world[] = "pag3-spreads";

struct Configuration
{
    unsigned width, height, leaves, gap;
    bool automatic;
};

constexpr Configuration configurations[] = {
    { 800, 600, 1, 0, false },  { 800, 600, 2, 0, false }, { 800, 600, 2, 24, false },
    { 801, 600, 2, 47, false }, { 800, 600, 1, 24, true }, { 480, 720, 1, 24, false },
    { 800, 600, 2, 24, false }, { 800, 600, 1, 0, false }, { 800, 600, 2, 24, false },
    { 800, 600, 2, 24, false },
};

struct Run
{
    GMainLoop *loop;
    WebKitWebView *view;
    std::string script, direction, fixture;
    bool control, columns;
    std::string result = {};
    unsigned step = 0;
    int status = 1;
};

void submit(Run &state)
{
    const auto &c = configurations[state.step];
    const unsigned length = c.automatic ? c.width : (c.width - (c.leaves - 1) * c.gap) / c.leaves;
    wpe_toplevel_resize(wpe_view_get_toplevel(webkit_web_view_get_wpe_view(state.view)), c.width,
                        c.height);
    const bool rtl = state.direction == "rtl" || state.direction == "vertical-rl";
    webkit_web_view_set_pagination(state.view,
                                   state.control ? WEBKIT_PAGINATION_UNPAGINATED
                                           : rtl ? WEBKIT_PAGINATION_RIGHT_TO_LEFT
                                                 : WEBKIT_PAGINATION_LEFT_TO_RIGHT,
                                   c.automatic ? 0 : length, c.gap, state.columns);
    GVariantBuilder builder;
    g_variant_builder_init(&builder, G_VARIANT_TYPE_VARDICT);
    const auto number = [&](const char *key, unsigned value) {
        g_variant_builder_add(&builder, "{sv}", key, g_variant_new_uint32(value));
    };
    number("step", state.step);
    number("width", c.width);
    number("height", c.height);
    number("leaves", c.leaves);
    number("gap", c.gap);
    number("length", length);
    number("control", state.control);
    number("automatic", c.automatic);
    number("reattach", g_getenv("PAG3_SPREAD_REATTACH") != nullptr);
    number("captureFinal", g_getenv("PAG3_SPREAD_CAPTURE_FINAL") != nullptr);
    g_variant_builder_add(&builder, "{sv}", "direction",
                          g_variant_new_string(state.direction.c_str()));
    g_variant_builder_add(&builder, "{sv}", "fixture", g_variant_new_string(state.fixture.c_str()));
    g_autoptr(GVariant) arguments = g_variant_ref_sink(g_variant_builder_end(&builder));
    webkit_web_view_call_async_javascript_function(
            state.view, state.script.c_str(), -1, arguments, world, nullptr, nullptr,
            +[](GObject *source, GAsyncResult *result, gpointer data) {
                auto &state = *static_cast<Run *>(data);
                g_autoptr(GError) error = nullptr;
                g_autoptr(JSCValue) value = webkit_web_view_call_async_javascript_function_finish(
                        WEBKIT_WEB_VIEW(source), result, &error);
                if (!value) {
                    g_printerr("Probe: %s\n", error ? error->message : "missing result");
                    g_main_loop_quit(state.loop);
                    return;
                }
                g_autofree char *json = jsc_value_to_string(value);
                state.result = json;
                webkit_web_view_get_snapshot(
                        state.view, WEBKIT_SNAPSHOT_REGION_VISIBLE, WEBKIT_SNAPSHOT_OPTIONS_NONE,
                        nullptr,
                        +[](GObject *source, GAsyncResult *result, gpointer data) {
                            auto &state = *static_cast<Run *>(data);
                            g_autoptr(GError) error = nullptr;
                            g_autoptr(WebKitImage) image = webkit_web_view_get_snapshot_finish(
                                    WEBKIT_WEB_VIEW(source), result, &error);
                            if (!image) {
                                g_printerr("Snapshot: %s\n", error->message);
                                g_main_loop_quit(state.loop);
                                return;
                            }
                            g_autofree char *hash = g_compute_checksum_for_bytes(
                                    G_CHECKSUM_SHA256, webkit_image_as_bytes(image));
                            g_print("{\"step\":%u,\"nativeCount\":%u,\"snapshot\":\"%s\",\"data\":%s}\n",
                                    state.step,
                                    webkit_web_view_get_pagination_page_count(state.view), hash,
                                    state.result.c_str());
                            if (state.step == 2 && g_getenv("PAG3_SPREAD_PNG")) {
                                g_autoptr(GInputStream) stream = g_loadable_icon_load(
                                        G_LOADABLE_ICON(image), 0, nullptr, nullptr, &error);
                                g_autoptr(GFile) file =
                                        g_file_new_for_path(g_getenv("PAG3_SPREAD_PNG"));
                                g_autoptr(GFileOutputStream) output = stream
                                        ? g_file_replace(file, nullptr, FALSE, G_FILE_CREATE_NONE,
                                                         nullptr, &error)
                                        : nullptr;
                                if (!output
                                    || g_output_stream_splice(
                                               G_OUTPUT_STREAM(output), stream,
                                               GOutputStreamSpliceFlags(
                                                       G_OUTPUT_STREAM_SPLICE_CLOSE_SOURCE
                                                       | G_OUTPUT_STREAM_SPLICE_CLOSE_TARGET),
                                               nullptr, &error)
                                            < 0) {
                                    g_printerr("PNG: %s\n", error->message);
                                    g_main_loop_quit(state.loop);
                                    return;
                                }
                            }
                            if (++state.step == G_N_ELEMENTS(configurations)) {
                                state.status = 0;
                                g_main_loop_quit(state.loop);
                            } else if (state.step == 9 && g_getenv("PAG3_SPREAD_RELOAD"))
                                webkit_web_view_load_html(
                                        state.view,
                                        "<!DOCTYPE html><html><head><title>Next chapter</title></head><body></body></html>",
                                        "kobalt-epub://pag3/next.xhtml");
                            else
                                submit(state);
                        },
                        &state);
            },
            &state);
}
} // namespace

int main(int argc, char **argv)
{
    if (argc != 5 || (g_strcmp0(argv[1], "a") && g_strcmp0(argv[1], "c")))
        return 2;
    g_autoptr(GError) error = nullptr;
    g_autoptr(GMappedFile) script = g_mapped_file_new(argv[2], FALSE, &error);
    if (!script)
        return 2;
    std::string css = !g_strcmp0(argv[1], "a") ? control::readerStyle : retained::readerStyle;
    // One stylesheet supplies the body-column control; no renderer or transport fork.
    if (!g_strcmp0(argv[1], "a"))
        css += "body { width:100vw !important; height:100vh !important; column-width:var(--length) !important; column-gap:var(--gap) !important; }";
    if (!g_strcmp0(argv[1], "a") && g_getenv("PAG3_SPREAD_BODY_AXIS"))
        css += "html[style*=vertical] body { width:var(--length) !important; column-width:100vh !important; -webkit-column-axis:horizontal !important; }";
    css += "html { writing-mode:var(--writing) !important; direction:var(--direction) !important; } body {font-size:var(--pag3-font,20px) !important;line-height:24px} section {margin:0;padding:0;box-sizing:border-box;break-inside:avoid} a {color:black} p {margin:0}";
    // The paint guard regression must exercise publisher roots without opaque reader CSS.
    if (g_getenv("PAG4_PAINT_PROBE"))
        css.clear();
    g_autoptr(WebKitWebView) view = pag3::createView(css.c_str(), world, retained::policy);
    if (!view)
        return 2;
    if (g_getenv("PAG4_TRANSPARENT_VIEW")) {
        WebKitColor color{ 0, 0, 0, 0 };
        webkit_web_view_set_background_color(view, &color);
    }
    // Synthetic publication resource, using the same admitted URI scheme as the reader.
    webkit_web_context_register_uri_scheme(
            webkit_web_view_get_context(view), "kobalt-epub",
            +[](WebKitURISchemeRequest *request, gpointer) {
                static constexpr char svg[] =
                        "<svg xmlns='http://www.w3.org/2000/svg' width='1600' height='1600'><rect width='1600' height='1600' fill='gray'/><path d='M0 0L1600 1600' stroke='black' stroke-width='30'/></svg>";
                g_autoptr(GInputStream) stream =
                        g_memory_input_stream_new_from_data(svg, sizeof(svg) - 1, nullptr);
                webkit_uri_scheme_request_finish(request, stream, sizeof(svg) - 1, "image/svg+xml");
            },
            nullptr, nullptr);
    g_autoptr(GMainLoop) loop = g_main_loop_new(nullptr, FALSE);
    Run state{ loop,
               view,
               std::string(sourceLocationScript)
                       + std::string(g_mapped_file_get_contents(script),
                                     g_mapped_file_get_length(script)),
               argv[3],
               argv[4],
               !g_strcmp0(argv[1], "a"),
               g_getenv("PAG3_COLUMN_BREAKS") != nullptr };
    if (const char *start = g_getenv("PAG3_SPREAD_START")) {
        state.step = g_ascii_strtoull(start, nullptr, 10);
        if (state.step >= G_N_ELEMENTS(configurations))
            return 2;
    }
    g_signal_connect(view, "load-changed",
                     G_CALLBACK(+[](WebKitWebView *, WebKitLoadEvent event, gpointer data) {
                         if (event == WEBKIT_LOAD_FINISHED)
                             submit(*static_cast<Run *>(data));
                     }),
                     &state);
    const guint timer = g_timeout_add_seconds(
            60,
            +[](gpointer data) -> gboolean {
                g_main_loop_quit(static_cast<Run *>(data)->loop);
                return G_SOURCE_CONTINUE;
            },
            &state);
    webkit_web_view_load_html(
            view,
            "<!DOCTYPE html><html><head><title>Spread geometry</title></head><body></body></html>",
            "kobalt-epub://pag3/chapter.xhtml");
    g_main_loop_run(loop);
    g_source_remove(timer);
    return state.status;
}
