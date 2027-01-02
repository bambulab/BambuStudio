#ifndef slic3r_FilamentPlanService_h_
#define slic3r_FilamentPlanService_h_

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "nlohmann/json.hpp"

#include "FilamentPlanner.h"
#include "FilamentUsageCache.h"

namespace Slic3r { namespace GUI {

// Print plan of the Filament Manager: a library of every sliced file, the copies planned of them and
// color choices, on top of the usage cache. Files are hashed, read and sliced on worker threads.
class FilamentPlanService
{
public:
    // on_changed is called from worker threads.
    FilamentPlanService(const std::string& storage_dir, std::string studio_path, std::function<void()> on_changed);
    ~FilamentPlanService();

    // Adds the projects that are in the folder now.
    void add_folder(const std::string& folder);
    // Forgets the file until it is sliced again. The file itself is not touched.
    void remove_file(const std::string& path);
    // A file is planned while it has copies.
    void set_copies(const std::string& path, int copies);
    // An empty target color restores the automatic match.
    void set_override(const FilamentKey& from, const FilamentKey& to);

    // Remembers a store order so that it isn't added twice. False when it is already known.
    bool add_order(const std::string& number);

    // Slices those of the files that have no complete usage.
    void slice(const std::vector<std::string>& paths);
    void cancel_slicing();

    // Usage of plates just sliced in the editor. Dropped when the file changes before it is hashed.
    void record_plates(const std::string& path, const std::set<int>& expected_plates, const PlateUsage& plates);

    // State for the web page. Queues the files that still have to be read.
    nlohmann::json state(const std::vector<StockSpool>& stock, const std::vector<CatalogColor>& catalog);

    // Blocks until the queued work is done.
    void wait_idle();

private:
    enum class FileStatus { Reading, Ready, NeedsSlicing, Incomplete, Failed, MissingFile };
    struct FileState
    {
        FileStatus                 status = FileStatus::Reading;
        std::string                error;
        std::string                warning;
        std::vector<FilamentUsage> usage;
        bool                       complete = false; // usage covers the whole file
    };

    static std::vector<std::string> list_projects(const std::string& folder);
    FileState                       file_state(const std::string& path) const;
    void                            enqueue_read(const std::string& path);
    void                            read_loop();
    void                            slice_loop();
    void                            load();
    void                            save_locked() const;

    const std::string           m_storage_path;
    const std::string           m_studio_path;
    const std::function<void()> m_on_changed;
    FilamentUsageCache          m_cache;

    mutable std::mutex                 m_mutex;
    std::condition_variable            m_cv;
    bool                               m_stop = false;
    std::set<std::string>              m_library;
    std::map<std::string, int>         m_copies; // of planned files
    ColorOverrides                     m_overrides;
    std::set<std::string>              m_orders;
    std::map<std::string, std::string> m_errors;     // checksum -> why it could not be sliced
    std::map<std::string, std::string> m_unreadable; // path -> why it could not be read

    std::deque<std::function<void()>> m_read_queue;
    std::set<std::string>             m_reading;
    bool                              m_read_busy = false;

    std::deque<std::string> m_slice_queue;
    std::string             m_slicing;
    int                     m_slice_done  = 0;
    int                     m_slice_total = 0;
    std::atomic<bool>       m_cancel{false};

    std::thread m_read_thread;
    std::thread m_slice_thread;
};

}} // namespace Slic3r::GUI

#endif // slic3r_FilamentPlanService_h_
