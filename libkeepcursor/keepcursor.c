#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-util.h>

struct wl_proxy;
struct wl_display;

#define WL_CLOSURE_MAX_ARGS 20
#define WL_MARSHAL_FLAG_DESTROY (1u << 0)

#define KC_WL_DISPLAY_GET_REGISTRY 1u
#define KC_WL_REGISTRY_BIND 0u
#define KC_WL_COMPOSITOR_CREATE_SURFACE 0u
#define KC_WL_SHM_CREATE_POOL 0u
#define KC_WL_SHM_POOL_CREATE_BUFFER 0u
#define KC_WL_SHM_POOL_DESTROY 1u
#define KC_WL_SURFACE_DESTROY 0u
#define KC_WL_SURFACE_ATTACH 1u
#define KC_WL_SURFACE_DAMAGE 2u
#define KC_WL_SURFACE_COMMIT 6u
#define KC_WL_SEAT_GET_POINTER 0u
#define KC_WL_POINTER_SET_CURSOR 0u
#define KC_WL_POINTER_RELEASE 1u
#define KC_WP_CURSOR_SHAPE_MGR_GET_POINTER 1u
#define KC_WP_CURSOR_SHAPE_SET_SHAPE 1u
#define KC_ZWP_POINTER_CONSTRAINTS_LOCK_POINTER 1u
#define KC_ZWP_POINTER_CONSTRAINTS_CONFINE_POINTER 2u
#define KC_ZWP_LOCKED_POINTER_DESTROY 0u
#define KC_ZWP_CONFINED_POINTER_DESTROY 0u
#define KC_WL_SHM_FORMAT_ARGB8888 0u

#define CURSOR_W 4
#define CURSOR_H 4
#define CURSOR_STRIDE (CURSOR_W * 4)
#define CURSOR_SIZE (CURSOR_STRIDE * CURSOR_H)

typedef struct wl_proxy *(*marshal_array_flags_fn_t)(
    struct wl_proxy *proxy,
    uint32_t opcode,
    const struct wl_interface *interface,
    uint32_t version,
    uint32_t flags,
    union wl_argument *args);
typedef uint32_t (*proxy_get_version_fn_t)(struct wl_proxy *proxy);
typedef void (*proxy_destroy_fn_t)(struct wl_proxy *proxy);
typedef void (*display_disconnect_fn_t)(struct wl_display *display);

static int g_syms_ready = 0;
static marshal_array_flags_fn_t real_marshal_array_flags = NULL;
static proxy_get_version_fn_t real_proxy_get_version = NULL;
static proxy_destroy_fn_t real_proxy_destroy = NULL;
static display_disconnect_fn_t real_display_disconnect = NULL;

static const struct wl_interface *p_wl_surface_interface = NULL;
static const struct wl_interface *p_wl_shm_pool_interface = NULL;
static const struct wl_interface *p_wl_buffer_interface = NULL;

#define KC_MAX_DISPLAYS 16
#define KC_MAX_PER_DPY 8

struct kc_display {
    int in_use;
    struct wl_display *dpy; /* NULL only for fallback slot when get_registry was never seen */
    struct wl_proxy *registries[KC_MAX_PER_DPY];
    struct wl_proxy *seats[KC_MAX_PER_DPY];
    struct wl_proxy *pointers[KC_MAX_PER_DPY];
    struct wl_proxy *shape_devs[KC_MAX_PER_DPY];
    struct wl_proxy *compositor;
    struct wl_proxy *shm;
    struct wl_proxy *blank_surface;
    struct wl_proxy *blank_buffer;
    struct wl_proxy *last_pointer;
    uint32_t last_cursor_serial;
    struct wl_proxy *active_cursor_surface;
};

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_log_lock = PTHREAD_MUTEX_INITIALIZER;
static struct kc_display g_displays[KC_MAX_DISPLAYS];
static int g_debug = 0;
static int g_log_count = 0;
static int g_log_fd = -1;
static int g_pid = 0;
static char g_comm[32] = "";

enum kc_proxy_slot_field {
    KC_FIELD_REGISTRY = 0,
    KC_FIELD_SEAT,
    KC_FIELD_POINTER,
    KC_FIELD_SHAPE_DEV
};

static struct wl_proxy **kc_get_proxy_array(struct kc_display *d, enum kc_proxy_slot_field field) {
    switch (field) {
    case KC_FIELD_REGISTRY: return d->registries;
    case KC_FIELD_SEAT: return d->seats;
    case KC_FIELD_POINTER: return d->pointers;
    case KC_FIELD_SHAPE_DEV: return d->shape_devs;
    }
    return d->registries;
}

static void kc_array_add(struct wl_proxy **arr, struct wl_proxy *p) {
    if (!p)
        return;
    int free_idx = -1;
    for (int i = 0; i < KC_MAX_PER_DPY; i++) {
        if (arr[i] == p)
            return;
        if (arr[i] == NULL && free_idx < 0)
            free_idx = i;
    }
    if (free_idx >= 0)
        arr[free_idx] = p;
}

static int kc_array_contains(struct wl_proxy *const *arr, const struct wl_proxy *p) {
    if (!p)
        return 0;
    for (int i = 0; i < KC_MAX_PER_DPY; i++) {
        if (arr[i] == p)
            return 1;
    }
    return 0;
}

static void kc_array_remove(struct wl_proxy **arr, const struct wl_proxy *p) {
    if (!p)
        return;
    for (int i = 0; i < KC_MAX_PER_DPY; i++) {
        if (arr[i] == p)
            arr[i] = NULL;
    }
}

static struct kc_display *kc_find_or_alloc_display_locked(struct wl_display *dpy) {
    for (int i = 0; i < KC_MAX_DISPLAYS; i++) {
        if (g_displays[i].in_use && g_displays[i].dpy == dpy)
            return &g_displays[i];
    }
    for (int i = 0; i < KC_MAX_DISPLAYS; i++) {
        if (!g_displays[i].in_use) {
            memset(&g_displays[i], 0, sizeof(g_displays[i]));
            g_displays[i].in_use = 1;
            g_displays[i].dpy = dpy;
            return &g_displays[i];
        }
    }
    return NULL;
}

static struct kc_display *kc_find_display_by_field_locked(enum kc_proxy_slot_field field,
                                                          const struct wl_proxy *p) {
    if (!p)
        return NULL;
    for (int i = 0; i < KC_MAX_DISPLAYS; i++) {
        if (g_displays[i].in_use && kc_array_contains(kc_get_proxy_array(&g_displays[i], field), p))
            return &g_displays[i];
    }
    return NULL;
}

static struct kc_display *kc_find_display_by_active_surface_locked(const struct wl_proxy *surf) {
    if (!surf)
        return NULL;
    for (int i = 0; i < KC_MAX_DISPLAYS; i++) {
        if (g_displays[i].in_use && g_displays[i].active_cursor_surface == surf)
            return &g_displays[i];
    }
    return NULL;
}

static struct kc_display *kc_find_fallback_display_locked(void) {
    for (int i = 0; i < KC_MAX_DISPLAYS; i++) {
        if (g_displays[i].in_use && g_displays[i].compositor && g_displays[i].shm)
            return &g_displays[i];
    }
    return kc_find_or_alloc_display_locked(NULL);
}

static void kc_forget_proxy_locked(struct wl_proxy *proxy) {
    if (!proxy)
        return;
    for (int i = 0; i < KC_MAX_DISPLAYS; i++) {
        struct kc_display *d = &g_displays[i];
        if (!d->in_use)
            continue;
        kc_array_remove(d->registries, proxy);
        kc_array_remove(d->seats, proxy);
        kc_array_remove(d->pointers, proxy);
        kc_array_remove(d->shape_devs, proxy);
        if (d->last_pointer == proxy) {
            d->last_pointer = NULL;
            d->active_cursor_surface = NULL;
        }
        if (d->active_cursor_surface == proxy) {
            d->active_cursor_surface = NULL;
        }
        if (d->compositor == proxy) {
            d->compositor = NULL;
            d->blank_surface = NULL;
            d->blank_buffer = NULL;
        } else if (d->shm == proxy) {
            d->shm = NULL;
            d->blank_surface = NULL;
            d->blank_buffer = NULL;
        }
    }
}

static void kc_init_proc_info(void) {
    g_pid = (int)getpid();
    int fd = open("/proc/self/comm", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        ssize_t n = read(fd, g_comm, sizeof(g_comm) - 1);
        close(fd);
        if (n > 0) {
            g_comm[n] = '\0';
            for (ssize_t i = 0; i < n; i++) {
                if (g_comm[i] == '\n' || g_comm[i] == '\r') {
                    g_comm[i] = '\0';
                    break;
                }
            }
            if (g_comm[0] != '\0')
                return;
        }
    }
    snprintf(g_comm, sizeof(g_comm), "?");
}

__attribute__((format(printf, 1, 2)))
static void kc_log(const char *fmt, ...) {
    if (!g_debug)
        return;
    if (__atomic_fetch_add(&g_log_count, 1, __ATOMIC_RELAXED) >= 200)
        return;

    pthread_mutex_lock(&g_log_lock);
    if (g_pid == 0)
        kc_init_proc_info();
    if (g_log_fd < 0) {
        char log_path[64];
        snprintf(log_path, sizeof(log_path), "/tmp/keepcursor-%lu.log", (unsigned long)getuid());
        g_log_fd = open(log_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | O_NOFOLLOW, 0600);
    }

    char line[512];
    int pos = snprintf(line, sizeof(line), "[keepcursor pid=%d comm=%s] ", g_pid, g_comm);
    if (pos < 0)
        pos = 0;
    if (pos < (int)sizeof(line) - 1) {
        va_list ap;
        va_start(ap, fmt);
        int n = vsnprintf(line + pos, sizeof(line) - (size_t)pos - 1, fmt, ap);
        va_end(ap);
        if (n > 0) {
            pos += n;
        }
    }
    if (pos >= (int)sizeof(line))
        pos = (int)sizeof(line) - 1;
    line[pos++] = '\n';

    ssize_t w1 = write(STDERR_FILENO, line, (size_t)pos);
    (void)w1;
    if (g_log_fd >= 0) {
        ssize_t w2 = write(g_log_fd, line, (size_t)pos);
        (void)w2;
    }
    pthread_mutex_unlock(&g_log_lock);
}

static void *resolve_sym_with_fallback(void *primary, void *fallback, const char *name) {
    if (primary) {
        void *sym = dlsym(primary, name);
        if (sym)
            return sym;
    }
    return dlsym(fallback, name);
}

static void ensure_wayland_syms(void) {
    if (__atomic_load_n(&g_syms_ready, __ATOMIC_ACQUIRE))
        return;

    pthread_mutex_lock(&g_lock);
    if (!g_syms_ready) {
        const char *dbg = getenv("KEEPCURSOR_DEBUG");
        if (dbg && dbg[0] && dbg[0] != '0')
            g_debug = 1;

        /* Wine opens winewayland.so with RTLD_LOCAL, so libwayland-client.so.0
         * is outside RTLD_NEXT/RTLD_DEFAULT; RTLD_NOLOAD fetches its handle
         * without loading Wayland into non-Wayland processes. */
        void *wl = dlopen("libwayland-client.so.0", RTLD_LAZY | RTLD_NOLOAD);

        if (!real_marshal_array_flags) {
            real_marshal_array_flags = (marshal_array_flags_fn_t)resolve_sym_with_fallback(
                wl, RTLD_NEXT, "wl_proxy_marshal_array_flags");
        }
        if (!real_proxy_get_version) {
            real_proxy_get_version = (proxy_get_version_fn_t)resolve_sym_with_fallback(
                wl, RTLD_NEXT, "wl_proxy_get_version");
        }
        if (!real_proxy_destroy) {
            real_proxy_destroy = (proxy_destroy_fn_t)resolve_sym_with_fallback(
                wl, RTLD_NEXT, "wl_proxy_destroy");
        }
        if (!real_display_disconnect) {
            real_display_disconnect = (display_disconnect_fn_t)resolve_sym_with_fallback(
                wl, RTLD_NEXT, "wl_display_disconnect");
        }

        if (!p_wl_surface_interface) {
            p_wl_surface_interface = (const struct wl_interface *)resolve_sym_with_fallback(
                wl, RTLD_DEFAULT, "wl_surface_interface");
        }
        if (!p_wl_shm_pool_interface) {
            p_wl_shm_pool_interface = (const struct wl_interface *)resolve_sym_with_fallback(
                wl, RTLD_DEFAULT, "wl_shm_pool_interface");
        }
        if (!p_wl_buffer_interface) {
            p_wl_buffer_interface = (const struct wl_interface *)resolve_sym_with_fallback(
                wl, RTLD_DEFAULT, "wl_buffer_interface");
        }

        if (real_marshal_array_flags) {
            __atomic_store_n(&g_syms_ready, 1, __ATOMIC_RELEASE);
            kc_log("resolved Wayland symbols via %s (marshal=%p ifaces=%p/%p/%p)",
                   wl ? "RTLD_NOLOAD" : "RTLD_NEXT",
                   (void *)real_marshal_array_flags,
                   (const void *)p_wl_surface_interface,
                   (const void *)p_wl_shm_pool_interface,
                   (const void *)p_wl_buffer_interface);
        } else {
            kc_log("Wayland symbols not available yet (%s)",
                   wl ? "RTLD_NOLOAD" : "RTLD_NEXT");
        }
    }
    pthread_mutex_unlock(&g_lock);
}

__attribute__((constructor))
static void keepcursor_init(void) {
    const char *dbg = getenv("KEEPCURSOR_DEBUG");
    if (dbg && dbg[0] && dbg[0] != '0')
        g_debug = 1;
    pthread_mutex_lock(&g_log_lock);
    if (g_pid == 0)
        kc_init_proc_info();
    pthread_mutex_unlock(&g_log_lock);
}

static void unpack_wl_args(const char *sig, union wl_argument *args, va_list ap) {
    memset(args, 0, sizeof(union wl_argument) * WL_CLOSURE_MAX_ARGS);
    if (!sig)
        return;

    int idx = 0;
    for (const char *p = sig; *p && idx < WL_CLOSURE_MAX_ARGS; p++) {
        switch (*p) {
        case '0': case '1': case '2': case '3': case '4':
        case '5': case '6': case '7': case '8': case '9':
        case '?':
            break;
        case 'i':
            args[idx++].i = va_arg(ap, int32_t);
            break;
        case 'u':
            args[idx++].u = va_arg(ap, uint32_t);
            break;
        case 'f':
            args[idx++].f = va_arg(ap, wl_fixed_t);
            break;
        case 's':
            args[idx++].s = va_arg(ap, const char *);
            break;
        case 'o':
            args[idx++].o = va_arg(ap, struct wl_object *);
            break;
        case 'n':
            args[idx++].o = va_arg(ap, struct wl_object *);
            break;
        case 'a':
            args[idx++].a = va_arg(ap, struct wl_array *);
            break;
        case 'h':
            args[idx++].h = va_arg(ap, int32_t);
            break;
        default:
            break;
        }
    }
}

static void ensure_blank_surface_locked(struct kc_display *d) {
    if (!d || d->blank_surface)
        return;
    if (!d->compositor || !d->shm) {
        kc_log("ensure_blank_surface_locked(dpy=%p) failed: missing globals comp=%p shm=%p",
               (void *)d->dpy, (void *)d->compositor, (void *)d->shm);
        return;
    }
    if (!real_marshal_array_flags || !real_proxy_get_version) {
        kc_log("ensure_blank_surface_locked(dpy=%p) failed: missing wayland syms",
               (void *)d->dpy);
        return;
    }
    if (!p_wl_surface_interface || !p_wl_shm_pool_interface || !p_wl_buffer_interface) {
        kc_log("ensure_blank_surface_locked(dpy=%p) failed: missing interfaces %p/%p/%p",
               (void *)d->dpy,
               (const void *)p_wl_surface_interface,
               (const void *)p_wl_shm_pool_interface,
               (const void *)p_wl_buffer_interface);
        return;
    }

    int fd = memfd_create("keepcursor", MFD_CLOEXEC);
    if (fd < 0) {
        kc_log("ensure_blank_surface_locked(dpy=%p) failed: memfd_create < 0", (void *)d->dpy);
        return;
    }

    if (ftruncate(fd, CURSOR_SIZE) != 0) {
        kc_log("ensure_blank_surface_locked(dpy=%p) failed: ftruncate != 0", (void *)d->dpy);
        close(fd);
        return;
    }

    union wl_argument pool_args[3];
    memset(pool_args, 0, sizeof(pool_args));
    pool_args[0].o = NULL;
    pool_args[1].h = fd;
    pool_args[2].i = CURSOR_SIZE;

    struct wl_proxy *pool = real_marshal_array_flags(
        d->shm,
        KC_WL_SHM_CREATE_POOL,
        p_wl_shm_pool_interface,
        real_proxy_get_version(d->shm),
        0,
        pool_args);
    close(fd);
    if (!pool) {
        kc_log("ensure_blank_surface_locked(dpy=%p) failed: wl_shm.create_pool returned NULL",
               (void *)d->dpy);
        return;
    }

    union wl_argument buf_args[6];
    memset(buf_args, 0, sizeof(buf_args));
    buf_args[0].o = NULL;
    buf_args[1].i = 0;
    buf_args[2].i = CURSOR_W;
    buf_args[3].i = CURSOR_H;
    buf_args[4].i = CURSOR_STRIDE;
    buf_args[5].u = KC_WL_SHM_FORMAT_ARGB8888;

    struct wl_proxy *buf = real_marshal_array_flags(
        pool,
        KC_WL_SHM_POOL_CREATE_BUFFER,
        p_wl_buffer_interface,
        real_proxy_get_version(pool),
        0,
        buf_args);

    union wl_argument empty_args[1];
    memset(empty_args, 0, sizeof(empty_args));
    real_marshal_array_flags(
        pool,
        KC_WL_SHM_POOL_DESTROY,
        NULL,
        real_proxy_get_version(pool),
        WL_MARSHAL_FLAG_DESTROY,
        empty_args);

    if (!buf) {
        kc_log("ensure_blank_surface_locked(dpy=%p) failed: wl_shm_pool.create_buffer returned NULL",
               (void *)d->dpy);
        return;
    }

    union wl_argument surf_args[1];
    memset(surf_args, 0, sizeof(surf_args));
    surf_args[0].o = NULL;
    struct wl_proxy *surf = real_marshal_array_flags(
        d->compositor,
        KC_WL_COMPOSITOR_CREATE_SURFACE,
        p_wl_surface_interface,
        real_proxy_get_version(d->compositor),
        0,
        surf_args);
    if (!surf) {
        kc_log("ensure_blank_surface_locked(dpy=%p) failed: wl_compositor.create_surface returned NULL",
               (void *)d->dpy);
        if (real_proxy_destroy)
            real_proxy_destroy(buf);
        return;
    }

    union wl_argument attach_args[3];
    memset(attach_args, 0, sizeof(attach_args));
    attach_args[0].o = (struct wl_object *)buf;
    attach_args[1].i = 0;
    attach_args[2].i = 0;
    real_marshal_array_flags(
        surf,
        KC_WL_SURFACE_ATTACH,
        NULL,
        real_proxy_get_version(surf),
        0,
        attach_args);

    union wl_argument dmg_args[4];
    memset(dmg_args, 0, sizeof(dmg_args));
    dmg_args[0].i = 0;
    dmg_args[1].i = 0;
    dmg_args[2].i = CURSOR_W;
    dmg_args[3].i = CURSOR_H;
    real_marshal_array_flags(
        surf,
        KC_WL_SURFACE_DAMAGE,
        NULL,
        real_proxy_get_version(surf),
        0,
        dmg_args);

    real_marshal_array_flags(
        surf,
        KC_WL_SURFACE_COMMIT,
        NULL,
        real_proxy_get_version(surf),
        0,
        empty_args);

    d->blank_surface = surf;
    d->blank_buffer = buf;

    kc_log("created %dx%d transparent cursor dpy=%p surface=%p buffer=%p",
           CURSOR_W,
           CURSOR_H,
           (void *)d->dpy,
           (void *)surf,
           (void *)buf);
}

struct wl_proxy *wl_proxy_marshal_flags(struct wl_proxy *proxy,
                                        uint32_t opcode,
                                        const struct wl_interface *interface,
                                        uint32_t version,
                                        uint32_t flags,
                                        ...) {
    ensure_wayland_syms();
    if (!real_marshal_array_flags)
        return NULL;

    const struct wl_interface *proxy_iface = NULL;
    const char *sig = NULL;
    if (proxy) {
        /* libwayland-client has no public wl_proxy_get_interface(); wl_object
         * (whose first field is const struct wl_interface *) is the first member
         * of struct wl_proxy. */
        proxy_iface = *(const struct wl_interface *const *)proxy;
        if (proxy_iface && opcode < (uint32_t)proxy_iface->method_count && proxy_iface->methods) {
            sig = proxy_iface->methods[opcode].signature;
        }
    }

    union wl_argument args[WL_CLOSURE_MAX_ARGS];
    va_list ap;
    va_start(ap, flags);
    unpack_wl_args(sig, args, ap);
    va_end(ap);

    const char *iface_name = (proxy_iface && proxy_iface->name) ? proxy_iface->name : NULL;
    if (iface_name) {
        if (strcmp(iface_name, "wl_pointer") == 0) {
            if (opcode == KC_WL_POINTER_SET_CURSOR) {
                struct wl_proxy *surf = NULL;
                struct wl_display *dpy_ptr = NULL;

                pthread_mutex_lock(&g_lock);
                struct kc_display *d = kc_find_display_by_field_locked(KC_FIELD_POINTER, proxy);
                if (!d)
                    d = kc_find_fallback_display_locked();
                if (d) {
                    kc_array_add(d->pointers, proxy);
                    d->last_pointer = proxy;
                    d->last_cursor_serial = args[0].u;
                    dpy_ptr = d->dpy;
                    if (args[1].o == NULL) {
                        ensure_blank_surface_locked(d);
                        surf = d->blank_surface;
                        d->active_cursor_surface = NULL;
                    } else {
                        d->active_cursor_surface =
                            ((struct wl_proxy *)args[1].o == d->blank_surface)
                                ? NULL
                                : (struct wl_proxy *)args[1].o;
                    }
                }
                pthread_mutex_unlock(&g_lock);

                if (args[1].o == NULL) {
                    if (surf) {
                        args[1].o = (struct wl_object *)surf;
                        args[2].i = 0;
                        args[3].i = 0;
                        kc_log("wl_pointer.set_cursor(NULL) dpy=%p serial=%u -> replaced with blank=%p",
                               (void *)dpy_ptr, args[0].u, (void *)surf);
                    } else {
                        kc_log("wl_pointer.set_cursor(NULL) dpy=%p serial=%u -> FAILED (blank surface unavailable)",
                               (void *)dpy_ptr, args[0].u);
                    }
                } else {
                    kc_log("wl_pointer.set_cursor(surface=%p) dpy=%p serial=%u hot=(%d,%d)",
                           (void *)args[1].o, (void *)dpy_ptr, args[0].u, args[2].i, args[3].i);
                }
            } else if (opcode == KC_WL_POINTER_RELEASE) {
                pthread_mutex_lock(&g_lock);
                struct kc_display *d = kc_find_display_by_field_locked(KC_FIELD_POINTER, proxy);
                if (d) {
                    kc_array_remove(d->pointers, proxy);
                    if (d->last_pointer == proxy) {
                        d->last_pointer = NULL;
                        d->active_cursor_surface = NULL;
                    }
                }
                pthread_mutex_unlock(&g_lock);
                kc_log("wl_pointer.release(%p)", (void *)proxy);
            }
        } else if (strcmp(iface_name, "wp_cursor_shape_device_v1") == 0 &&
                   opcode == KC_WP_CURSOR_SHAPE_SET_SHAPE) {
            pthread_mutex_lock(&g_lock);
            struct kc_display *d = kc_find_display_by_field_locked(KC_FIELD_SHAPE_DEV, proxy);
            if (d) {
                d->active_cursor_surface = NULL;
            } else {
                for (int i = 0; i < KC_MAX_DISPLAYS; i++) {
                    if (g_displays[i].in_use)
                        g_displays[i].active_cursor_surface = NULL;
                }
            }
            pthread_mutex_unlock(&g_lock);
            kc_log("wp_cursor_shape_device_v1.set_shape serial=%u shape=%u",
                   args[0].u, args[1].u);
        } else if (strcmp(iface_name, "wl_surface") == 0 &&
                   (opcode == KC_WL_SURFACE_DESTROY ||
                    (opcode == KC_WL_SURFACE_ATTACH && args[0].o == NULL))) {
            struct wl_proxy *ptr = NULL;
            uint32_t serial = 0;
            struct wl_proxy *surf = NULL;
            struct wl_display *dpy_ptr = NULL;
            int was_active = 0;

            pthread_mutex_lock(&g_lock);
            struct kc_display *d = kc_find_display_by_active_surface_locked(proxy);
            if (d) {
                was_active = 1;
                dpy_ptr = d->dpy;
                ptr = d->last_pointer;
                serial = d->last_cursor_serial;
                if (ptr != NULL) {
                    ensure_blank_surface_locked(d);
                    surf = d->blank_surface;
                }
                d->active_cursor_surface = NULL;
            }
            pthread_mutex_unlock(&g_lock);

            if (was_active) {
                if (ptr && surf) {
                    union wl_argument sc_args[4];
                    memset(sc_args, 0, sizeof(sc_args));
                    sc_args[0].u = serial;
                    sc_args[1].o = (struct wl_object *)surf;
                    sc_args[2].i = 0;
                    sc_args[3].i = 0;
                    real_marshal_array_flags(
                        ptr,
                        KC_WL_POINTER_SET_CURSOR,
                        NULL,
                        real_proxy_get_version ? real_proxy_get_version(ptr) : 1,
                        0,
                        sc_args);
                }
                kc_log("wl_surface.%s on active cursor surface=%p dpy=%p -> preemptive set_cursor(blank=%p, serial=%u)",
                       opcode == KC_WL_SURFACE_DESTROY ? "destroy" : "attach(NULL)",
                       (void *)proxy,
                       (void *)dpy_ptr,
                       (void *)surf,
                       serial);
            }
        } else if (strcmp(iface_name, "zwp_pointer_constraints_v1") == 0 &&
                   (opcode == KC_ZWP_POINTER_CONSTRAINTS_LOCK_POINTER ||
                    opcode == KC_ZWP_POINTER_CONSTRAINTS_CONFINE_POINTER)) {
            kc_log("zwp_pointer_constraints_v1.%s surf=%p ptr=%p lifetime=%u",
                   opcode == KC_ZWP_POINTER_CONSTRAINTS_LOCK_POINTER ? "lock_pointer" : "confine_pointer",
                   (void *)args[1].o,
                   (void *)args[2].o,
                   args[4].u);
        } else if ((strcmp(iface_name, "zwp_locked_pointer_v1") == 0 &&
                    opcode == KC_ZWP_LOCKED_POINTER_DESTROY) ||
                   (strcmp(iface_name, "zwp_confined_pointer_v1") == 0 &&
                    opcode == KC_ZWP_CONFINED_POINTER_DESTROY)) {
            kc_log("%s.destroy(%p)", iface_name, (void *)proxy);
        }
    }

    if ((flags & WL_MARSHAL_FLAG_DESTROY) && proxy) {
        pthread_mutex_lock(&g_lock);
        kc_forget_proxy_locked(proxy);
        pthread_mutex_unlock(&g_lock);
    }

    struct wl_proxy *ret =
        real_marshal_array_flags(proxy, opcode, interface, version, flags, args);

    if (ret != NULL && iface_name) {
        if (opcode == KC_WL_DISPLAY_GET_REGISTRY && strcmp(iface_name, "wl_display") == 0) {
            pthread_mutex_lock(&g_lock);
            struct kc_display *d = kc_find_or_alloc_display_locked((struct wl_display *)proxy);
            if (d)
                kc_array_add(d->registries, ret);
            pthread_mutex_unlock(&g_lock);
            kc_log("wl_display.get_registry(dpy=%p) -> reg=%p", (void *)proxy, (void *)ret);
        } else if (opcode == KC_WL_REGISTRY_BIND && interface && interface->name &&
                   strcmp(iface_name, "wl_registry") == 0) {
            if (strcmp(interface->name, "wl_compositor") == 0) {
                struct wl_display *dpy_ptr = NULL;
                int kept_existing = 0;
                pthread_mutex_lock(&g_lock);
                struct kc_display *d = kc_find_display_by_field_locked(KC_FIELD_REGISTRY, proxy);
                if (!d)
                    d = kc_find_or_alloc_display_locked(NULL);
                if (d) {
                    dpy_ptr = d->dpy;
                    if (!d->compositor)
                        d->compositor = ret;
                    else
                        kept_existing = 1;
                }
                pthread_mutex_unlock(&g_lock);
                kc_log("captured wl_compositor dpy=%p comp=%p%s",
                       (void *)dpy_ptr, (void *)ret, kept_existing ? " (kept existing)" : "");
            } else if (strcmp(interface->name, "wl_shm") == 0) {
                struct wl_display *dpy_ptr = NULL;
                int kept_existing = 0;
                pthread_mutex_lock(&g_lock);
                struct kc_display *d = kc_find_display_by_field_locked(KC_FIELD_REGISTRY, proxy);
                if (!d)
                    d = kc_find_or_alloc_display_locked(NULL);
                if (d) {
                    dpy_ptr = d->dpy;
                    if (!d->shm)
                        d->shm = ret;
                    else
                        kept_existing = 1;
                }
                pthread_mutex_unlock(&g_lock);
                kc_log("captured wl_shm dpy=%p shm=%p%s",
                       (void *)dpy_ptr, (void *)ret, kept_existing ? " (kept existing)" : "");
            } else if (strcmp(interface->name, "wl_seat") == 0) {
                pthread_mutex_lock(&g_lock);
                struct kc_display *d = kc_find_display_by_field_locked(KC_FIELD_REGISTRY, proxy);
                if (!d)
                    d = kc_find_or_alloc_display_locked(NULL);
                if (d)
                    kc_array_add(d->seats, ret);
                pthread_mutex_unlock(&g_lock);
            } else if (strcmp(interface->name, "wp_cursor_shape_manager_v1") == 0 ||
                       strcmp(interface->name, "zwp_pointer_constraints_v1") == 0) {
                kc_log("bound %s=%p", interface->name, (void *)ret);
            }
        } else if (opcode == KC_WL_SEAT_GET_POINTER && strcmp(iface_name, "wl_seat") == 0) {
            pthread_mutex_lock(&g_lock);
            struct kc_display *d = kc_find_display_by_field_locked(KC_FIELD_SEAT, proxy);
            if (!d)
                d = kc_find_fallback_display_locked();
            if (d) {
                kc_array_add(d->pointers, ret);
                d->last_pointer = ret;
            }
            pthread_mutex_unlock(&g_lock);
        } else if (opcode == KC_WP_CURSOR_SHAPE_MGR_GET_POINTER &&
                   strcmp(iface_name, "wp_cursor_shape_manager_v1") == 0) {
            pthread_mutex_lock(&g_lock);
            struct kc_display *d =
                kc_find_display_by_field_locked(KC_FIELD_POINTER, (struct wl_proxy *)args[1].o);
            if (!d)
                d = kc_find_fallback_display_locked();
            if (d)
                kc_array_add(d->shape_devs, ret);
            pthread_mutex_unlock(&g_lock);
        }
    }

    return ret;
}

void wl_proxy_destroy(struct wl_proxy *proxy) {
    ensure_wayland_syms();

    if (proxy != NULL) {
        pthread_mutex_lock(&g_lock);
        kc_forget_proxy_locked(proxy);
        pthread_mutex_unlock(&g_lock);
    }

    if (real_proxy_destroy)
        real_proxy_destroy(proxy);
}

void wl_display_disconnect(struct wl_display *display) {
    ensure_wayland_syms();

    int matched = 0;
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < KC_MAX_DISPLAYS; i++) {
        if (g_displays[i].in_use && g_displays[i].dpy == display) {
            memset(&g_displays[i], 0, sizeof(g_displays[i]));
            matched = 1;
            break;
        }
    }
    if (!matched) {
        int has_tracked_dpy = 0;
        for (int i = 0; i < KC_MAX_DISPLAYS; i++) {
            if (g_displays[i].in_use && g_displays[i].dpy != NULL) {
                has_tracked_dpy = 1;
                break;
            }
        }
        if (!has_tracked_dpy) {
            for (int i = 0; i < KC_MAX_DISPLAYS; i++) {
                if (g_displays[i].in_use && g_displays[i].dpy == NULL) {
                    memset(&g_displays[i], 0, sizeof(g_displays[i]));
                    matched = 2;
                }
            }
        }
    }
    pthread_mutex_unlock(&g_lock);

    kc_log("wl_display_disconnect(dpy=%p) -> %s",
           (void *)display,
           matched == 1 ? "cleared" : (matched == 2 ? "cleared-fallback" : "ignored"));

    if (real_display_disconnect)
        real_display_disconnect(display);
}
