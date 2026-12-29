#ifndef slic3r_LinuxSplash_hpp_
#define slic3r_LinuxSplash_hpp_

struct _GdkPixbuf;

namespace Slic3r::GUI {

// Keep the splash responsive while the main thread initializes the network
// plugin and constructs the editor. Closing the channel also covers early
// returns and unexpected parent exit.
class LinuxSplash
{
public:
    LinuxSplash() = default;
    LinuxSplash(const LinuxSplash &) = delete;
    LinuxSplash &operator=(const LinuxSplash &) = delete;
    ~LinuxSplash() { dismiss(); }

    bool show(_GdkPixbuf *bitmap);
    void dismiss();

    static constexpr const char *argument = "--internal-gtk-splash";
    static int run();

private:
    int m_channel = -1;
};

} // namespace Slic3r::GUI

#endif
