#include "LinuxSplash.hpp"

#include <gtk/gtk.h>
#include <glib-unix.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace Slic3r::GUI {

namespace {
// A single packet keeps the handoff atomic. If the rendered splash exceeds
// the local socket buffer, leave the original wx splash in place.
constexpr int    child_channel = 3;
constexpr size_t max_image_size = 128 * 1024;
constexpr int    ready_timeout_ms = 1500;

gboolean notify_ready(gpointer)
{
    if (send(child_channel, "R", 1, MSG_NOSIGNAL) != 1)
        gtk_main_quit();
    return G_SOURCE_REMOVE;
}

gboolean parent_closed(gint, GIOCondition, gpointer)
{
    gtk_main_quit();
    return G_SOURCE_REMOVE;
}

gboolean dismiss_on_input(GtkWidget *, GdkEvent *, gpointer)
{
    gtk_main_quit();
    return TRUE;
}
} // namespace

bool LinuxSplash::show(GdkPixbuf *bitmap)
{
    // Reuse wx's localized, themed artwork, including the version and status.
    g_autofree gchar *png = nullptr;
    gsize size = 0;
    if (m_channel >= 0 || !bitmap ||
        !gdk_pixbuf_save_to_buffer(bitmap, &png, &size, "png", nullptr, nullptr) || size > max_image_size)
        return false;

    int channels[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, channels) != 0)
        return false;

    m_channel = channels[0];
    g_autoptr(GSubprocessLauncher) launcher = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_NONE);
    g_subprocess_launcher_take_fd(launcher, channels[1], child_channel);
    g_subprocess_launcher_unsetenv(launcher, "DESKTOP_STARTUP_ID");
    if (send(m_channel, png, size, MSG_DONTWAIT | MSG_NOSIGNAL) != static_cast<ssize_t>(size)) {
        dismiss();
        return false;
    }

    // Exec a clean GTK process. Never run GTK or inherited plugin state in a
    // forked copy of the multi-threaded editor.
    g_autoptr(GSubprocess) child = g_subprocess_launcher_spawn(launcher, nullptr, "/proc/self/exe", argument, nullptr);
    g_clear_object(&launcher);
    pollfd ready{m_channel, POLLIN, 0};
    char reply;
    if (!child || poll(&ready, 1, ready_timeout_ms) != 1 || !(ready.revents & POLLIN) ||
        recv(m_channel, &reply, 1, MSG_DONTWAIT) != 1 || reply != 'R') {
        dismiss();
        if (child)
            g_subprocess_force_exit(child);
        return false;
    }
    return true;
}

void LinuxSplash::dismiss()
{
    if (m_channel >= 0) {
        close(m_channel);
        m_channel = -1;
    }
}

// Private entry point, before CLI parsing, profile access or plugin loading.
int LinuxSplash::run()
{
    g_set_prgname("bambu-studio");
    g_autofree guchar *png = static_cast<guchar *>(g_malloc(max_image_size));
    const ssize_t size = recv(child_channel, png, max_image_size, MSG_TRUNC | MSG_DONTWAIT);
    if (size <= 0 || static_cast<size_t>(size) > max_image_size || !gtk_init_check(nullptr, nullptr))
        return 1;

    g_autoptr(GInputStream) stream = g_memory_input_stream_new_from_data(png, size, nullptr);
    g_autoptr(GdkPixbuf) bitmap = gdk_pixbuf_new_from_stream(stream, nullptr, nullptr);
    if (!bitmap)
        return 1;

    GtkWidget *window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_type_hint(GTK_WINDOW(window), GDK_WINDOW_TYPE_HINT_SPLASHSCREEN);
    gtk_window_set_skip_taskbar_hint(GTK_WINDOW(window), TRUE);
    gtk_window_set_decorated(GTK_WINDOW(window), FALSE);
    gtk_window_set_resizable(GTK_WINDOW(window), FALSE);
    gtk_window_set_position(GTK_WINDOW(window), GTK_WIN_POS_CENTER);
    gtk_widget_add_events(window, GDK_BUTTON_PRESS_MASK);
    GtkWidget *overlay = gtk_overlay_new();
    gtk_container_add(GTK_CONTAINER(window), overlay);
    gtk_container_add(GTK_CONTAINER(overlay), gtk_image_new_from_pixbuf(bitmap));
    GtkWidget *spinner = gtk_spinner_new();
    gtk_widget_set_halign(spinner, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(spinner, GTK_ALIGN_END);
    gtk_widget_set_margin_bottom(spinner, 24);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), spinner);
    gtk_spinner_start(GTK_SPINNER(spinner));

    g_signal_connect(window, "button-press-event", G_CALLBACK(dismiss_on_input), nullptr);
    g_signal_connect(window, "key-press-event", G_CALLBACK(dismiss_on_input), nullptr);
    g_signal_connect(window, "delete-event", G_CALLBACK(dismiss_on_input), nullptr);
    g_unix_fd_add(child_channel, static_cast<GIOCondition>(G_IO_IN | G_IO_HUP | G_IO_ERR), parent_closed, nullptr);
    gtk_widget_show_all(window);
    g_idle_add(notify_ready, nullptr);
    gtk_main();
    return 0;
}

} // namespace Slic3r::GUI
