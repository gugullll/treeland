// Copyright (C) 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only
#include "client-connection.h"
#include "server-bridge-api.h"
#include "xdg-toplevel-client.h"
#include "xwayland-keyboard-grab-unstable-v1-client-protocol.h"

extern void grab_test_allow_client(void *);
extern void grab_test_prepare(void *);
extern void grab_test_motion(void *);
extern void grab_test_button(void *);
extern void grab_test_wheel(void *);
extern void grab_test_state(void *);
extern void grab_test_enable(void *);
extern void grab_test_pointer_grab(void *);
extern void grab_test_target_has_keyboard_focus(void *);
extern void grab_test_create_foreign_seat(void *);
extern void grab_test_foreign_state(void *);
extern void grab_test_destroy_foreign_seat(void *);
extern void grab_test_detach(void *);
extern void grab_test_attach(void *);

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "xwayland grab: assertion failed at line %d: %s\n", __LINE__, #condition); \
    return 1; } } while (0)

struct events {
    unsigned enters, motions, presses, releases, axes;
    double x, y;
};
static void enter(void *data, struct wl_pointer *p, uint32_t serial,
                  struct wl_surface *surface, wl_fixed_t x, wl_fixed_t y)
{
    (void)p; (void)serial; (void)surface;
    struct events *e = data;
    e->enters++; e->x = wl_fixed_to_double(x); e->y = wl_fixed_to_double(y);
}
static void leave(void *data, struct wl_pointer *p, uint32_t serial, struct wl_surface *surface)
{ (void)data; (void)p; (void)serial; (void)surface; }
static void motion(void *data, struct wl_pointer *p, uint32_t time, wl_fixed_t x, wl_fixed_t y)
{
    (void)p; (void)time;
    struct events *e = data;
    e->motions++; e->x = wl_fixed_to_double(x); e->y = wl_fixed_to_double(y);
}
static void button(void *data, struct wl_pointer *p, uint32_t serial,
                   uint32_t time, uint32_t code, uint32_t state)
{
    (void)p; (void)serial; (void)time; (void)code;
    struct events *e = data;
    if (state == WL_POINTER_BUTTON_STATE_PRESSED) e->presses++; else e->releases++;
}
static void axis(void *data, struct wl_pointer *p, uint32_t time, uint32_t orientation, wl_fixed_t value)
{ (void)p; (void)time; (void)orientation; (void)value; ((struct events *)data)->axes++; }
static const struct wl_pointer_listener listener = {
    .enter = enter, .leave = leave, .motion = motion, .button = button, .axis = axis,
};

static void frame_done(void *data, struct wl_callback *callback, uint32_t time)
{
    (void)time;
    *(int *)data = 1;
    wl_callback_destroy(callback);
}
static const struct wl_callback_listener frame_listener = { .done = frame_done };

static int wait_rendered_frame(struct client_connection *connection, struct wl_surface *surface)
{
    int done = 0;
    struct wl_callback *callback = wl_surface_frame(surface);
    wl_callback_add_listener(callback, &frame_listener, &done);
    wl_surface_damage(surface, 0, 0, 200, 160);
    wl_surface_commit(surface);
    while (!done) {
        if (wl_display_dispatch(connection->display) < 0)
            return 0;
    }
    return 1;
}

int protocol_test_run(const char *socket_name)
{
    struct client_connection denied, a, b;
    struct xdg_toplevel_client popup = {0}, target = {0};
    struct client_pointer_seat pa = {0}, pb = {0};
    struct events ea = {0}, eb = {0};
    int state = 0, pressed = 1, released = 0;

    fprintf(stderr, "case: protocol hidden from ordinary clients\n");
    CHECK(client_connect(&denied, socket_name));
    CHECK(!client_bind(&denied, "zwp_xwayland_keyboard_grab_manager_v1",
                      &zwp_xwayland_keyboard_grab_manager_v1_interface, 1));
    client_disconnect(&denied);
    CHECK(invoke_on_server_thread(grab_test_allow_client, NULL));

    CHECK(client_connect(&a, socket_name) && client_connect(&b, socket_name));
    CHECK(client_bind_pointer_seat(&a, 1, &pa) && client_bind_pointer_seat(&b, 1, &pb));
    wl_pointer_add_listener(pa.pointer, &listener, &ea);
    wl_pointer_add_listener(pb.pointer, &listener, &eb);
    CHECK(xdg_toplevel_client_create_with_solid_buffer(&a, &popup, 200, 160, 0xffeeeeee));
    CHECK(xdg_toplevel_client_create_with_solid_buffer(&b, &target, 200, 160, 0xffdddddd));
    CHECK(invoke_on_server_thread(grab_test_prepare, &state) && state);
    CHECK(wl_display_roundtrip(a.display) >= 0 && wl_display_roundtrip(b.display) >= 0);
    memset(&ea, 0, sizeof(ea));
    memset(&eb, 0, sizeof(eb));
    struct zwp_xwayland_keyboard_grab_manager_v1 *manager = client_bind(&a,
        "zwp_xwayland_keyboard_grab_manager_v1", &zwp_xwayland_keyboard_grab_manager_v1_interface, 1);
    CHECK(manager);

    fprintf(stderr, "case: grab on a foreign seat does not take its focus or consume primary-seat input\n");
    CHECK(invoke_on_server_thread(grab_test_create_foreign_seat, NULL));
    CHECK(wl_display_roundtrip(a.display) >= 0);
    struct wl_seat *foreign_seat = client_bind_last(&a, "wl_seat", &wl_seat_interface, 1);
    CHECK(foreign_seat);
    struct zwp_xwayland_keyboard_grab_v1 *foreign_grab =
        zwp_xwayland_keyboard_grab_manager_v1_grab_keyboard(manager, popup.surface, foreign_seat);
    CHECK(wl_display_roundtrip(a.display) >= 0);
    CHECK(invoke_on_server_thread(grab_test_foreign_state, &state) && state);
    CHECK(invoke_on_server_thread(grab_test_motion, NULL));
    CHECK(invoke_on_server_thread(grab_test_button, &pressed));
    CHECK(invoke_on_server_thread(grab_test_button, &released));
    CHECK(wl_display_roundtrip(b.display) >= 0);
    CHECK(eb.presses == 1 && eb.releases == 1 && !ea.presses);
    zwp_xwayland_keyboard_grab_v1_destroy(foreign_grab);
    wl_seat_destroy(foreign_seat);
    CHECK(wl_display_roundtrip(a.display) >= 0);
    CHECK(invoke_on_server_thread(grab_test_destroy_foreign_seat, NULL));

    int disabled = 0, enabled = 1;
    fprintf(stderr, "case: native pointer grab prevents keyboard takeover until normal input resumes\n");
    CHECK(invoke_on_server_thread(grab_test_pointer_grab, &enabled));
    struct zwp_xwayland_keyboard_grab_v1 *blocked_grab =
        zwp_xwayland_keyboard_grab_manager_v1_grab_keyboard(manager, popup.surface, pa.seat);
    CHECK(wl_display_roundtrip(a.display) >= 0);
    CHECK(invoke_on_server_thread(grab_test_state, &state) && state == -1);
    CHECK(invoke_on_server_thread(grab_test_target_has_keyboard_focus, &state) && state);
    CHECK(invoke_on_server_thread(grab_test_pointer_grab, &disabled));
    CHECK(invoke_on_server_thread(grab_test_motion, NULL));
    CHECK(wl_display_roundtrip(a.display) >= 0);
    CHECK(invoke_on_server_thread(grab_test_state, &state) && state == 1);
    zwp_xwayland_keyboard_grab_v1_destroy(blocked_grab);
    CHECK(wl_display_roundtrip(a.display) >= 0);
    CHECK(invoke_on_server_thread(grab_test_target_has_keyboard_focus, &state) && state);

    fprintf(stderr, "case: disabled controller ignores requests and resumes on enable\n");
    CHECK(invoke_on_server_thread(grab_test_enable, &disabled));
    struct zwp_xwayland_keyboard_grab_v1 *grab =
        zwp_xwayland_keyboard_grab_manager_v1_grab_keyboard(manager, popup.surface, pa.seat);
    CHECK(wl_display_roundtrip(a.display) >= 0);
    CHECK(invoke_on_server_thread(grab_test_state, &state) && state == -1);
    CHECK(invoke_on_server_thread(grab_test_motion, NULL));
    CHECK(invoke_on_server_thread(grab_test_button, &pressed));
    CHECK(invoke_on_server_thread(grab_test_button, &released));
    CHECK(wl_display_roundtrip(b.display) >= 0);
    CHECK(eb.presses == 2 && eb.releases == 2 && !ea.presses);
    CHECK(invoke_on_server_thread(grab_test_enable, &enabled));
    CHECK(wl_display_roundtrip(a.display) >= 0 && wl_display_roundtrip(b.display) >= 0);
    memset(&ea, 0, sizeof(ea));
    memset(&eb, 0, sizeof(eb));

    fprintf(stderr, "case: outside motion, buttons and wheel reach grab client only\n");
    CHECK(wl_display_roundtrip(a.display) >= 0);
    CHECK(invoke_on_server_thread(grab_test_state, &state) && state == 1);
    CHECK(invoke_on_server_thread(grab_test_motion, NULL));
    CHECK(invoke_on_server_thread(grab_test_motion, NULL));
    CHECK(wait_rendered_frame(&b, target.surface));
    CHECK(invoke_on_server_thread(grab_test_motion, NULL));
    CHECK(wait_rendered_frame(&b, target.surface));
    CHECK(invoke_on_server_thread(grab_test_button, &pressed));
    CHECK(invoke_on_server_thread(grab_test_button, &released));
    CHECK(invoke_on_server_thread(grab_test_wheel, NULL));
    CHECK(wl_display_roundtrip(a.display) >= 0 && wl_display_roundtrip(b.display) >= 0);
    fprintf(stderr, "grab events: a=%u/%u/%u/%u/%u pos=%g,%g b=%u/%u/%u/%u/%u\n",
            ea.enters, ea.motions, ea.presses, ea.releases, ea.axes, ea.x, ea.y,
            eb.enters, eb.motions, eb.presses, eb.releases, eb.axes);
    CHECK(ea.enters && ea.motions && ea.presses == 1 && ea.releases == 1 && ea.axes == 1);
    CHECK(ea.x > 200); // Real surface-local position outside the 200px window.
    CHECK(!eb.enters && !eb.motions && !eb.presses && !eb.axes);

    fprintf(stderr, "case: destroying grab restores normal hover and clicking\n");
    zwp_xwayland_keyboard_grab_v1_destroy(grab);
    CHECK(wl_display_roundtrip(a.display) >= 0);
    CHECK(invoke_on_server_thread(grab_test_state, &state) && !state);
    CHECK(invoke_on_server_thread(grab_test_motion, NULL));
    CHECK(invoke_on_server_thread(grab_test_button, &pressed));
    CHECK(invoke_on_server_thread(grab_test_button, &released));
    CHECK(wl_display_roundtrip(b.display) >= 0);
    CHECK(eb.enters && eb.presses == 1 && eb.releases == 1);

    fprintf(stderr, "case: unmapping surface retires grab before release\n");
    grab = zwp_xwayland_keyboard_grab_manager_v1_grab_keyboard(manager, popup.surface, pa.seat);
    CHECK(wl_display_roundtrip(a.display) >= 0);
    CHECK(invoke_on_server_thread(grab_test_button, &pressed));
    CHECK(wl_display_roundtrip(a.display) >= 0);
    wl_surface_attach(popup.surface, NULL, 0, 0);
    wl_surface_commit(popup.surface);
    CHECK(wl_display_roundtrip(a.display) >= 0);
    CHECK(invoke_on_server_thread(grab_test_state, &state) && !state);
    CHECK(invoke_on_server_thread(grab_test_motion, NULL));
    CHECK(invoke_on_server_thread(grab_test_button, &released));
    CHECK(wl_display_roundtrip(b.display) >= 0);
    CHECK(eb.releases == 1); // The dismissal release must not leak to b.
    zwp_xwayland_keyboard_grab_v1_destroy(grab);

    fprintf(stderr, "case: detached manager leaves live resources inert and can be recreated\n");
    grab = zwp_xwayland_keyboard_grab_manager_v1_grab_keyboard(manager, popup.surface, pa.seat);
    CHECK(wl_display_roundtrip(a.display) >= 0);
    CHECK(invoke_on_server_thread(grab_test_detach, &state) && state);
    zwp_xwayland_keyboard_grab_v1_destroy(grab);
    grab = zwp_xwayland_keyboard_grab_manager_v1_grab_keyboard(manager, popup.surface, pa.seat);
    zwp_xwayland_keyboard_grab_v1_destroy(grab);
    zwp_xwayland_keyboard_grab_manager_v1_destroy(manager);
    CHECK(wl_display_roundtrip(a.display) >= 0);
    CHECK(invoke_on_server_thread(grab_test_attach, NULL));
    struct client_connection fresh;
    CHECK(client_connect(&fresh, socket_name));
    manager = client_bind(&fresh, "zwp_xwayland_keyboard_grab_manager_v1",
                          &zwp_xwayland_keyboard_grab_manager_v1_interface, 1);
    CHECK(manager);
    zwp_xwayland_keyboard_grab_manager_v1_destroy(manager);
    CHECK(wl_display_roundtrip(fresh.display) >= 0);
    client_disconnect(&fresh);
    xdg_toplevel_client_destroy(&popup);
    xdg_toplevel_client_destroy(&target);
    client_pointer_seat_destroy(&pa);
    client_pointer_seat_destroy(&pb);
    client_disconnect(&a);
    client_disconnect(&b);
    return 0;
}
