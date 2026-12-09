#include "StudioObjectClipboard.hpp"
#include <gtk/gtk.h>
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
    std::unique_ptr<GtkSelectionData, decltype(&gtk_selection_data_free)> data(
        gtk_clipboard_wait_for_contents(clipboard().board, object_type()), gtk_selection_data_free);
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
} // namespace Slic3r::GUI::StudioObjectClipboard
