#pragma once
#include <wpe/webkit.h>
#include <wpe/headless/wpe-headless.h>

namespace pag3 {
inline bool software(WebKitSettings *settings)
{
    unsigned disabled = 0;
    auto *features = webkit_settings_get_all_features();
    for (gsize i = 0; i < webkit_feature_list_get_length(features); ++i) {
        auto *feature = webkit_feature_list_get(features, i);
        const auto *id = webkit_feature_get_identifier(feature);
        if (g_str_equal(id, "HardwareAcceleration") || g_str_equal(id, "AcceleratedCompositing")
            || g_str_equal(id, "ForceCompositingMode")) {
            webkit_settings_set_feature_enabled(settings, feature, FALSE);
            disabled += !webkit_settings_get_feature_enabled(settings, feature);
        }
    }
    webkit_feature_list_unref(features);
    return disabled == 3;
}

inline WebKitWebView *createView(const char *cssText, const char *world, const char *policy)
{
    g_autoptr(WebKitSettings) settings = webkit_settings_new();
    if (!software(settings))
        return nullptr;
    webkit_settings_set_enable_javascript_markup(settings, FALSE);
    g_autoptr(WebKitUserContentManager) content = webkit_user_content_manager_new();
    auto *sheet = webkit_user_style_sheet_new_for_world(
            cssText, WEBKIT_USER_CONTENT_INJECT_TOP_FRAME, WEBKIT_USER_STYLE_LEVEL_USER, world,
            nullptr, nullptr);
    webkit_user_content_manager_add_style_sheet(content, sheet);
    webkit_user_style_sheet_unref(sheet);
    g_autoptr(WPEDisplay) display = wpe_display_headless_new();
    g_autoptr(WebKitNetworkSession) session = webkit_network_session_new_ephemeral();
    WebKitWebView *view = WEBKIT_WEB_VIEW(
            g_object_new(WEBKIT_TYPE_WEB_VIEW, "display", display, "settings", settings,
                         "user-content-manager", content, "network-session", session,
                         "default-content-security-policy", policy, nullptr));
    return view;
}
} // namespace pag3
