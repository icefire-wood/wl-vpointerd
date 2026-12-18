#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include "wlr-virtual-pointer-unstable-v1-client-protocol.h"

#define CONT_SCROLL_PX 8.0
#define CONT_MOVE_STEP 10.0

static struct wl_display *display = NULL;
static struct zwlr_virtual_pointer_manager_v1 *vp_mgr = NULL;
static struct zwlr_virtual_pointer_v1 *vp = NULL;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int cont_mode = 0;
static double cont_x = 0.0;
static double cont_y = 0.0;

static uint32_t now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint32_t)(ts.tv_sec * 1000u + ts.tv_nsec / 1000000u);
}

static uint32_t parse_btn(const char *s) {
	if (strcmp(s, "middle") == 0) return BTN_MIDDLE;
	if (strcmp(s, "right") == 0)  return BTN_RIGHT;
	return BTN_LEFT;
}

static void emit_scroll(double v, double h, uint32_t t) {
	zwlr_virtual_pointer_v1_axis_source(vp, WL_POINTER_AXIS_SOURCE_CONTINUOUS);
	if (v != 0.0) {
		zwlr_virtual_pointer_v1_axis(vp, t, WL_POINTER_AXIS_VERTICAL_SCROLL,
		                             wl_fixed_from_double(-v));
	}
	if (h != 0.0) {
		zwlr_virtual_pointer_v1_axis(vp, t, WL_POINTER_AXIS_HORIZONTAL_SCROLL,
		                             wl_fixed_from_double(h));
	}
	zwlr_virtual_pointer_v1_frame(vp);
}

static void *ticker_thread(void *arg) {
	(void)arg;
	struct timespec tick = { 0, 16666667L };
	while (1) {
		nanosleep(&tick, NULL);
		pthread_mutex_lock(&lock);
		if (cont_mode != 0) {
			uint32_t t = now_ms();
			if (cont_mode == 1) {
				zwlr_virtual_pointer_v1_motion(vp, t,
					wl_fixed_from_double(cont_x), wl_fixed_from_double(cont_y));
				zwlr_virtual_pointer_v1_frame(vp);
			} else if (cont_mode == 2) {
				emit_scroll(cont_x, cont_y, t);
			}
			wl_display_flush(display);
		}
		pthread_mutex_unlock(&lock);
	}
	return NULL;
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

	display = wl_display_connect(NULL);
	if (!display) return 1;

	struct wl_registry *registry = wl_display_get_registry(display);
	wl_registry_add_listener(registry, &reg_listener, NULL);
	wl_display_roundtrip(display);
	if (!vp_mgr) return 1;

	vp = zwlr_virtual_pointer_manager_v1_create_virtual_pointer(vp_mgr, NULL);
	wl_display_flush(display);

	unlink(fifo_path);
	if (mkfifo(fifo_path, 0600) < 0) return 1;

	pthread_t tid;
	pthread_create(&tid, NULL, ticker_thread, NULL);
	pthread_detach(tid);

	char line[128];
	while (1) {
		FILE *fp = fopen(fifo_path, "r");
		if (!fp) {
			if (errno == EINTR) continue;
			break;
		}
		while (fgets(line, sizeof(line), fp)) {
			char cmd[24], arg1[32];
			double a = 0.0, b = 0.0;

			pthread_mutex_lock(&lock);
			uint32_t t = now_ms();

			if (strncmp(line, "stop", 4) == 0) {
				cont_mode = 0;
			} else if (sscanf(line, "burst_scroll %lf %lf", &a, &b) == 2) {
				cont_mode = 0;
				for (int i = 0; i < 40; i++) {
					emit_scroll(a * 2500.0, b * 2500.0, now_ms());
					wl_display_flush(display);
				}
			} else if (sscanf(line, "start_move %lf %lf", &a, &b) == 2) {
				cont_x = a * CONT_MOVE_STEP;
				cont_y = b * CONT_MOVE_STEP;
				cont_mode = 1;
				zwlr_virtual_pointer_v1_motion(vp, t,
					wl_fixed_from_double(cont_x), wl_fixed_from_double(cont_y));
				zwlr_virtual_pointer_v1_frame(vp);
			} else if (sscanf(line, "start_scroll %lf %lf", &a, &b) == 2) {
				cont_x = a * CONT_SCROLL_PX;
				cont_y = b * CONT_SCROLL_PX;
				cont_mode = 2;
				emit_scroll(cont_x, cont_y, t);
			} else if (sscanf(line, "move %lf %lf", &a, &b) == 2) {
				zwlr_virtual_pointer_v1_motion(vp, t,
					wl_fixed_from_double(a), wl_fixed_from_double(b));
				zwlr_virtual_pointer_v1_frame(vp);
			} else if (sscanf(line, "scroll %lf %lf", &a, &b) == 2) {
				emit_scroll(a * CONT_SCROLL_PX, b * CONT_SCROLL_PX, t);
			} else if (sscanf(line, "%23s %31s", cmd, arg1) == 2) {
				uint32_t btn = parse_btn(arg1);
				if (strcmp(cmd, "click") == 0) {
					zwlr_virtual_pointer_v1_button(vp, t, btn, WL_POINTER_BUTTON_STATE_PRESSED);
					zwlr_virtual_pointer_v1_frame(vp);
					wl_display_flush(display);
					pthread_mutex_unlock(&lock);

					struct timespec req = { 0, 15000000L };
					nanosleep(&req, NULL);

					pthread_mutex_lock(&lock);
					zwlr_virtual_pointer_v1_button(vp, now_ms(), btn, WL_POINTER_BUTTON_STATE_RELEASED);
					zwlr_virtual_pointer_v1_frame(vp);
				} else if (strcmp(cmd, "down") == 0) {
					zwlr_virtual_pointer_v1_button(vp, t, btn, WL_POINTER_BUTTON_STATE_PRESSED);
					zwlr_virtual_pointer_v1_frame(vp);
				} else if (strcmp(cmd, "up") == 0) {
					zwlr_virtual_pointer_v1_button(vp, t, btn, WL_POINTER_BUTTON_STATE_RELEASED);
					zwlr_virtual_pointer_v1_frame(vp);
				}
			}
			wl_display_flush(display);
			pthread_mutex_unlock(&lock);
		}
		fclose(fp);
	}

	zwlr_virtual_pointer_v1_destroy(vp);
	unlink(fifo_path);
	wl_display_disconnect(display);
	return 0;
}
