#define KOBALT_WPE_NATIVE_PAGINATION
#include "../retained/reader-style.h"
#undef KOBALT_WPE_NATIVE_PAGINATION
#define retained control
#include "control-style.h"
#undef retained
#include "probe-view.h"
#include "media-script.h"
#include "location-script.h"
#include <string>

namespace {
constexpr char world[] = "pag3-media";

struct Run
{
    GMainLoop *loop;
    WebKitWebView *view;
    bool control;
    unsigned step = 0, test = 0, capture = 0;
    int status = 1;
    std::string result;
    std::string script = {};
    std::string strategy = {};
};

void submit(Run &state);

void snapshot(GObject *source, GAsyncResult *result, gpointer data)
{
    auto &state = *static_cast<Run *>(data);
    g_autoptr(GError) error = nullptr;
    g_autoptr(WebKitImage) image =
            webkit_web_view_get_snapshot_finish(WEBKIT_WEB_VIEW(source), result, &error);
    if (!image) {
        g_printerr("Snapshot: %s\n", error->message);
        g_main_loop_quit(state.loop);
        return;
    }
    GBytes *bytes = webkit_image_as_bytes(image);
    g_autofree char *hash = g_compute_checksum_for_bytes(G_CHECKSUM_SHA256, bytes);
    g_print("{\"step\":%u,\"case\":%u,\"capture\":%u,\"count\":%u,\"snapshot\":\"%s\",\"data\":%s}\n",
            state.step, state.test, state.capture,
            webkit_web_view_get_pagination_page_count(state.view), hash, state.result.c_str());
    if (const char *path = g_getenv("PAG3_PROBE_PNG")) {
        g_autoptr(GInputStream) encoded =
                g_loadable_icon_load(G_LOADABLE_ICON(image), 0, nullptr, nullptr, &error);
        g_autoptr(GFile) file = g_file_new_for_path(path);
        g_autoptr(GFileOutputStream) output = encoded
                ? g_file_replace(file, nullptr, FALSE, G_FILE_CREATE_NONE, nullptr, &error)
                : nullptr;
        if (!output
            || g_output_stream_splice(
                       G_OUTPUT_STREAM(output), encoded,
                       GOutputStreamSpliceFlags(G_OUTPUT_STREAM_SPLICE_CLOSE_SOURCE
                                                | G_OUTPUT_STREAM_SPLICE_CLOSE_TARGET),
                       nullptr, &error)
                    < 0) {
            g_printerr("PNG: %s\n", error ? error->message : "missing stream");
            g_main_loop_quit(state.loop);
            return;
        }
        state.status = 0;
        g_main_loop_quit(state.loop);
        return;
    }
    if (++state.capture < 3) {
        submit(state);
        return;
    }
    state.capture = 0;
    if (++state.test == 8) {
        state.test = 0;
        if (++state.step == 7) {
            state.status = 0;
            g_main_loop_quit(state.loop);
            return;
        }
    }
    submit(state);
}

void submit(Run &state)
{
    // Same-document transitions include both semantics and a round-trip resize.
    const unsigned modes[] = { 1, 0, 1, 0, 1, 1, 1 };
    const bool columns[] = { false, false, true, true, false, false, false };
    if (g_getenv("PAG3_VIEW_BACKGROUND")) {
        const double paper = state.test == 6 ? 0 : 1;
        WebKitColor color{ paper, paper, paper, 1 };
        webkit_web_view_set_background_color(state.view, &color);
    }
    const unsigned bodyWidth = state.step == 5 ? 520 : 480;
    const unsigned bodyHeight = state.step == 5 ? 360 : 640;
    const unsigned margins[8][4] = { { 0, 0, 0, 0 },     { 17, 29, 31, 43 }, { 37, 41, 53, 61 },
                                     { 31, 43, 17, 29 }, { 0, 0, 0, 0 },     { 17, 29, 31, 43 },
                                     { 17, 29, 31, 43 }, { 17, 29, 31, 43 } };
    const auto &inset = margins[state.test];
    const bool viewport = state.strategy == "viewport";
    const unsigned width = bodyWidth - (viewport ? inset[1] + inset[3] : 0);
    const unsigned height = bodyHeight - (viewport ? inset[0] + inset[2] : 0);
    wpe_toplevel_resize(wpe_view_get_toplevel(webkit_web_view_get_wpe_view(state.view)), width,
                        height);
    webkit_web_view_set_pagination(state.view,
                                   !state.control && modes[state.step]
                                           ? WEBKIT_PAGINATION_LEFT_TO_RIGHT
                                           : WEBKIT_PAGINATION_UNPAGINATED,
                                   0, 0, columns[state.step]);
    GVariantBuilder builder;
    g_variant_builder_init(&builder, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&builder, "{sv}", "caseIndex", g_variant_new_uint32(state.test));
    g_variant_builder_add(&builder, "{sv}", "capture", g_variant_new_uint32(state.capture));
    g_variant_builder_add(&builder, "{sv}", "staticMargins",
                          g_variant_new_uint32(g_getenv("PAG3_MEDIA_STATIC_MARGINS") != nullptr));
    g_variant_builder_add(&builder, "{sv}", "strategy",
                          g_variant_new_string(state.strategy.c_str()));
    g_variant_builder_add(&builder, "{sv}", "bodyWidth", g_variant_new_uint32(bodyWidth));
    g_variant_builder_add(&builder, "{sv}", "bodyHeight", g_variant_new_uint32(bodyHeight));
    g_variant_builder_add(&builder, "{sv}", "targetWidth", g_variant_new_uint32(width));
    g_variant_builder_add(&builder, "{sv}", "targetHeight", g_variant_new_uint32(height));
    g_variant_builder_add(&builder, "{sv}", "marginTop", g_variant_new_uint32(inset[0]));
    g_variant_builder_add(&builder, "{sv}", "marginRight", g_variant_new_uint32(inset[1]));
    g_variant_builder_add(&builder, "{sv}", "marginBottom", g_variant_new_uint32(inset[2]));
    g_variant_builder_add(&builder, "{sv}", "marginLeft", g_variant_new_uint32(inset[3]));
    g_autoptr(GVariant) parameters = g_variant_ref_sink(g_variant_builder_end(&builder));
    webkit_web_view_call_async_javascript_function(
            state.view, state.script.c_str(), -1, parameters, world, nullptr, nullptr,
            +[](GObject *source, GAsyncResult *result, gpointer data) {
                auto &state = *static_cast<Run *>(data);
                g_autoptr(GError) error = nullptr;
                g_autoptr(JSCValue) value = webkit_web_view_call_async_javascript_function_finish(
                        WEBKIT_WEB_VIEW(source), result, &error);
                if (!value || error) {
                    g_printerr("Probe: %s\n", error ? error->message : "missing result");
                    g_main_loop_quit(state.loop);
                    return;
                }
                g_autofree char *json = jsc_value_to_string(value);
                state.result = json;
                webkit_web_view_get_snapshot(state.view, WEBKIT_SNAPSHOT_REGION_VISIBLE,
                                             WEBKIT_SNAPSHOT_OPTIONS_NONE, nullptr, snapshot,
                                             &state);
            },
            &state);
}
} // namespace

int main(int argc, char **argv)
{
    if ((argc != 3 && argc != 4) || (g_strcmp0(argv[1], "a") && g_strcmp0(argv[1], "c")))
        return 2;
    const bool controlMode = !g_strcmp0(argv[1], "a");
    g_autoptr(GError) error = nullptr;
    g_autoptr(GMappedFile) file = g_mapped_file_new(argv[2], FALSE, &error);
    if (!file)
        return 2;
    std::string document(g_mapped_file_get_contents(file), g_mapped_file_get_length(file));
    if (g_getenv("PAG3_MEDIA_STATIC_MARGINS"))
        document.insert(document.find("</head>"),
                        "<style>@page { margin: 17px 29px 31px 43px; }</style>");
    g_autoptr(GBytes) bytes = g_bytes_new(document.data(), document.size());
    const std::string strategy =
            argc == 4 && g_getenv("PAG3_MARGIN_STRATEGY") ? g_getenv("PAG3_MARGIN_STRATEGY") : "";
    std::string css = controlMode ? control::readerStyle : retained::readerStyle;
    if (argc == 4) {
        css += "html { background: var(--pag3-paper, white) !important; color: var(--pag3-ink, black) !important; }";
        if (strategy == "css" || strategy == "clone") {
            css += "body { width: 100vw !important; padding: var(--pag3-top, 0px) var(--pag3-right, 0px) var(--pag3-bottom, 0px) var(--pag3-left, 0px) !important; column-gap: calc(var(--pag3-left, 0px) + var(--pag3-right, 0px)) !important; }";
            if (strategy == "clone")
                css += "body { -webkit-box-decoration-break: clone !important; box-decoration-break: clone !important; }";
        }
    }
    g_autoptr(WebKitWebView) view = pag3::createView(css.c_str(), world, retained::policy);
    if (!view)
        return 2;
    wpe_toplevel_resize(wpe_view_get_toplevel(webkit_web_view_get_wpe_view(view)), 480, 640);
    g_autoptr(GMainLoop) loop = g_main_loop_new(nullptr, FALSE);
    Run state{ loop, view, controlMode, 0, 0, 0, 1, {} };
    if (g_getenv("PAG3_PROBE_PNG")) {
        state.test = 6;
        state.capture = 1;
    }
    state.script = probe;
    state.strategy = strategy;
    if (argc == 4) {
        g_autoptr(GMappedFile) script = g_mapped_file_new(argv[3], FALSE, &error);
        if (!script)
            return 2;
        state.script = std::string(sourceLocationScript)
                + std::string(g_mapped_file_get_contents(script), g_mapped_file_get_length(script));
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
                return G_SOURCE_REMOVE;
            },
            &state);
    if (!controlMode && !g_getenv("PAG3_MEDIA_STATIC_MARGINS"))
        webkit_web_view_set_pagination(view, WEBKIT_PAGINATION_LEFT_TO_RIGHT, 0, 0, FALSE);
    webkit_web_view_load_bytes(view, bytes, "application/xhtml+xml", "UTF-8", "about:blank");
    g_main_loop_run(loop);
    g_source_remove(timer);
    return state.status;
}
