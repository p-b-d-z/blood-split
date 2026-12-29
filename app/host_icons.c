// Linux desktop glue for Blood Split: X11 _NET_WM_ICON and a StatusNotifierItem tray icon.
// Kept in the app host layer so the vendored ui package stays app-agnostic.
#define _POSIX_C_SOURCE 200809L
#include <dbus/dbus.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <xcb/xcb.h>

#include "host_icons_data.h"

extern uint64_t blood_ui_post_event(uint64_t host, uint64_t kind, uint64_t mods, int64_t a, int64_t b);

#define BSC_SNI_PATH "/StatusNotifierItem"
#define BSC_SNI_IFACE "org.kde.StatusNotifierItem"
#define BSC_SNI_WATCHER "org.kde.StatusNotifierWatcher"
#define BSC_MENU_PATH "/MenuBar"
#define BSC_MENU_IFACE "com.canonical.dbusmenu"
#define BSC_EV_QUIT 10u
#define BSC_QUIT_APP 1u

typedef struct {
    uint64_t host;
    xcb_window_t xwin;
    char display[256];
    char service[128];
    atomic_bool want_show;
    atomic_bool shutdown;
    pthread_t thread;
    bool thread_started;
} HostIcons;

static HostIcons g_icons;
static uint8_t g_icon32[32u * 32u * 4u];
static uint8_t g_icon64[64u * 64u * 4u];

static void icon_to_network_bytes(const uint32_t *src, uint8_t *dst, int side) {
    size_t n = (size_t)side * (size_t)side;
    for (size_t i = 0; i < n; i++) {
        uint32_t p = src[i];
        dst[i * 4u + 0u] = (uint8_t)((p >> 24) & 0xffu);
        dst[i * 4u + 1u] = (uint8_t)((p >> 16) & 0xffu);
        dst[i * 4u + 2u] = (uint8_t)((p >> 8) & 0xffu);
        dst[i * 4u + 3u] = (uint8_t)(p & 0xffu);
    }
}

static xcb_atom_t intern_atom(xcb_connection_t *c, const char *name) {
    xcb_intern_atom_reply_t *reply = xcb_intern_atom_reply(
        c, xcb_intern_atom(c, 0u, (uint16_t)strlen(name), name), NULL);
    xcb_atom_t atom = reply ? reply->atom : XCB_ATOM_NONE;
    free(reply);
    return atom;
}

static bool window_has_pid(xcb_connection_t *c, xcb_window_t win, xcb_atom_t pid_atom) {
    xcb_get_property_reply_t *reply = xcb_get_property_reply(
        c, xcb_get_property(c, 0u, win, pid_atom, XCB_ATOM_CARDINAL, 0u, 1u), NULL);
    bool match = false;
    if (reply && reply->type == XCB_ATOM_CARDINAL && reply->format == 32 && reply->value_len >= 1u) {
        uint32_t pid = *(const uint32_t *)xcb_get_property_value(reply);
        match = pid == (uint32_t)getpid();
    }
    free(reply);
    return match;
}

static xcb_window_t find_own_window_rec(xcb_connection_t *c, xcb_window_t win, xcb_atom_t pid_atom, int depth) {
    if (window_has_pid(c, win, pid_atom)) return win;
    if (depth <= 0) return XCB_WINDOW_NONE;
    xcb_query_tree_reply_t *tree = xcb_query_tree_reply(c, xcb_query_tree(c, win), NULL);
    if (!tree) return XCB_WINDOW_NONE;
    xcb_window_t found = XCB_WINDOW_NONE;
    int n = xcb_query_tree_children_length(tree);
    xcb_window_t *children = xcb_query_tree_children(tree);
    for (int i = 0; i < n && found == XCB_WINDOW_NONE; i++) {
        found = find_own_window_rec(c, children[i], pid_atom, depth - 1);
    }
    free(tree);
    return found;
}

static xcb_window_t find_own_window(xcb_connection_t *c) {
    xcb_screen_iterator_t it = xcb_setup_roots_iterator(xcb_get_setup(c));
    if (!it.rem) return XCB_WINDOW_NONE;
    xcb_atom_t pid_atom = intern_atom(c, "_NET_WM_PID");
    if (pid_atom == XCB_ATOM_NONE) return XCB_WINDOW_NONE;
    xcb_window_t root = it.data->root;
    // A compositor may reparent the client, so walk a few levels below the root.
    return find_own_window_rec(c, root, pid_atom, 3);
}

static bool set_x11_icon_once(HostIcons *st) {
    const char *disp = getenv("DISPLAY");
    if (!disp || !disp[0]) return false;
    if (strlen(disp) >= sizeof(st->display)) return false;
    xcb_connection_t *c = xcb_connect(disp, NULL);
    if (!c || xcb_connection_has_error(c)) {
        if (c) xcb_disconnect(c);
        return false;
    }
    xcb_window_t win = find_own_window(c);
    if (win == XCB_WINDOW_NONE) {
        xcb_disconnect(c);
        return false;
    }
    xcb_atom_t icon_atom = intern_atom(c, "_NET_WM_ICON");
    if (icon_atom == XCB_ATOM_NONE) {
        xcb_disconnect(c);
        return false;
    }
    const struct { int side; const uint32_t *pixels; } sizes[] = {
        { 16, BSC_ICON_16_ARGB },
        { 32, BSC_ICON_32_ARGB },
        { 64, BSC_ICON_64_ARGB },
    };
    size_t words = 0u;
    for (size_t i = 0u; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        words += 2u + (size_t)sizes[i].side * (size_t)sizes[i].side;
    }
    uint32_t *data = (uint32_t *)malloc(words * sizeof(uint32_t));
    if (!data) {
        xcb_disconnect(c);
        return false;
    }
    size_t at = 0u;
    for (size_t i = 0u; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        int side = sizes[i].side;
        data[at++] = (uint32_t)side;
        data[at++] = (uint32_t)side;
        memcpy(&data[at], sizes[i].pixels, (size_t)side * (size_t)side * sizeof(uint32_t));
        at += (size_t)side * (size_t)side;
    }
    xcb_void_cookie_t ck = xcb_change_property_checked(
        c, XCB_PROP_MODE_REPLACE, win, icon_atom, XCB_ATOM_CARDINAL, 32u,
        (uint32_t)words, data);
    xcb_generic_error_t *err = xcb_request_check(c, ck);
    free(err);
    free(data);
    st->xwin = win;
    memcpy(st->display, disp, strlen(disp) + 1u);
    xcb_disconnect(c);
    return true;
}

static void set_x11_icon(HostIcons *st) {
    const char *disp = getenv("DISPLAY");
    if (!disp || !disp[0]) return;
    // The window was just created on another connection; retry until the server has it.
    for (int attempt = 0; attempt < 30; attempt++) {
        if (set_x11_icon_once(st)) return;
        struct timespec pause = { 0, 10000000L };
        nanosleep(&pause, NULL);
    }
}

static void show_window_from_tray(HostIcons *st) {
    atomic_store(&st->want_show, true);
    if (st->xwin == XCB_WINDOW_NONE || st->display[0] == '\0') return;
    xcb_connection_t *c = xcb_connect(st->display, NULL);
    if (!c || xcb_connection_has_error(c)) {
        if (c) xcb_disconnect(c);
        return;
    }
    xcb_screen_t *screen = xcb_setup_roots_iterator(xcb_get_setup(c)).data;
    if (!screen) {
        xcb_disconnect(c);
        return;
    }
    xcb_atom_t active_atom = intern_atom(c, "_NET_ACTIVE_WINDOW");
    xcb_map_window(c, st->xwin);
    if (active_atom != XCB_ATOM_NONE) {
        xcb_client_message_event_t ev;
        memset(&ev, 0, sizeof(ev));
        ev.response_type = XCB_CLIENT_MESSAGE;
        ev.format = 32u;
        ev.window = st->xwin;
        ev.type = active_atom;
        ev.data.data32[0] = 2u;
        ev.data.data32[1] = XCB_CURRENT_TIME;
        xcb_send_event(c, 0, screen->root,
                       XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT | XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY,
                       (const char *)&ev);
    }
    uint32_t stack = XCB_STACK_MODE_ABOVE;
    xcb_configure_window(c, st->xwin, XCB_CONFIG_WINDOW_STACK_MODE, &stack);
    xcb_flush(c);
    xcb_disconnect(c);
}

// ---------------------------------------------------------------- tray D-Bus service

static void append_icon_pixmaps(DBusMessageIter *iter) {
    DBusMessageIter arr;
    dbus_message_iter_open_container(iter, DBUS_TYPE_ARRAY, "(iiay)", &arr);
    const struct { int side; const uint8_t *data; } icons[] = {
        { 64, g_icon64 },
        { 32, g_icon32 },
    };
    for (size_t i = 0u; i < sizeof(icons) / sizeof(icons[0]); i++) {
        DBusMessageIter st;
        dbus_message_iter_open_container(&arr, DBUS_TYPE_STRUCT, NULL, &st);
        dbus_int32_t side = (dbus_int32_t)icons[i].side;
        dbus_message_iter_append_basic(&st, DBUS_TYPE_INT32, &side);
        dbus_message_iter_append_basic(&st, DBUS_TYPE_INT32, &side);
        DBusMessageIter bytes;
        dbus_message_iter_open_container(&st, DBUS_TYPE_ARRAY, "y", &bytes);
        dbus_message_iter_append_fixed_array(&bytes, DBUS_TYPE_BYTE, &icons[i].data,
                                             (int)((size_t)icons[i].side * (size_t)icons[i].side * 4u));
        dbus_message_iter_close_container(&st, &bytes);
        dbus_message_iter_close_container(&arr, &st);
    }
    dbus_message_iter_close_container(iter, &arr);
}

static const char *const SNI_PROPERTIES[] = {
    "Category", "Id", "Title", "Status", "WindowId", "IconThemePath", "IconName",
    "IconPixmap", "OverlayIconName", "OverlayIconPixmap", "AttentionIconName",
    "AttentionIconPixmap", "AttentionMovieName", "ToolTip", "ItemIsMenu", "Menu",
};

static bool append_sni_property_check(const char *name);

static bool append_sni_property(DBusMessageIter *iter, const char *name) {
    if (strcmp(name, "Category") == 0) {
        DBusMessageIter v;
        dbus_message_iter_open_container(iter, DBUS_TYPE_VARIANT, "s", &v);
        const char *val = "ApplicationStatus";
        dbus_message_iter_append_basic(&v, DBUS_TYPE_STRING, &val);
        dbus_message_iter_close_container(iter, &v);
        return true;
    }
    if (strcmp(name, "Id") == 0) {
        DBusMessageIter v;
        dbus_message_iter_open_container(iter, DBUS_TYPE_VARIANT, "s", &v);
        const char *val = "blood-split";
        dbus_message_iter_append_basic(&v, DBUS_TYPE_STRING, &val);
        dbus_message_iter_close_container(iter, &v);
        return true;
    }
    if (strcmp(name, "Title") == 0) {
        DBusMessageIter v;
        dbus_message_iter_open_container(iter, DBUS_TYPE_VARIANT, "s", &v);
        const char *val = "Blood Split";
        dbus_message_iter_append_basic(&v, DBUS_TYPE_STRING, &val);
        dbus_message_iter_close_container(iter, &v);
        return true;
    }
    if (strcmp(name, "Status") == 0) {
        DBusMessageIter v;
        dbus_message_iter_open_container(iter, DBUS_TYPE_VARIANT, "s", &v);
        const char *val = "Active";
        dbus_message_iter_append_basic(&v, DBUS_TYPE_STRING, &val);
        dbus_message_iter_close_container(iter, &v);
        return true;
    }
    if (strcmp(name, "WindowId") == 0) {
        DBusMessageIter v;
        dbus_message_iter_open_container(iter, DBUS_TYPE_VARIANT, "i", &v);
        dbus_int32_t val = 0;
        dbus_message_iter_append_basic(&v, DBUS_TYPE_INT32, &val);
        dbus_message_iter_close_container(iter, &v);
        return true;
    }
    if (strcmp(name, "IconThemePath") == 0) {
        DBusMessageIter v;
        dbus_message_iter_open_container(iter, DBUS_TYPE_VARIANT, "s", &v);
        const char *val = "";
        dbus_message_iter_append_basic(&v, DBUS_TYPE_STRING, &val);
        dbus_message_iter_close_container(iter, &v);
        return true;
    }
    if (strcmp(name, "IconName") == 0) {
        DBusMessageIter v;
        dbus_message_iter_open_container(iter, DBUS_TYPE_VARIANT, "s", &v);
        const char *val = "blood-split";
        dbus_message_iter_append_basic(&v, DBUS_TYPE_STRING, &val);
        dbus_message_iter_close_container(iter, &v);
        return true;
    }
    if (strcmp(name, "IconPixmap") == 0) {
        DBusMessageIter v;
        dbus_message_iter_open_container(iter, DBUS_TYPE_VARIANT, "a(iiay)", &v);
        append_icon_pixmaps(&v);
        dbus_message_iter_close_container(iter, &v);
        return true;
    }
    if (strcmp(name, "OverlayIconName") == 0 || strcmp(name, "AttentionIconName") == 0 ||
        strcmp(name, "AttentionMovieName") == 0) {
        DBusMessageIter v;
        dbus_message_iter_open_container(iter, DBUS_TYPE_VARIANT, "s", &v);
        const char *val = "";
        dbus_message_iter_append_basic(&v, DBUS_TYPE_STRING, &val);
        dbus_message_iter_close_container(iter, &v);
        return true;
    }
    if (strcmp(name, "OverlayIconPixmap") == 0 || strcmp(name, "AttentionIconPixmap") == 0) {
        DBusMessageIter v;
        dbus_message_iter_open_container(iter, DBUS_TYPE_VARIANT, "a(iiay)", &v);
        DBusMessageIter arr;
        dbus_message_iter_open_container(&v, DBUS_TYPE_ARRAY, "(iiay)", &arr);
        dbus_message_iter_close_container(&v, &arr);
        dbus_message_iter_close_container(iter, &v);
        return true;
    }
    if (strcmp(name, "ToolTip") == 0) {
        DBusMessageIter v;
        dbus_message_iter_open_container(iter, DBUS_TYPE_VARIANT, "(sa(iiay)ss)", &v);
        DBusMessageIter st;
        dbus_message_iter_open_container(&v, DBUS_TYPE_STRUCT, NULL, &st);
        const char *empty = "";
        const char *title = "Blood Split";
        const char *desc = "Lossless video splitter";
        dbus_message_iter_append_basic(&st, DBUS_TYPE_STRING, &empty);
        append_icon_pixmaps(&st);
        dbus_message_iter_append_basic(&st, DBUS_TYPE_STRING, &title);
        dbus_message_iter_append_basic(&st, DBUS_TYPE_STRING, &desc);
        dbus_message_iter_close_container(&v, &st);
        dbus_message_iter_close_container(iter, &v);
        return true;
    }
    if (strcmp(name, "ItemIsMenu") == 0) {
        DBusMessageIter v;
        dbus_message_iter_open_container(iter, DBUS_TYPE_VARIANT, "b", &v);
        dbus_bool_t val = FALSE;
        dbus_message_iter_append_basic(&v, DBUS_TYPE_BOOLEAN, &val);
        dbus_message_iter_close_container(iter, &v);
        return true;
    }
    if (strcmp(name, "Menu") == 0) {
        DBusMessageIter v;
        dbus_message_iter_open_container(iter, DBUS_TYPE_VARIANT, "o", &v);
        const char *val = BSC_MENU_PATH;
        dbus_message_iter_append_basic(&v, DBUS_TYPE_OBJECT_PATH, &val);
        dbus_message_iter_close_container(iter, &v);
        return true;
    }
    return false;
}

static void send_reply(DBusConnection *conn, DBusMessage *reply) {
    if (!reply) return;
    dbus_connection_send(conn, reply, NULL);
    dbus_connection_flush(conn);
    dbus_message_unref(reply);
}

static void send_empty_reply(DBusConnection *conn, DBusMessage *msg) {
    send_reply(conn, dbus_message_new_method_return(msg));
}

static void handle_properties_get(DBusConnection *conn, DBusMessage *msg, HostIcons *st) {
    (void)st;
    DBusMessageIter it;
    if (!dbus_message_iter_init(msg, &it) || dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_STRING) {
        send_empty_reply(conn, msg);
        return;
    }
    const char *iface = NULL;
    dbus_message_iter_get_basic(&it, &iface);
    if (!dbus_message_iter_next(&it) || dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_STRING) {
        send_empty_reply(conn, msg);
        return;
    }
    const char *prop = NULL;
    dbus_message_iter_get_basic(&it, &prop);
    if (!iface || !prop || (strcmp(iface, BSC_SNI_IFACE) != 0 && strcmp(iface, BSC_MENU_IFACE) != 0)) {
        send_reply(conn, dbus_message_new_error(msg, DBUS_ERROR_UNKNOWN_PROPERTY, "unknown property"));
        return;
    }
    if (strcmp(iface, BSC_MENU_IFACE) == 0) {
        DBusMessage *reply = dbus_message_new_method_return(msg);
        DBusMessageIter out, v;
        dbus_message_iter_init_append(reply, &out);
        if (strcmp(prop, "Version") == 0) {
            dbus_message_iter_open_container(&out, DBUS_TYPE_VARIANT, "u", &v);
            dbus_uint32_t val = 3u;
            dbus_message_iter_append_basic(&v, DBUS_TYPE_UINT32, &val);
        } else if (strcmp(prop, "TextDirection") == 0) {
            dbus_message_iter_open_container(&out, DBUS_TYPE_VARIANT, "s", &v);
            const char *val = "ltr";
            dbus_message_iter_append_basic(&v, DBUS_TYPE_STRING, &val);
        } else if (strcmp(prop, "Status") == 0) {
            dbus_message_iter_open_container(&out, DBUS_TYPE_VARIANT, "s", &v);
            const char *val = "normal";
            dbus_message_iter_append_basic(&v, DBUS_TYPE_STRING, &val);
        } else {
            dbus_message_iter_open_container(&out, DBUS_TYPE_VARIANT, "as", &v);
            DBusMessageIter arr;
            dbus_message_iter_open_container(&v, DBUS_TYPE_ARRAY, "s", &arr);
            dbus_message_iter_close_container(&v, &arr);
        }
        dbus_message_iter_close_container(&out, &v);
        send_reply(conn, reply);
        return;
    }
    if (!append_sni_property_check(prop)) {
        send_reply(conn, dbus_message_new_error(msg, DBUS_ERROR_UNKNOWN_PROPERTY, "unknown property"));
        return;
    }
    DBusMessage *reply = dbus_message_new_method_return(msg);
    DBusMessageIter out;
    dbus_message_iter_init_append(reply, &out);
    append_sni_property(&out, prop);
    send_reply(conn, reply);
}

static bool append_sni_property_check(const char *name) {
    for (size_t i = 0u; i < sizeof(SNI_PROPERTIES) / sizeof(SNI_PROPERTIES[0]); i++) {
        if (strcmp(SNI_PROPERTIES[i], name) == 0) return true;
    }
    return false;
}

static void handle_properties_get_all(DBusConnection *conn, DBusMessage *msg) {
    DBusMessageIter it;
    const char *iface = NULL;
    if (dbus_message_iter_init(msg, &it) && dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_STRING) {
        dbus_message_iter_get_basic(&it, &iface);
    }
    bool menu = iface && strcmp(iface, BSC_MENU_IFACE) == 0;
    DBusMessage *reply = dbus_message_new_method_return(msg);
    DBusMessageIter out, dict;
    dbus_message_iter_init_append(reply, &out);
    dbus_message_iter_open_container(&out, DBUS_TYPE_ARRAY, "{sv}", &dict);
    if (menu) {
        const char *version = "Version";
        dbus_uint32_t ver = 3u;
        const char *direction = "TextDirection";
        const char *ltr = "ltr";
        const char *status = "Status";
        const char *normal = "normal";
        const char *iconpath = "IconThemePath";
        DBusMessageIter entry, v, arr;
        dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &version);
        dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "u", &v);
        dbus_message_iter_append_basic(&v, DBUS_TYPE_UINT32, &ver);
        dbus_message_iter_close_container(&entry, &v);
        dbus_message_iter_close_container(&dict, &entry);
        dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &direction);
        dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "s", &v);
        dbus_message_iter_append_basic(&v, DBUS_TYPE_STRING, &ltr);
        dbus_message_iter_close_container(&entry, &v);
        dbus_message_iter_close_container(&dict, &entry);
        dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &status);
        dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "s", &v);
        dbus_message_iter_append_basic(&v, DBUS_TYPE_STRING, &normal);
        dbus_message_iter_close_container(&entry, &v);
        dbus_message_iter_close_container(&dict, &entry);
        dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &iconpath);
        dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "as", &v);
        dbus_message_iter_open_container(&v, DBUS_TYPE_ARRAY, "s", &arr);
        dbus_message_iter_close_container(&v, &arr);
        dbus_message_iter_close_container(&entry, &v);
        dbus_message_iter_close_container(&dict, &entry);
    } else {
        for (size_t i = 0u; i < sizeof(SNI_PROPERTIES) / sizeof(SNI_PROPERTIES[0]); i++) {
            DBusMessageIter entry;
            dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
            dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &SNI_PROPERTIES[i]);
            append_sni_property(&entry, SNI_PROPERTIES[i]);
            dbus_message_iter_close_container(&dict, &entry);
        }
    }
    dbus_message_iter_close_container(&out, &dict);
    send_reply(conn, reply);
}

static void append_menu_item_props(DBusMessageIter *props, int32_t id) {
    bool has_label = id == 1 || id == 2;
    const char *label = id == 1 ? "Show Blood Split" : (id == 2 ? "Quit" : "");
    if (has_label) {
        DBusMessageIter entry, v;
        const char *key = "label";
        dbus_message_iter_open_container(props, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
        dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "s", &v);
        dbus_message_iter_append_basic(&v, DBUS_TYPE_STRING, &label);
        dbus_message_iter_close_container(&entry, &v);
        dbus_message_iter_close_container(props, &entry);
    }
    const char *enabled = "enabled";
    const char *visible = "visible";
    dbus_bool_t yes = TRUE;
    DBusMessageIter entry, v;
    dbus_message_iter_open_container(props, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &enabled);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "b", &v);
    dbus_message_iter_append_basic(&v, DBUS_TYPE_BOOLEAN, &yes);
    dbus_message_iter_close_container(&entry, &v);
    dbus_message_iter_close_container(props, &entry);
    dbus_message_iter_open_container(props, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &visible);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "b", &v);
    dbus_message_iter_append_basic(&v, DBUS_TYPE_BOOLEAN, &yes);
    dbus_message_iter_close_container(&entry, &v);
    dbus_message_iter_close_container(props, &entry);
    if (id == 0) {
        const char *display = "children-display";
        const char *submenu = "submenu";
        dbus_message_iter_open_container(props, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &display);
        dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "s", &v);
        dbus_message_iter_append_basic(&v, DBUS_TYPE_STRING, &submenu);
        dbus_message_iter_close_container(&entry, &v);
        dbus_message_iter_close_container(props, &entry);
    }
}

static void append_menu_item(DBusMessageIter *iter, int32_t id, bool with_children) {
    DBusMessageIter st, props, children;
    dbus_message_iter_open_container(iter, DBUS_TYPE_STRUCT, NULL, &st);
    dbus_message_iter_append_basic(&st, DBUS_TYPE_INT32, &id);
    dbus_message_iter_open_container(&st, DBUS_TYPE_ARRAY, "{sv}", &props);
    append_menu_item_props(&props, id);
    dbus_message_iter_close_container(&st, &props);
    dbus_message_iter_open_container(&st, DBUS_TYPE_ARRAY, "v", &children);
    if (with_children && id == 0) {
        for (int32_t child = 1; child <= 2; child++) {
            DBusMessageIter v;
            dbus_message_iter_open_container(&children, DBUS_TYPE_VARIANT, "(ia{sv}av)", &v);
            append_menu_item(&v, child, false);
            dbus_message_iter_close_container(&children, &v);
        }
    }
    dbus_message_iter_close_container(&st, &children);
    dbus_message_iter_close_container(iter, &st);
}

static void handle_menu_layout(DBusConnection *conn, DBusMessage *msg) {
    DBusMessageIter it;
    int32_t parent = 0;
    int32_t depth = -1;
    if (dbus_message_iter_init(msg, &it) && dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_INT32) {
        dbus_message_iter_get_basic(&it, &parent);
        if (dbus_message_iter_next(&it) && dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_INT32) {
            dbus_message_iter_get_basic(&it, &depth);
        }
    }
    if (parent != 0 && parent != 1 && parent != 2) {
        send_empty_reply(conn, msg);
        return;
    }
    DBusMessage *reply = dbus_message_new_method_return(msg);
    DBusMessageIter out;
    dbus_message_iter_init_append(reply, &out);
    dbus_uint32_t revision = 1u;
    dbus_message_iter_append_basic(&out, DBUS_TYPE_UINT32, &revision);
    DBusMessageIter arr;
    dbus_message_iter_open_container(&out, DBUS_TYPE_ARRAY, "(ia{sv}av)", &arr);
    bool expanded = parent == 0 && depth != 0;
    append_menu_item(&arr, parent, expanded);
    dbus_message_iter_close_container(&out, &arr);
    send_reply(conn, reply);
}

static void handle_menu_group_properties(DBusConnection *conn, DBusMessage *msg) {
    DBusMessageIter it;
    DBusMessage *reply = dbus_message_new_method_return(msg);
    DBusMessageIter out, arr;
    dbus_message_iter_init_append(reply, &out);
    dbus_message_iter_open_container(&out, DBUS_TYPE_ARRAY, "(ia{sv})", &arr);
    if (dbus_message_iter_init(msg, &it) && dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_ARRAY) {
        DBusMessageIter ids;
        dbus_message_iter_recurse(&it, &ids);
        while (dbus_message_iter_get_arg_type(&ids) == DBUS_TYPE_INT32) {
            int32_t id = 0;
            dbus_message_iter_get_basic(&ids, &id);
            DBusMessageIter st, props;
            dbus_message_iter_open_container(&arr, DBUS_TYPE_STRUCT, NULL, &st);
            dbus_message_iter_append_basic(&st, DBUS_TYPE_INT32, &id);
            dbus_message_iter_open_container(&st, DBUS_TYPE_ARRAY, "{sv}", &props);
            append_menu_item_props(&props, id);
            dbus_message_iter_close_container(&st, &props);
            dbus_message_iter_close_container(&arr, &st);
            dbus_message_iter_next(&ids);
        }
    }
    dbus_message_iter_close_container(&out, &arr);
    send_reply(conn, reply);
}

static void handle_menu_get_property(DBusConnection *conn, DBusMessage *msg) {
    DBusMessageIter it;
    int32_t id = 0;
    const char *prop = "";
    if (dbus_message_iter_init(msg, &it)) {
        dbus_message_iter_get_basic(&it, &id);
        if (dbus_message_iter_next(&it) && dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_STRING) {
            dbus_message_iter_get_basic(&it, &prop);
        }
    }
    DBusMessage *reply = dbus_message_new_method_return(msg);
    DBusMessageIter out, v;
    dbus_message_iter_init_append(reply, &out);
    bool is_label = strcmp(prop, "label") == 0 && (id == 1 || id == 2);
    const char *text = id == 1 ? "Show Blood Split" : (id == 2 ? "Quit" : "");
    if (is_label) {
        dbus_message_iter_open_container(&out, DBUS_TYPE_VARIANT, "s", &v);
        dbus_message_iter_append_basic(&v, DBUS_TYPE_STRING, &text);
    } else if (strcmp(prop, "enabled") == 0 || strcmp(prop, "visible") == 0) {
        dbus_message_iter_open_container(&out, DBUS_TYPE_VARIANT, "b", &v);
        dbus_bool_t yes = TRUE;
        dbus_message_iter_append_basic(&v, DBUS_TYPE_BOOLEAN, &yes);
    } else {
        dbus_message_iter_open_container(&out, DBUS_TYPE_VARIANT, "s", &v);
        const char *empty = "";
        dbus_message_iter_append_basic(&v, DBUS_TYPE_STRING, &empty);
    }
    dbus_message_iter_close_container(&out, &v);
    send_reply(conn, reply);
}

static void handle_menu_event(DBusConnection *conn, DBusMessage *msg, HostIcons *st) {
    DBusMessageIter it;
    int32_t id = 0;
    const char *event = "";
    if (dbus_message_iter_init(msg, &it)) {
        dbus_message_iter_get_basic(&it, &id);
        if (dbus_message_iter_next(&it) && dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_STRING) {
            dbus_message_iter_get_basic(&it, &event);
        }
    }
    if (strcmp(event, "clicked") == 0) {
        if (id == 1) show_window_from_tray(st);
        else if (id == 2 && st->host != 0u) blood_ui_post_event(st->host, BSC_EV_QUIT, BSC_QUIT_APP, 0, 0);
    }
    send_empty_reply(conn, msg);
}

static const char *INTROSPECT_SNI =
    "<node>"
    "<interface name='org.kde.StatusNotifierItem'>"
    "<method name='Activate'><arg direction='in' type='i' name='x'/><arg direction='in' type='i' name='y'/></method>"
    "<method name='SecondaryActivate'><arg direction='in' type='i' name='x'/><arg direction='in' type='i' name='y'/></method>"
    "<method name='ContextMenu'><arg direction='in' type='i' name='x'/><arg direction='in' type='i' name='y'/></method>"
    "<method name='Scroll'><arg direction='in' type='i' name='delta'/><arg direction='in' type='s' name='orientation'/></method>"
    "<property name='Category' type='s' access='read'/>"
    "<property name='Id' type='s' access='read'/>"
    "<property name='Title' type='s' access='read'/>"
    "<property name='Status' type='s' access='read'/>"
    "<property name='WindowId' type='i' access='read'/>"
    "<property name='IconThemePath' type='s' access='read'/>"
    "<property name='IconName' type='s' access='read'/>"
    "<property name='IconPixmap' type='a(iiay)' access='read'/>"
    "<property name='OverlayIconName' type='s' access='read'/>"
    "<property name='OverlayIconPixmap' type='a(iiay)' access='read'/>"
    "<property name='AttentionIconName' type='s' access='read'/>"
    "<property name='AttentionIconPixmap' type='a(iiay)' access='read'/>"
    "<property name='AttentionMovieName' type='s' access='read'/>"
    "<property name='ToolTip' type='(sa(iiay)ss)' access='read'/>"
    "<property name='ItemIsMenu' type='b' access='read'/>"
    "<property name='Menu' type='o' access='read'/>"
    "<signal name='NewIcon'/><signal name='NewStatus'><arg type='s'/></signal>"
    "</interface>"
    "<interface name='org.freedesktop.DBus.Introspectable'><method name='Introspect'><arg direction='out' type='s'/></method></interface>"
    "<interface name='org.freedesktop.DBus.Properties'>"
    "<method name='Get'><arg direction='in' type='s'/><arg direction='in' type='s'/><arg direction='out' type='v'/></method>"
    "<method name='GetAll'><arg direction='in' type='s'/><arg direction='out' type='a{sv}'/></method>"
    "</interface>"
    "</node>";

static const char *INTROSPECT_MENU =
    "<node>"
    "<interface name='com.canonical.dbusmenu'>"
    "<method name='GetLayout'><arg direction='in' type='i' name='parentId'/><arg direction='in' type='i' name='recursionDepth'/><arg direction='in' type='as' name='propertyNames'/><arg direction='out' type='u' name='revision'/><arg direction='out' type='a(ia{sv}av)' name='layout'/></method>"
    "<method name='GetGroupProperties'><arg direction='in' type='ai' name='ids'/><arg direction='in' type='as' name='propertyNames'/><arg direction='out' type='a(ia{sv})' name='properties'/></method>"
    "<method name='GetProperty'><arg direction='in' type='i' name='id'/><arg direction='in' type='s' name='name'/><arg direction='out' type='v' name='value'/></method>"
    "<method name='Event'><arg direction='in' type='i' name='id'/><arg direction='in' type='s' name='eventId'/><arg direction='in' type='v' name='data'/><arg direction='in' type='u' name='timestamp'/></method>"
    "<method name='AboutToShow'><arg direction='in' type='i' name='id'/><arg direction='out' type='b' name='needUpdate'/></method>"
    "<method name='AboutToShowGroup'><arg direction='in' type='ai' name='ids'/><arg direction='out' type='ai' name='updatesNeeded'/><arg direction='out' type='ai' name='idErrors'/></method>"
    "<signal name='LayoutUpdated'><arg type='u' name='revision'/><arg type='i' name='parent'/></signal>"
    "</interface>"
    "<interface name='org.freedesktop.DBus.Introspectable'><method name='Introspect'><arg direction='out' type='s'/></method></interface>"
    "<interface name='org.freedesktop.DBus.Properties'>"
    "<method name='Get'><arg direction='in' type='s'/><arg direction='in' type='s'/><arg direction='out' type='v'/></method>"
    "<method name='GetAll'><arg direction='in' type='s'/><arg direction='out' type='a{sv}'/></method>"
    "</interface>"
    "</node>";

static const char *INTROSPECT_ROOT =
    "<node><node name='StatusNotifierItem'/><node name='MenuBar'/></node>";

static void handle_message(DBusConnection *conn, DBusMessage *msg, HostIcons *st) {
    if (dbus_message_get_type(msg) != DBUS_MESSAGE_TYPE_METHOD_CALL) return;
    const char *path = dbus_message_get_path(msg);
    const char *iface = dbus_message_get_interface(msg);
    const char *member = dbus_message_get_member(msg);
    if (!path || !member) return;
    if (!iface) iface = "";
    if (strcmp(path, BSC_SNI_PATH) == 0) {
        if (strcmp(iface, "org.freedesktop.DBus.Properties") == 0) {
            if (strcmp(member, "Get") == 0) handle_properties_get(conn, msg, st);
            else if (strcmp(member, "GetAll") == 0) handle_properties_get_all(conn, msg);
            else send_reply(conn, dbus_message_new_error(msg, DBUS_ERROR_UNKNOWN_METHOD, "unknown method"));
            return;
        }
        if (strcmp(iface, "org.freedesktop.DBus.Introspectable") == 0 && strcmp(member, "Introspect") == 0) {
            DBusMessage *reply = dbus_message_new_method_return(msg);
            const char *xml = INTROSPECT_SNI;
            dbus_message_append_args(reply, DBUS_TYPE_STRING, &xml, DBUS_TYPE_INVALID);
            send_reply(conn, reply);
            return;
        }
        if (strcmp(iface, BSC_SNI_IFACE) == 0) {
            if (strcmp(member, "Activate") == 0 || strcmp(member, "SecondaryActivate") == 0) {
                show_window_from_tray(st);
                send_empty_reply(conn, msg);
                return;
            }
            if (strcmp(member, "ContextMenu") == 0 || strcmp(member, "Scroll") == 0) {
                send_empty_reply(conn, msg);
                return;
            }
        }
        if (strcmp(iface, "org.freedesktop.DBus.Peer") == 0 && strcmp(member, "Ping") == 0) {
            send_empty_reply(conn, msg);
            return;
        }
    }
    if (strcmp(path, BSC_MENU_PATH) == 0) {
        if (strcmp(iface, "org.freedesktop.DBus.Properties") == 0) {
            if (strcmp(member, "Get") == 0) handle_properties_get(conn, msg, st);
            else if (strcmp(member, "GetAll") == 0) handle_properties_get_all(conn, msg);
            else send_reply(conn, dbus_message_new_error(msg, DBUS_ERROR_UNKNOWN_METHOD, "unknown method"));
            return;
        }
        if (strcmp(iface, "org.freedesktop.DBus.Introspectable") == 0 && strcmp(member, "Introspect") == 0) {
            DBusMessage *reply = dbus_message_new_method_return(msg);
            const char *xml = INTROSPECT_MENU;
            dbus_message_append_args(reply, DBUS_TYPE_STRING, &xml, DBUS_TYPE_INVALID);
            send_reply(conn, reply);
            return;
        }
        if (strcmp(iface, BSC_MENU_IFACE) == 0) {
            if (strcmp(member, "GetLayout") == 0) {
                handle_menu_layout(conn, msg);
                return;
            }
            if (strcmp(member, "GetGroupProperties") == 0) {
                handle_menu_group_properties(conn, msg);
                return;
            }
            if (strcmp(member, "GetProperty") == 0) {
                handle_menu_get_property(conn, msg);
                return;
            }
            if (strcmp(member, "Event") == 0) {
                handle_menu_event(conn, msg, st);
                return;
            }
            if (strcmp(member, "AboutToShow") == 0) {
                DBusMessage *reply = dbus_message_new_method_return(msg);
                dbus_bool_t no = FALSE;
                dbus_message_append_args(reply, DBUS_TYPE_BOOLEAN, &no, DBUS_TYPE_INVALID);
                send_reply(conn, reply);
                return;
            }
            if (strcmp(member, "AboutToShowGroup") == 0) {
                DBusMessage *reply = dbus_message_new_method_return(msg);
                DBusMessageIter out, a1, a2;
                dbus_message_iter_init_append(reply, &out);
                dbus_message_iter_open_container(&out, DBUS_TYPE_ARRAY, "i", &a1);
                dbus_message_iter_close_container(&out, &a1);
                dbus_message_iter_open_container(&out, DBUS_TYPE_ARRAY, "i", &a2);
                dbus_message_iter_close_container(&out, &a2);
                send_reply(conn, reply);
                return;
            }
        }
    }
    if (strcmp(path, "/") == 0 && strcmp(iface, "org.freedesktop.DBus.Introspectable") == 0 &&
        strcmp(member, "Introspect") == 0) {
        DBusMessage *reply = dbus_message_new_method_return(msg);
        const char *xml = INTROSPECT_ROOT;
        dbus_message_append_args(reply, DBUS_TYPE_STRING, &xml, DBUS_TYPE_INVALID);
        send_reply(conn, reply);
        return;
    }
    send_reply(conn, dbus_message_new_error(msg, DBUS_ERROR_UNKNOWN_METHOD, "unknown method"));
}

static void emit_new_icon(DBusConnection *conn) {
    DBusMessage *sig = dbus_message_new_signal(BSC_SNI_PATH, BSC_SNI_IFACE, "NewIcon");
    if (sig) {
        dbus_connection_send(conn, sig, NULL);
        dbus_message_unref(sig);
    }
    sig = dbus_message_new_signal(BSC_SNI_PATH, BSC_SNI_IFACE, "NewStatus");
    if (sig) {
        const char *active = "Active";
        dbus_message_append_args(sig, DBUS_TYPE_STRING, &active, DBUS_TYPE_INVALID);
        dbus_connection_send(conn, sig, NULL);
        dbus_message_unref(sig);
    }
    dbus_connection_flush(conn);
}

static bool register_with_watcher(DBusConnection *conn, const char *service) {
    DBusMessage *msg = dbus_message_new_method_call(
        BSC_SNI_WATCHER, "/StatusNotifierWatcher", BSC_SNI_WATCHER, "RegisterStatusNotifierItem");
    if (!msg) return false;
    if (!dbus_message_append_args(msg, DBUS_TYPE_STRING, &service, DBUS_TYPE_INVALID)) {
        dbus_message_unref(msg);
        return false;
    }
    DBusError err;
    dbus_error_init(&err);
    DBusMessage *reply = dbus_connection_send_with_reply_and_block(conn, msg, 1500, &err);
    bool ok = reply != NULL && !dbus_error_is_set(&err);
    if (reply) dbus_message_unref(reply);
    if (dbus_error_is_set(&err)) dbus_error_free(&err);
    dbus_message_unref(msg);
    return ok;
}

static void *tray_thread_main(void *arg) {
    HostIcons *st = (HostIcons *)arg;
    DBusError err;
    dbus_error_init(&err);
    DBusConnection *conn = dbus_bus_get_private(DBUS_BUS_SESSION, &err);
    if (!conn) {
        if (dbus_error_is_set(&err)) dbus_error_free(&err);
        return NULL;
    }
    dbus_connection_set_exit_on_disconnect(conn, FALSE);
    snprintf(st->service, sizeof(st->service), "org.kde.StatusNotifierItem-%ld-1", (long)getpid());
    int owned = dbus_bus_request_name(conn, st->service, DBUS_NAME_FLAG_REPLACE_EXISTING, &err);
    if (dbus_error_is_set(&err)) dbus_error_free(&err);
    if (owned != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER) {
        dbus_connection_close(conn);
        dbus_connection_unref(conn);
        return NULL;
    }
    bool registered = false;
    time_t last_try = 0;
    while (!atomic_load(&st->shutdown)) {
        if (!dbus_connection_read_write(conn, 100)) break;
        DBusMessage *msg = NULL;
        while ((msg = dbus_connection_pop_message(conn)) != NULL) {
            handle_message(conn, msg, st);
            dbus_message_unref(msg);
        }
        if (!registered) {
            time_t now = time(NULL);
            if (now != last_try) {
                last_try = now;
                if (register_with_watcher(conn, st->service)) {
                    registered = true;
                    emit_new_icon(conn);
                }
            }
        }
    }
    dbus_connection_close(conn);
    dbus_connection_unref(conn);
    return NULL;
}

uint64_t bsc_host_icons_init(uint64_t host) {
    HostIcons *st = &g_icons;
    if (st->thread_started) return 1u;
    st->host = host;
    st->xwin = XCB_WINDOW_NONE;
    st->display[0] = '\0';
    atomic_store(&st->want_show, false);
    atomic_store(&st->shutdown, false);
    icon_to_network_bytes(BSC_ICON_32_ARGB, g_icon32, 32);
    icon_to_network_bytes(BSC_ICON_64_ARGB, g_icon64, 64);
    set_x11_icon(st);
    if (pthread_create(&st->thread, NULL, tray_thread_main, st) == 0) {
        st->thread_started = true;
    }
    return st->xwin != XCB_WINDOW_NONE ? 1u : 0u;
}

uint64_t bsc_host_icons_poll(void) {
    if (atomic_exchange(&g_icons.want_show, false)) return 1u;
    return 0u;
}

void bsc_host_icons_shutdown(void) {
    HostIcons *st = &g_icons;
    atomic_store(&st->shutdown, true);
    if (st->thread_started) {
        pthread_join(st->thread, NULL);
        st->thread_started = false;
    }
}
