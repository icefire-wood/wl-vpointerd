#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include "wlr-virtual-pointer-unstable-v1-client-protocol.h"

static struct zwlr_virtual_pointer_manager_v1 *vp_mgr = NULL;

static uint32_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000u + ts.tv_nsec / 1000000u);
}

static void registry_global(void *data, struct wl_registry *reg, uint32_t name,
                            const char *iface, uint32_t ver) {
    (void)data; (void)ver;
    if (strcmp(iface, zwlr_virtual_pointer_manager_v1_interface.name) == 0) {
        vp_mgr = wl_registry_bind(reg, name, &zwlr_virtual_pointer_manager_v1_interface, 1);
    }
}
static void registry_remove(void *data, struct wl_registry *reg, uint32_t name) {
    (void)data; (void)reg; (void)name;
}
static const struct wl_registry_listener reg_listener = { registry_global, registry_remove };

int main(void) {
    const char *runtime_dir = getenv("XDG_RUNTIME_DIR");
    if (!runtime_dir) runtime_dir = "/tmp";
    char fifo_path[256];
    snprintf(fifo_path, sizeof(fifo_path), "%s/wl-vpointer.fifo", runtime_dir);

    struct wl_display *display = wl_display_connect(NULL);
    if (!display) {
        fprintf(stderr, "Failed to connect to Wayland display\n");
        return 1;
    }

    struct wl_registry *registry = wl_display_get_registry(display);
    wl_registry_add_listener(registry, &reg_listener, NULL);
    wl_display_roundtrip(display);

    if (!vp_mgr) {
        fprintf(stderr, "Compositor does not support zwlr_virtual_pointer_manager_v1\n");
        return 1;
    }

    /* 创建唯一常驻虚拟指针实例，整个会话期间不再销毁重建 */
    struct zwlr_virtual_pointer_v1 *vp =
        zwlr_virtual_pointer_manager_v1_create_virtual_pointer(vp_mgr, NULL);
    wl_display_flush(display);

    unlink(fifo_path);
    if (mkfifo(fifo_path, 0600) < 0) {
        perror("mkfifo");
        return 1;
    }

    char line[128];
    while (1) {
        FILE *fp = fopen(fifo_path, "r");
        if (!fp) {
            if (errno == EINTR) continue;
            break;
        }
        while (fgets(line, sizeof(line), fp)) {
            char cmd[16], arg1[32];
            int a = 0, b = 0;
            uint32_t t = now_ms();

            if (sscanf(line, "move %d %d", &a, &b) == 2) {
                zwlr_virtual_pointer_v1_motion(vp, t, wl_fixed_from_int(a), wl_fixed_from_int(b));
                zwlr_virtual_pointer_v1_frame(vp);
            } else if (sscanf(line, "scroll %d %d", &a, &b) == 2) {
                /* a: 垂直滚动 (正上负下 -> Wayland 轴负上正下), b: 水平滚动 */
                if (a != 0) {
                    zwlr_virtual_pointer_v1_axis_source(vp, WL_POINTER_AXIS_SOURCE_WHEEL);
                    zwlr_virtual_pointer_v1_axis_discrete(vp, t, WL_POINTER_AXIS_VERTICAL_SCROLL,
                                                          wl_fixed_from_int(-a * 15), -a);
                }
                if (b != 0) {
                    zwlr_virtual_pointer_v1_axis_source(vp, WL_POINTER_AXIS_SOURCE_WHEEL);
                    zwlr_virtual_pointer_v1_axis_discrete(vp, t, WL_POINTER_AXIS_HORIZONTAL_SCROLL,
                                                          wl_fixed_from_int(b * 15), b);
                }
                zwlr_virtual_pointer_v1_frame(vp);
            } else if (sscanf(line, "%15s %31s", cmd, arg1) == 2 && strcmp(cmd, "click") == 0) {
                uint32_t btn = BTN_LEFT;
                if (strcmp(arg1, "middle") == 0) btn = BTN_MIDDLE;
                else if (strcmp(arg1, "right") == 0) btn = BTN_RIGHT;

                zwlr_virtual_pointer_v1_button(vp, t, btn, WL_POINTER_BUTTON_STATE_PRESSED);
                zwlr_virtual_pointer_v1_frame(vp);
                wl_display_flush(display);

                struct timespec req = { 0, 15000000L }; /* 15ms */
                nanosleep(&req, NULL);

                zwlr_virtual_pointer_v1_button(vp, now_ms(), btn, WL_POINTER_BUTTON_STATE_RELEASED);
                zwlr_virtual_pointer_v1_frame(vp);
            }
            wl_display_flush(display);
        }
        fclose(fp);
    }

    zwlr_virtual_pointer_v1_destroy(vp);
    unlink(fifo_path);
    wl_display_disconnect(display);
    return 0;
}
