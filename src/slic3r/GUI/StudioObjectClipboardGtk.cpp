#include "StudioObjectClipboard.hpp"
#include <gdk/gdkx.h>
#include <gtk/gtk.h>
#include <algorithm>
#include <cstring>
#include <memory>
#include <optional>

namespace Slic3r::GUI::StudioObjectClipboard {
namespace {
using Bytes = std::vector<unsigned char>;
char mime_type[] = "application/vnd.bambulab.build-plate-objects.v1";

GdkAtom object_type()
{
    return gdk_atom_intern_static_string(mime_type);
}

// GTK dispatches clipboard requests and ownership changes on the GUI thread.
struct SystemClipboard {
    GtkClipboard* board = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
    const bool has_owner_notifications =
        gdk_display_supports_selection_notification(gtk_clipboard_get_display(board));
    unsigned long generation = 0;
    std::optional<gulong> selection_timestamp;
    bool checking_contents = false;
    bool reading_objects = false;
    std::optional<bool> has_objects;
    bool owns_objects = false;

    SystemClipboard() {
        g_signal_connect(board, "owner-change", G_CALLBACK(owner_changed), this);
    }

    static void owner_changed(GtkClipboard*, GdkEventOwnerChange*, gpointer user) {
        auto& self = *static_cast<SystemClipboard*>(user);
        // Our write has already advanced the generation. GTK can deliver the
        // corresponding owner-change event after the Copy command returns.
        if (self.owns_objects)
            return;
        ++self.generation;
        self.has_objects.reset();
    }
};

SystemClipboard& clipboard()
{
    static SystemClipboard instance;
    return instance;
}

void provide_data(GtkClipboard*, GtkSelectionData* selection, guint, gpointer user)
{
    const auto& bytes = *static_cast<const Bytes*>(user);
    gtk_selection_data_set(selection, object_type(), 8, bytes.data(), static_cast<gint>(bytes.size()));
}

void release_data(GtkClipboard*, gpointer user)
{
    delete static_cast<Bytes*>(user);
    auto& state = clipboard();
    state.owns_objects = false;
    state.has_objects.reset();
    ++state.generation;
}

// GTK's clipboard wait buffers every X11 INCR chunk before returning. Read the
// selection property ourselves so the same size and time limits apply to the transfer.
class ObjectSelectionRead
{
public:
    bool run(GdkDisplay* display, Bytes& bytes)
    {
#if GTK_CHECK_VERSION(3, 0, 0)
        if (!GDK_IS_X11_DISPLAY(display))
            return false;
#endif

        GdkWindowAttr attrs{};
        attrs.width = attrs.height = 1;
        attrs.window_type = GDK_WINDOW_TEMP;
        attrs.wclass = GDK_INPUT_ONLY;
        attrs.event_mask = GDK_PROPERTY_CHANGE_MASK;
        std::unique_ptr<GdkWindow, decltype(&gdk_window_destroy)> window(
            gdk_window_new(gdk_screen_get_root_window(gdk_display_get_default_screen(display)), &attrs, 0),
            gdk_window_destroy);
        if (!window || !gdk_window_ensure_native(window.get()))
            return false;

        m_display = GDK_DISPLAY_XDISPLAY(display);
        m_window = GDK_WINDOW_XID(window.get());
        m_selection = gdk_x11_atom_to_xatom_for_display(display, GDK_SELECTION_CLIPBOARD);
        m_target = gdk_x11_atom_to_xatom_for_display(display, object_type());
        m_property = XInternAtom(m_display, "_BAMBU_STUDIO_CLIPBOARD_OBJECTS", False);
        m_increment = XInternAtom(m_display, "INCR", False);

        std::unique_ptr<GMainLoop, decltype(&g_main_loop_unref)> loop(g_main_loop_new(nullptr, FALSE), g_main_loop_unref);
        m_loop = loop.get();
        m_deadline = g_get_monotonic_time() + timeout_ms * G_TIME_SPAN_MILLISECOND;
        const guint timer = g_timeout_add_full(G_PRIORITY_HIGH, timeout_ms, timeout, this, nullptr);
        gdk_window_add_filter(window.get(), filter, this);
        XConvertSelection(m_display, m_selection, m_target, m_property, m_window, CurrentTime);
        XFlush(m_display);
        g_main_loop_run(m_loop);
        gdk_window_remove_filter(window.get(), filter, this);
        g_source_remove(timer);

        if (m_success)
            bytes = std::move(m_bytes);
        return m_success;
    }

private:
    static constexpr guint timeout_ms = 10000;

    static gboolean timeout(gpointer user)
    {
        auto& self = *static_cast<ObjectSelectionRead*>(user);
        g_main_loop_quit(self.m_loop);
        return G_SOURCE_CONTINUE;
    }

    static GdkFilterReturn filter(GdkXEvent* native, GdkEvent*, gpointer user)
    {
        auto& self = *static_cast<ObjectSelectionRead*>(user);
        const auto& event = *static_cast<XEvent*>(native);
        try {
            if (!self.receive(event))
                return GDK_FILTER_CONTINUE;
        } catch (...) {
            g_main_loop_quit(self.m_loop);
        }
        return GDK_FILTER_REMOVE;
    }

    bool receive(const XEvent& event)
    {
        if (event.type == SelectionNotify && event.xselection.selection == m_selection &&
            event.xselection.target == m_target && event.xselection.requestor == m_window) {
            if (event.xselection.property != m_property || m_receiving || !read_property())
                g_main_loop_quit(m_loop);
            return true;
        }
        if (event.type == PropertyNotify && event.xproperty.window == m_window &&
            event.xproperty.atom == m_property && event.xproperty.state == PropertyNewValue) {
            // Leave PropertyDelete to GTK so an owner in this process can send its next chunk.
            if (m_receiving && !read_property())
                g_main_loop_quit(m_loop);
            return true;
        }
        return false;
    }

    bool read_property()
    {
        if (g_get_monotonic_time() >= m_deadline)
            return false;

        // Query the property's type and byte count before Xlib allocates a buffer.
        Atom type = None;
        int format = 0;
        unsigned long items = 0, size = 0;
        unsigned char* raw = nullptr;
        const int status = XGetWindowProperty(m_display, m_window, m_property, 0, 0, False,
                                              AnyPropertyType, &type, &format, &items, &size, &raw);
        std::unique_ptr<unsigned char, decltype(&XFree)> header(raw, XFree);
        if (status != Success)
            return false;

        if (!m_receiving && type == m_increment) {
            if (format != 32 || size != 4 || !get_property(m_increment, 32, size, raw))
                return false;
            std::unique_ptr<unsigned char, decltype(&XFree)> hint(raw, XFree);
            if (*reinterpret_cast<const unsigned long*>(hint.get()) > max_clipboard_bytes)
                return false;
            m_receiving = true;
            return true;
        }

        if (type != m_target || format != 8 || size > max_clipboard_bytes - m_bytes.size() ||
            !get_property(m_target, 8, size, raw))
            return false;
        std::unique_ptr<unsigned char, decltype(&XFree)> data(raw, XFree);
        if (size) {
            const std::size_t required = m_bytes.size() + size;
            if (required > m_bytes.capacity())
                m_bytes.reserve(std::max(required, std::min(max_clipboard_bytes, m_bytes.capacity() * 2)));
            m_bytes.insert(m_bytes.end(), data.get(), data.get() + size);
        }
        if (!m_receiving || size == 0) {
            m_success = !m_bytes.empty() && g_get_monotonic_time() < m_deadline;
            g_main_loop_quit(m_loop);
        }
        return true;
    }

    bool get_property(Atom expected_type, int expected_format, unsigned long size, unsigned char*& data)
    {
        Atom type = None;
        int format = 0;
        unsigned long items = 0, remaining = 0;
        data = nullptr;
        // Once consumed, delete the property to acknowledge the INCR chunk.
        const int status = XGetWindowProperty(m_display, m_window, m_property, 0, (size + 3) / 4, True,
                                              expected_type, &type, &format, &items, &remaining, &data);
        if (status == Success && type == expected_type && format == expected_format &&
            remaining == 0 && items == size / (expected_format / 8) && (data || size == 0)) {
            XFlush(m_display);
            return true;
        }
        if (data)
            XFree(data);
        return false;
    }

    Display* m_display = nullptr;
    Window m_window = None;
    Atom m_selection = None;
    Atom m_target = None;
    Atom m_property = None;
    Atom m_increment = None;
    GMainLoop* m_loop = nullptr;
    gint64 m_deadline = 0;
    Bytes m_bytes;
    bool m_receiving = false;
    bool m_success = false;
};
}

unsigned long sequence()
{
    auto& state = clipboard();
    if (!state.has_owner_notifications && !state.owns_objects && !state.checking_contents) {
        // On X11 without XFixes, ask the owner when it acquired the selection.
        // This also distinguishes successive copies that offer the same target.
        state.checking_contents = true;
        std::unique_ptr<GtkSelectionData, decltype(&gtk_selection_data_free)> data(
            gtk_clipboard_wait_for_contents(state.board, gdk_atom_intern_static_string("TIMESTAMP")),
            gtk_selection_data_free);
        state.checking_contents = false;
        std::optional<gulong> timestamp;
        if (data && gtk_selection_data_get_format(data.get()) == 32 &&
            gtk_selection_data_get_length(data.get()) == sizeof(gulong)) {
            gulong value;
            std::memcpy(&value, gtk_selection_data_get_data(data.get()), sizeof(value));
            timestamp = value;
        }
        if (state.selection_timestamp != timestamp) {
            state.selection_timestamp = timestamp;
            ++state.generation;
        }
    }
    return state.generation;
}

bool available()
{
    auto& state = clipboard();
    // The GTK wait can dispatch another menu update.
    if (state.checking_contents)
        return false;
    if (state.has_owner_notifications && state.has_objects)
        return *state.has_objects;
    state.checking_contents = true;
    const auto generation = state.generation;
    const bool has_objects = gtk_clipboard_wait_is_target_available(state.board, object_type());
    state.checking_contents = false;
    if (state.has_owner_notifications && generation == state.generation)
        state.has_objects = has_objects;
    return has_objects;
}

bool write_bytes(const Bytes& bytes, std::string& error)
{
    if (bytes.empty() || bytes.size() > max_clipboard_bytes) {
        error = "The object data is empty or exceeds the clipboard size limit.";
        return false;
    }
    auto& state = clipboard();
    GtkTargetEntry target{mime_type, 0, 0};
    auto payload = std::make_unique<Bytes>(bytes);
    if (!gtk_clipboard_set_with_data(state.board, &target, 1, provide_data, release_data, payload.get())) {
        error = "Could not acquire the system clipboard.";
        return false;
    }
    payload.release(); // GTK owns these bytes until it relinquishes the clipboard.
    state.owns_objects = true;
    ++state.generation;
    state.has_objects = true;
    gtk_clipboard_set_can_store(state.board, &target, 1);
    return true;
}

bool read_bytes(Bytes& bytes, std::string& error)
{
    auto& state = clipboard();
    if (state.reading_objects) {
        error = "An object clipboard transfer is already in progress.";
        return false;
    }
    state.reading_objects = true;
    struct ReadGuard {
        bool& reading;
        ~ReadGuard() { reading = false; }
    } guard{state.reading_objects};

    GdkDisplay* display = gtk_clipboard_get_display(state.board);
#if GTK_CHECK_VERSION(3, 0, 0)
    if (!GDK_IS_X11_DISPLAY(display)) {
        // GTK 3 has no streaming clipboard API on its Wayland backend.
        std::unique_ptr<GtkSelectionData, decltype(&gtk_selection_data_free)> data(
            gtk_clipboard_wait_for_contents(state.board, object_type()), gtk_selection_data_free);
        const gint size = data ? gtk_selection_data_get_length(data.get()) : -1;
        if (size <= 0 || static_cast<size_t>(size) > max_clipboard_bytes ||
            gtk_selection_data_get_format(data.get()) != 8 || gtk_selection_data_get_data_type(data.get()) != object_type()) {
            error = "The object data is unavailable or exceeds the clipboard size limit.";
            return false;
        }
        const auto* begin = gtk_selection_data_get_data(data.get());
        bytes.assign(begin, begin + size);
        return true;
    }
#endif
    const bool received = ObjectSelectionRead().run(display, bytes);
    if (!received)
        error = "The object clipboard transfer failed, exceeded the clipboard size limit, or timed out.";
    return received;
}
} // namespace Slic3r::GUI::StudioObjectClipboard
