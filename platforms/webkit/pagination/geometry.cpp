#define KOBALT_WPE_NATIVE_PAGINATION
#include "../retained/reader-style.h"
#undef KOBALT_WPE_NATIVE_PAGINATION
#define retained control
#include "control-style.h"
#undef retained

#include <wpe/webkit.h>
#include <wpe/headless/wpe-headless.h>

#include "probe-view.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {
constexpr char world[] = "pag3-geometry";
constexpr char probe[] = R"JS(
    const root = document.documentElement;
    const body = document.body;
    root.style.setProperty('--reader-font-size', '24px');
    await document.fonts.ready;
    await Promise.allSettled(Array.from(document.images, image => image.decode()));
    const css = target => {
        const s = getComputedStyle(target);
        return [s.overflowX, s.overflowY, s.columnWidth, s.columnGap, s.direction, s.writingMode];
    };
    const markers = Array.from(document.querySelectorAll('[id],h1,h2'));
    const names = markers.map((element, i) => element.id || element.localName + i);
    const rects = element => Array.from(element.getClientRects(), r =>
        [Math.round(r.x), Math.round(r.y), Math.round(r.width), Math.round(r.height)]);
    const metrics = () => [innerWidth, innerHeight, root.clientWidth, root.clientHeight,
        root.scrollWidth, root.scrollHeight, scrollX, scrollY];
    const stops = [0, innerWidth, innerWidth * 2, -innerWidth, -innerWidth * 2, 1e7, -1e7];
    const samples = [];
    for (const x of stops) {
        scrollTo(x, 0);
        await new Promise(requestAnimationFrame);
        await new Promise(requestAnimationFrame);
        samples.push([x, scrollX, scrollY, Object.fromEntries(markers.map((el, i) => [names[i], rects(el)]))]);
    }
    scrollTo(0, 1e7);
    await new Promise(requestAnimationFrame);
    await new Promise(requestAnimationFrame);
    return JSON.stringify({support: CSS.supports("overflow-y", "-webkit-paged-x"),
        root: css(root), body: css(body), metrics: metrics(), samples});
)JS";

struct Run
{
    GMainLoop *loop;
    int status = 1;
};
} // namespace

int main(int argc, char **argv)
{
    if (argc != 5 || !std::strchr("ac", argv[1][0]) || std::strlen(argv[1]) != 1)
        return 2;
    const char arm = argv[1][0];
    const char *cssText = arm == 'a' ? control::readerStyle : retained::readerStyle;
    g_autoptr(GError) error = nullptr;
    g_autoptr(GMappedFile) file = g_mapped_file_new(argv[2], FALSE, &error);
    if (!file)
        return 2;
    g_autoptr(GBytes) bytes = g_mapped_file_get_bytes(file);
    g_autoptr(WebKitWebView) view = pag3::createView(cssText, world, retained::policy);
    if (!view)
        return 2;
    wpe_toplevel_resize(wpe_view_get_toplevel(webkit_web_view_get_wpe_view(view)),
                        std::atoi(argv[3]), std::atoi(argv[4]));
    g_autoptr(GMainLoop) loop = g_main_loop_new(nullptr, FALSE);
    Run state{ loop };
    g_signal_connect(view, "load-changed",
                     G_CALLBACK(+[](WebKitWebView *view, WebKitLoadEvent event, gpointer data) {
                         if (event != WEBKIT_LOAD_FINISHED)
                             return;
                         g_printerr("load-finish native_count=%u\n",
                                    webkit_web_view_get_pagination_page_count(view));
                         webkit_web_view_call_async_javascript_function(
                                 view, probe, -1, nullptr, world, nullptr, nullptr,
                                 +[](GObject *source, GAsyncResult *result, gpointer data) {
                                     auto &state = *static_cast<Run *>(data);
                                     g_autoptr(GError) error = nullptr;
                                     g_autoptr(JSCValue) value =
                                             webkit_web_view_call_async_javascript_function_finish(
                                                     WEBKIT_WEB_VIEW(source), result, &error);
                                     if (value) {
                                         g_autofree char *json = jsc_value_to_string(value);
                                         std::puts(json);
                                         g_printerr("geometry-ready native_count=%u\n",
                                                    webkit_web_view_get_pagination_page_count(
                                                            WEBKIT_WEB_VIEW(source)));
                                         state.status = 0;
                                     } else
                                         g_printerr("%s\n", error->message);
                                     g_main_loop_quit(state.loop);
                                 },
                                 data);
                     }),
                     &state);
    const guint timer = g_timeout_add_seconds(
            15,
            +[](gpointer data) -> gboolean {
                g_main_loop_quit(static_cast<Run *>(data)->loop);
                return G_SOURCE_CONTINUE;
            },
            &state);
    if (arm == 'c') {
        const bool rtl = !g_strcmp0(g_getenv("PAG3_RTL"), "1");
        const bool explicitLength = !g_strcmp0(g_getenv("PAG3_EXPLICIT_LENGTH"), "1");
        const bool columnBreaks = !g_strcmp0(g_getenv("PAG3_COLUMN_BREAKS"), "1");
        webkit_web_view_set_pagination(
                view, rtl ? WEBKIT_PAGINATION_RIGHT_TO_LEFT : WEBKIT_PAGINATION_LEFT_TO_RIGHT,
                explicitLength ? std::atoi(argv[3]) : 0, 0, columnBreaks);
    }
    webkit_web_view_load_bytes(view, bytes, "application/xhtml+xml", "UTF-8", "about:blank");
    g_main_loop_run(loop);
    g_source_remove(timer);
    return state.status;
}
