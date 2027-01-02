#ifndef slic3r_wgtFilaManagerCloudSync_h_
#define slic3r_wgtFilaManagerCloudSync_h_

#include <cstdint>
#include <functional>
#include <string>
#include <vector>
#include "nlohmann/json.hpp"

#include "AmsAutoPushThrottle.h"
#include "wgtFilaManagerStore.h"

namespace Slic3r { namespace GUI {

class wgtFilaManagerCloudClient;
struct FilamentSpool;

class wgtFilaManagerCloudSync {
public:
    struct AmsChangedSpool {
        std::string spool_id;
        std::string tag_uid;
        int64_t     net_weight         {0};
        bool        net_weight_changed {false}; // net_weight 相对上轮是否发生变化
    };

    using AutoPushSummaryFn = std::function<void(const nlohmann::json&)>;

    wgtFilaManagerCloudSync(wgtFilaManagerStore* store, wgtFilaManagerCloudClient* client);
    ~wgtFilaManagerCloudSync() = default;

    void pull_from_cloud();
    void push_spool_to_cloud(const std::string& spool_id);
    void push_update_to_cloud(const std::string& spool_id, const nlohmann::json& local_patch);
    void push_delete_to_cloud(const std::vector<std::string>& spool_ids);
    void fetch_filament_config(std::function<void(const nlohmann::json&)> on_done);

    void notify_ams_synced(const std::vector<AmsChangedSpool>& changed,
                           AmsAutoPushThrottle::DeviceState   device_state);

    void sync_ams_to_cloud(const std::string& dev_id,
                           const std::vector<std::string>& spool_ids);

    void sync_slot_mappings_to_cloud(const std::string& dev_id,
                                     const std::vector<EjectedSlotSnapshot>& ejected);

    void sync_slot_bindings_to_cloud(const std::string& dev_id,
                                     const std::vector<std::string>& spool_ids,
                                     bool is_bind,
                                     std::function<void()> on_done = nullptr);

    void push_all_now();

    AmsAutoPushThrottle&       throttle()       { return m_throttle; }
    const AmsAutoPushThrottle& throttle() const { return m_throttle; }

    void set_on_auto_push_summary(AutoPushSummaryFn fn) { m_on_auto_push_summary = std::move(fn); }

    bool is_syncing() const { return m_syncing; }
    // Spools the cloud reported but did not return in the last pull.
    int  missing_spools() const { return m_missing_spools; }
    bool last_pull_succeeded() const { return m_last_pull_succeeded; }
    int last_pull_error_code() const { return m_last_pull_error_code; }
    const std::string& last_pull_error_message() const { return m_last_pull_error_message; }
    static nlohmann::json spool_to_cloud_json(const FilamentSpool& spool);
    static nlohmann::json spool_to_cloud_update_patch(const nlohmann::json& local_patch);
    static nlohmann::json spool_to_cloud_update_json(const FilamentSpool& spool, const nlohmann::json& local_patch);
    static FilamentSpool cloud_json_to_spool(const nlohmann::json& j);
    // Adds the spools of a response to `all`, skipping known ids. True when another page is needed.
    static bool append_cloud_page(nlohmann::json& all, int& total, const nlohmann::json& response);

private:
    using ListFn  = std::function<void(const nlohmann::json&)>;
    using ErrorFn = std::function<void(int, const std::string&)>;
    void list_all_spools(nlohmann::json collected, ListFn on_ok, ErrorFn on_err);

    wgtFilaManagerStore*       m_store;
    wgtFilaManagerCloudClient* m_client;
    bool                       m_syncing = false;
    bool                       m_last_pull_succeeded = false;
    int                        m_missing_spools = 0;
    int                        m_last_pull_error_code = 0;
    std::string                m_last_pull_error_message;

    AmsAutoPushThrottle        m_throttle;
    AutoPushSummaryFn          m_on_auto_push_summary;
};

}} // namespace Slic3r::GUI

#endif // slic3r_wgtFilaManagerCloudSync_h_
