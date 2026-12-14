// Test helper: injects pointer/keyboard input into KWin via its EIS RemoteDesktop
// D-Bus interface. Built against the system libei runtime (no dev package needed).
#include <gio/gio.h>
#include <libei-1.0/libei.h>

#include <errno.h>
#include <poll.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static uint64_t now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

static void sleep_ms(int ms)
{
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

static struct ei_device *pointer_dev;
static struct ei_device *keyboard_dev;
static bool pointer_resumed;
static bool keyboard_resumed;
static bool connected;
static bool seen_seat;
static uint32_t pointer_seq = 1;
static uint32_t keyboard_seq = 1;

static bool device_has(struct ei_device *dev, enum ei_device_capability cap)
{
    return ei_device_has_capability(dev, cap);
}

static bool pump(struct ei *ei)
{
    while (true) {
        struct ei_event *ev = ei_get_event(ei);
        if (!ev)
            break;
        enum ei_event_type type = ei_event_get_type(ev);
        switch (type) {
        case EI_EVENT_CONNECT:
            connected = true;
            break;
        case EI_EVENT_DISCONNECT:
            fprintf(stderr, "eis: disconnected by server\n");
            ei_event_unref(ev);
            return false;
        case EI_EVENT_SEAT_ADDED: {
            struct ei_seat *seat = ei_event_get_seat(ev);
            seen_seat = true;
            ei_seat_bind_capabilities(seat, EI_DEVICE_CAP_POINTER_ABSOLUTE,
                                      EI_DEVICE_CAP_BUTTON, EI_DEVICE_CAP_KEYBOARD,
                                      EI_DEVICE_CAP_SCROLL, NULL);
            break;
        }
        case EI_EVENT_DEVICE_ADDED: {
            struct ei_device *dev = ei_event_get_device(ev);
            if (device_has(dev, EI_DEVICE_CAP_POINTER_ABSOLUTE) &&
                device_has(dev, EI_DEVICE_CAP_BUTTON)) {
                pointer_dev = ei_device_ref(dev);
            } else if (device_has(dev, EI_DEVICE_CAP_KEYBOARD)) {
                keyboard_dev = ei_device_ref(dev);
            }
            break;
        }
        case EI_EVENT_DEVICE_RESUMED: {
            struct ei_device *dev = ei_event_get_device(ev);
            if (dev == pointer_dev)
                pointer_resumed = true;
            if (dev == keyboard_dev)
                keyboard_resumed = true;
            break;
        }
        case EI_EVENT_DEVICE_PAUSED: {
            struct ei_device *dev = ei_event_get_device(ev);
            if (dev == pointer_dev)
                pointer_resumed = false;
            if (dev == keyboard_dev)
                keyboard_resumed = false;
            break;
        }
        case EI_EVENT_DEVICE_REMOVED: {
            struct ei_device *dev = ei_event_get_device(ev);
            if (dev == pointer_dev) {
                pointer_dev = NULL;
                pointer_resumed = false;
            }
            if (dev == keyboard_dev) {
                keyboard_dev = NULL;
                keyboard_resumed = false;
            }
            break;
        }
        default:
            break;
        }
        ei_event_unref(ev);
    }
    return true;
}

static bool wait_ready(struct ei *ei, bool need_pointer, bool need_keyboard, int timeout_ms)
{
    int fd = ei_get_fd(ei);
    int waited = 0;
    while (waited < timeout_ms) {
        if (connected && seen_seat && (!need_pointer || (pointer_dev && pointer_resumed)) &&
            (!need_keyboard || (keyboard_dev && keyboard_resumed))) {
            return true;
        }
        struct pollfd pfd = { fd, POLLIN, 0 };
        int r = poll(&pfd, 1, 50);
        if (r > 0 && (pfd.revents & (POLLIN | POLLHUP | POLLERR))) {
            ei_dispatch(ei);
            if (!pump(ei))
                return false;
        }
        waited += 50;
    }
    fprintf(stderr,
            "eis: timeout (connected=%d seat=%d pointer=%p resumed=%d keyboard=%p resumed=%d)\n",
            connected, seen_seat, (void *)pointer_dev, pointer_resumed, (void *)keyboard_dev,
            keyboard_resumed);
    return false;
}

static void send_pointer_move(struct ei *ei, double x, double y)
{
    ei_device_pointer_motion_absolute(pointer_dev, x, y);
    ei_device_frame(pointer_dev, ei_now(ei));
}

static void pointer_button(struct ei *ei, uint32_t button, bool press)
{
    ei_device_button_button(pointer_dev, button, press);
    ei_device_frame(pointer_dev, ei_now(ei));
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr,
                "usage: %s move X Y | click X Y [BTN] | drag X1 Y1 X2 Y2 | wheel X Y STEPS | "
                "key CODE | keycombo MODS... CODE\n",
                argv[0]);
        return 2;
    }
    const char *cmd = argv[1];

    GError *error = NULL;
    GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &error);
    if (!bus) {
        fprintf(stderr, "eis: cannot connect to session bus: %s\n", error->message);
        return 1;
    }
    GUnixFDList *fd_list = NULL;
    GVariant *reply = g_dbus_connection_call_with_unix_fd_list_sync(
        bus, "org.kde.KWin", "/org/kde/KWin/EIS/RemoteDesktop",
        "org.kde.KWin.EIS.RemoteDesktop", "connectToEIS", g_variant_new("(i)", 3),
        G_VARIANT_TYPE("(hi)"), G_DBUS_CALL_FLAGS_NONE, -1, NULL, &fd_list, NULL, &error);
    if (!reply) {
        fprintf(stderr, "eis: connectToEIS failed: %s\n", error->message);
        return 1;
    }
    gint32 fd_index = -1;
    gint32 cookie = 0;
    g_variant_get(reply, "(hi)", &fd_index, &cookie);
    int eis_fd = g_unix_fd_list_get(fd_list, fd_index, &error);
    if (eis_fd < 0) {
        fprintf(stderr, "eis: cannot obtain fd: %s\n", error->message);
        return 1;
    }
    fprintf(stderr, "eis: connected, cookie=%d\n", cookie);

    struct ei *ei = ei_new_sender(NULL);
    if (!ei) {
        fprintf(stderr, "eis: ei_new_sender failed\n");
        return 1;
    }
    ei_configure_name(ei, "Snow Shot Test");
    if (ei_setup_backend_fd(ei, eis_fd) != 0) {
        fprintf(stderr, "eis: ei_setup_backend_fd failed\n");
        return 1;
    }

    const bool need_keyboard = strcmp(cmd, "key") == 0 || strcmp(cmd, "keycombo") == 0 ||
                               (strcmp(cmd, "drag") == 0 && argc >= 7);
    if (!wait_ready(ei, !need_keyboard, need_keyboard, 5000)) {
        return 1;
    }
    fprintf(stderr, "eis: devices ready\n");

    if (strcmp(cmd, "move") == 0 && argc >= 4) {
        double x = atof(argv[2]);
        double y = atof(argv[3]);
        ei_device_start_emulating(pointer_dev, pointer_seq++);
        send_pointer_move(ei, x, y);
        sleep_ms(50);
        ei_device_stop_emulating(pointer_dev);
    } else if (strcmp(cmd, "click") == 0 && argc >= 4) {
        double x = atof(argv[2]);
        double y = atof(argv[3]);
        uint32_t button = argc >= 5 ? (uint32_t)atoi(argv[4]) : 0x110; // BTN_LEFT
        ei_device_start_emulating(pointer_dev, pointer_seq++);
        send_pointer_move(ei, x, y);
        sleep_ms(80);
        pointer_button(ei, button, true);
        sleep_ms(80);
        pointer_button(ei, button, false);
        sleep_ms(80);
        ei_device_stop_emulating(pointer_dev);
    } else if (strcmp(cmd, "wheel") == 0 && argc >= 5) {
        double x = atof(argv[2]);
        double y = atof(argv[3]);
        int steps = atoi(argv[4]);
        ei_device_start_emulating(pointer_dev, pointer_seq++);
        send_pointer_move(ei, x, y);
        sleep_ms(80);
        ei_device_scroll_discrete(pointer_dev, 0, steps);
        ei_device_scroll_stop(pointer_dev, false, true);
        ei_device_frame(pointer_dev, now_us());
        sleep_ms(80);
        ei_device_stop_emulating(pointer_dev);
    } else if (strcmp(cmd, "drag") == 0 && argc >= 6) {
        double x1 = atof(argv[2]);
        double y1 = atof(argv[3]);
        double x2 = atof(argv[4]);
        double y2 = atof(argv[5]);
        // Optional 6th argument: Linux keycode held for the whole drag, for
        // exercising modifier chords. Optional 7th argument "cancel": press
        // Escape halfway through.
        const uint32_t modifier_key = argc >= 7 ? (uint32_t)atoi(argv[6]) : 0;
        const bool cancel_midway = argc >= 8 && strcmp(argv[7], "cancel") == 0;
        if (modifier_key) {
            ei_device_start_emulating(keyboard_dev, keyboard_seq++);
            ei_device_keyboard_key(keyboard_dev, modifier_key, true);
            ei_device_frame(keyboard_dev, ei_now(ei));
            sleep_ms(120);
        }
        ei_device_start_emulating(pointer_dev, pointer_seq++);
        send_pointer_move(ei, x1, y1);
        sleep_ms(120);
        pointer_button(ei, 0x110, true);
        sleep_ms(120);
        const int steps = 20;
        for (int i = 1; i <= steps; ++i) {
            double t = (double)i / steps;
            send_pointer_move(ei, x1 + (x2 - x1) * t, y1 + (y2 - y1) * t);
            sleep_ms(25);
            if (cancel_midway && i == steps / 2) {
                ei_device_start_emulating(keyboard_dev, keyboard_seq++);
                ei_device_keyboard_key(keyboard_dev, 1, true); // KEY_ESC
                ei_device_frame(keyboard_dev, ei_now(ei));
                sleep_ms(60);
                ei_device_keyboard_key(keyboard_dev, 1, false);
                ei_device_frame(keyboard_dev, ei_now(ei));
                sleep_ms(60);
            }
        }
        sleep_ms(150);
        pointer_button(ei, 0x110, false);
        sleep_ms(80);
        ei_device_stop_emulating(pointer_dev);
        if (modifier_key) {
            ei_device_keyboard_key(keyboard_dev, modifier_key, false);
            ei_device_frame(keyboard_dev, ei_now(ei));
            sleep_ms(80);
            ei_device_stop_emulating(keyboard_dev);
        }
    } else if (strcmp(cmd, "key") == 0 && argc >= 3) {
        uint32_t code = (uint32_t)atoi(argv[2]);
        ei_device_start_emulating(keyboard_dev, keyboard_seq++);
        ei_device_keyboard_key(keyboard_dev, code, true);
        ei_device_frame(keyboard_dev, ei_now(ei));
        sleep_ms(60);
        ei_device_keyboard_key(keyboard_dev, code, false);
        ei_device_frame(keyboard_dev, ei_now(ei));
        sleep_ms(60);
        ei_device_stop_emulating(keyboard_dev);
    } else if (strcmp(cmd, "keycombo") == 0 && argc >= 4) {
        // e.g. keycombo 29 46  x (ctrl+c)
        ei_device_start_emulating(keyboard_dev, keyboard_seq++);
        for (int i = 2; i < argc; ++i) {
            ei_device_keyboard_key(keyboard_dev, (uint32_t)atoi(argv[i]), true);
            ei_device_frame(keyboard_dev, ei_now(ei));
            sleep_ms(30);
        }
        for (int i = argc - 1; i >= 2; --i) {
            ei_device_keyboard_key(keyboard_dev, (uint32_t)atoi(argv[i]), false);
            ei_device_frame(keyboard_dev, ei_now(ei));
            sleep_ms(30);
        }
        ei_device_stop_emulating(keyboard_dev);
    } else {
        fprintf(stderr, "eis: unknown command %s\n", cmd);
        return 2;
    }

    sleep_ms(400);
    return 0;
}
