#ifndef slic3r_HelioDragon_hpp_
#define slic3r_HelioDragon_hpp_

#include <string>
#include <utility>
#include <cstdint>
#include <wx/string.h>
#include <boost/optional.hpp>
#include <boost/filesystem.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/date_time/posix_time/posix_time.hpp>
#include <boost/nowide/cstdio.hpp>

#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <boost/thread.hpp>
#include <wx/event.h>
#include <chrono>

#include "PrintHost.hpp"
#include "libslic3r/ObjectID.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "nlohmann/json.hpp"
#include "../GUI/BackgroundSlicingProcess.hpp"
#include "../GUI/NotificationManager.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "../GUI/GUI_Preview.hpp"
#include "../GUI/Plater.hpp"
#include "HelioRetryPolicy.hpp"
#include "HelioSupportData.hpp"
#include <vector>

namespace Slic3r {

class DynamicPrintConfig;
class Http;
class AppConfig;

// Standalone struct so Plater.hpp can forward-declare it without including this header
struct HelioMaterialInput {
    std::string materialId;
    int slotIndex;    // 0-based filament index (matches gcode M1020 S commands)
    int nozzleIndex;  // 0-based physical nozzle (0=Left/single, 1=Right for H2D)
};

class HelioQuery
{
public:
    using MaterialInput = HelioMaterialInput;
    using SupportedData = HelioSupportedData;
    struct SimulationInput
    {
        float chamber_temp{ -1 };
    };

    struct OptimizationInput
    {
        std::string print_priority;  // Enum value like "SPEED_AND_STRENGTH" (NEW METHOD)
        bool optimize_outerwall{ true };  // OLD METHOD: true = "Speed & Strength", false = "Preserve Surface Finish"
        bool use_old_method{ false };  // Flag: true = use optimizeOuterwall, false = use printPriority
        float chamber_temp{ -1 };
        float min_velocity{ -1 };
        float max_velocity{ -1 };
        float min_volumetric_speed{ -1 };
        float max_volumetric_speed{ -1 };
        std::array<int, 2> layers_to_optimize = { -1, -1 };

        bool isDefault() {
            return  (min_velocity == -1) &&
                    (max_velocity == -1) &&
                    (min_volumetric_speed == -1) &&
                    (max_volumetric_speed == -1);
        }
    };

    struct PresignedURLResult
    {
        unsigned    status{0};
        HelioRetryKind retry_kind{HelioRetryKind::None};
        std::string key;
        std::string mimeType;
        std::string url;
        std::string error;
        std::string trace_id;
    };

    struct UploadFileResult
    {
        bool        success{false};
        std::string error;
        std::string trace_id;
    };

    struct PrintPriorityOption {
        std::string value;        // Enum value: "SPEED_AND_STRENGTH"
        std::string label;        // Display text: "Speed & Strength"
        bool isAvailable{true};   // Whether enabled for this material
        std::string description;  // Tooltip text
    };

    struct GetPrintPriorityOptionsResult {
        bool success{false};
        std::vector<PrintPriorityOption> options;
        std::string error;
        unsigned status{0};
        std::string trace_id;
    };

    struct PollResult {
        std::string status_str;
        int progress{0};
        int sizeKb{0};
        bool success{false};
        unsigned status{0};
        HelioRetryKind retry_kind{HelioRetryKind::None};
        std::string error;
        std::string trace_id;
        std::vector<std::string> errors;
        std::vector<std::string> restrictions;
    };

    struct CreateGCodeResult
    {
        unsigned    status{0};
        bool        success{false};
        std::string name;
        std::string id;
        std::string error;
        vector<std::string> warning_flags;
        vector<std::string> error_flags;
        std::string trace_id;

        // V2 API fields
        float       sizeKb{0.0f};
        std::string status_str;
        float       progress{0.0f};
    };

    struct CreateSimulationResult
    {
        unsigned    status{0};
        bool        success{false};
        std::string name;
        std::string id;
        std::string error;
        std::string trace_id;

        void reset() {
            status  = 0;
            success = false;
            name    = "";
            id      = "";
            error   = "";
            trace_id.clear();
        };
    };

    struct CreateOptimizationResult
    {
        unsigned    status{0};
        bool        success{false};
        std::string name;
        std::string id;
        std::string error;
        std::string trace_id;

        void reset() {
            status  = 0;
            success = false;
            name    = "";
            id      = "";
            error   = "";
            trace_id.clear();
        };
    };

    struct Caveat
    {
        std::string caveatType;
        std::string description;
    };

    struct PrintInfo
    {
        std::string printOutcome;  // "WILL_PRINT", "MAY_PRINT", "LIKELY_FAIL"
        std::string printOutcomeDescription;
        std::string temperatureDirection;  // "NONE", "OVERCOOLING", "OVERHEATING"
        std::string temperatureDirectionDescription;
        std::vector<Caveat> caveats;
    };

    struct SuggestedFix
    {
        std::string category;  // "QUICK", "ADVANCED", "EXPERT"
        std::vector<std::string> extraDetails;
        std::string fix;
        boost::optional<int> orderIndex;
    };

    struct SimulationResult
    {
        boost::optional<PrintInfo> printInfo;
        boost::optional<double> speedFactor;
        std::vector<SuggestedFix> suggestedFixes;
    };

    struct CheckSimulationProgressResult
    {
        unsigned    status{0};
        bool        is_finished{false};
        HelioRetryKind retry_kind{HelioRetryKind::None};
        float       progress{0.0f};
        std::string id;
        std::string name;
        std::string thermal_index_gcode_url;
        std::string error;
        std::string trace_id;
        SimulationResult simulationResult;
    };

    struct CheckOptimizationResult
    {
        unsigned    status{0};
        bool        is_finished{false};
        HelioRetryKind retry_kind{HelioRetryKind::None};
        float       progress{0.0f};
        std::string id;
        std::string name;
        std::string optimized_gcode_url;
        std::string optimized_gcode_with_thermal_indexes_url;
        std::string error;
        std::string trace_id;
        std::string qualityMeanImprovement;
        std::string qualityStdImprovement;
    };

    struct RatingData
    {
        int action = 0;
        std::string qualityMeanImprovement;
        std::string qualityStdImprovement;
    };

    // History feature - Recent runs data structures
    struct OptimizationRun
    {
        std::string id;
        std::string name;
        std::string status;
        std::string gcode_url;
        std::string gcode_key;
        std::string optimized_gcode_url;  // Printable optimized G-code, without preview annotations
        std::string optimized_gcode_with_thermal_indexes_url;  // Thermal index enhanced GCode URL
        std::string printer_id;
        std::string printer_name;
        std::string material_id;
        std::string material_name;
        int number_of_layers{0};
        std::string slicer;
        std::string quality_mean_improvement;  // "HIGH", "LOW", "MEDIUM", etc.
        std::string quality_std_improvement;   // "HIGH", "LOW", "MEDIUM", etc.
        std::chrono::system_clock::time_point timestamp;
    };

    struct SimulationRun
    {
        std::string id;
        std::string name;
        std::string status;
        std::string gcode_url;
        std::string gcode_key;
        std::string thermal_index_gcode_url;  // Thermal index enhanced GCode URL
        std::string printer_id;
        std::string printer_name;
        std::string material_id;
        std::string material_name;
        int number_of_layers{0};
        std::string slicer;
        std::string print_outcome;  // WILL_PRINT, MAY_PRINT, LIKELY_FAIL
        std::chrono::system_clock::time_point timestamp;
    };

    struct GetRecentRunsResult
    {
        bool success{false};
        std::vector<OptimizationRun> optimizations;
        std::vector<SimulationRun> simulations;
        std::string error;
        unsigned status{0};
    };


    static std::string get_helio_api_url();
    static std::string get_helio_pat();
    // URL of a Helio wiki page ("home", "FAQ", ...). The wiki has English and Chinese only:
    // a Chinese UI language (zh_CN, zh_TW, ...) opens /zh/, every other language /en/.
    static std::string wiki_url(const std::string& page, const std::string& language);
    // Same, for the language the UI is shown in.
    static std::string wiki_url(const std::string& page);
    static void set_helio_pat(std::string pat);
    static bool request_supported_data(const std::string& helio_api_url,
                                       const std::string& helio_api_key,
                                       bool force_refresh = false);
    static SupportDataCatalogPairView supported_data_view();
    static void shutdown_background_requests();
    static void request_pat_token(std::function<void(std::string)> func);
    static void optimization_feedback(const std::string helio_api_url, const std::string helio_api_key, std::string optimization_id, float rating, std::string comment);
    static PresignedURLResult create_presigned_url(const std::string helio_api_url, const std::string helio_api_key);
    static UploadFileResult   upload_file_to_presigned_url(const std::string file_path_string, const std::string upload_url,
                                                               const std::function<bool()>& is_canceled = {});

    static PollResult poll_gcode_status(const std::string& helio_api_url,
                                        const std::string& helio_api_key,
                                        const std::string& gcode_id);

    // createGcodeV3: per-slot materials, the only Helio request path
    static CreateGCodeResult  create_gcode_v3(const std::string key,
                                              const std::string helio_api_url,
                                              const std::string helio_api_key,
                                              const std::string printer_id,
                                              const std::vector<MaterialInput>& materials,
                                              bool isMultiColor, bool isMultiMaterial,
                                              const std::string idempotency_key = std::string(),
                                              std::function<bool()> should_cancel = nullptr);

    static void request_print_priority_options(
        const std::string& helio_api_url,
        const std::string& helio_api_key,
        const std::string& material_id,
        std::function<void(GetPrintPriorityOptionsResult)> callback,
        bool is_multi_material
    );

    static std::vector<PrintPriorityOption> get_cached_print_priority_options(
        const std::string& material_id,
        bool is_multi_material
    );

    static void clear_print_priority_cache();
    // Token or region change: drops the cached printer/material data and print
    // priorities at once, and revokes a support-data load in flight.
    static void invalidate_account_scoped_caches();

    /*for helio simulation*/
    static CreateSimulationResult create_simulation(const std::string helio_api_url,
                                                    const std::string helio_api_key,
                                                    const std::string gcode_id,
                                                    SimulationInput sinput,
                                                    const std::string job_name = std::string(),
                                                    const std::string idempotency_key = std::string(),
                                                    std::function<bool()> should_cancel = nullptr);

    static void stop_simulation(const std::string helio_api_url,
                                                  const std::string helio_api_key,
                                                  const std::string simulation_id);

    static CheckSimulationProgressResult check_simulation_progress(const std::string helio_api_url,
                                                                   const std::string helio_api_key,
                                                                   const std::string simulation_id);


    /*for helio optimization*/
    static CreateOptimizationResult create_optimization(const std::string helio_api_url,
                                                        const std::string helio_api_key,
                                                        const std::string gcode_id,
                                                        OptimizationInput oinput,
                                                        const std::string job_name = std::string(),
                                                        const std::string idempotency_key = std::string(),
                                                        std::function<bool()> should_cancel = nullptr);

    static void stop_optimization(const std::string helio_api_url,
                                            const std::string helio_api_key,
                                            const std::string optimization_id);

    static CheckOptimizationResult check_optimization_progress(const std::string helio_api_url,
                                                               const std::string helio_api_key,
                                                               const std::string optimization_id);


    static std::string create_optimization_default_get(const std::string helio_api_url, const std::string helio_api_key, const std::string gcode_id);


    static std::string generate_default_optimization_query(const std::string& gcode_id);
    static std::string generate_simulation_graphql_query(const std::string& gcode_id, 
                                                         float temperatureStabilizationHeight = -1, 
                                                         float airTemperatureAboveBuildPlate = -1,
                                                         float stabilizedAirTemperature = -1,
                                                         const std::string& job_name = std::string(),
                                                         bool enableWarpingAnalysis = false);

    static std::string generate_optimization_graphql_query(const std::string& gcode_id,
                                                           const std::string& printPriority,
                                                           bool optimizeOuterwall,
                                                           bool useOldMethod,
                                                           float temperatureStabilizationHeight = -1,
                                                           float airTemperatureAboveBuildPlate = -1,
                                                           float stabilizedAirTemperature = -1,
                                                           double minVelocity = -1,
                                                           double maxVelocity = -1,
                                                           double minExtruderFlowRate = -1,
                                                           double maxExtruderFlowRate = -1,
                                                           int layersToOptimizeStart = -1,
                                                           int layersToOptimizeEnd = -1,
                                                           const std::string& job_name = std::string(),
                                                           bool enableWarpingAnalysis = false);
    static std::string generateTimestampedString()
    {
        // Get the current UTC time
        boost::posix_time::ptime now = boost::posix_time::second_clock::universal_time();

        // Format as ISO 8601 (e.g., "2025-03-12T14:23:45")
        std::string iso_datetime = boost::posix_time::to_iso_extended_string(now);

        // Combine with your desired prefix
        return "BambuSlicer " + iso_datetime;
    }

    static std::map<std::pair<std::string, int>, std::vector<PrintPriorityOption>> global_print_priority_cache;
    static std::string last_simulation_trace_id;
    static std::string last_optimization_trace_id;
    static double convert_speed(float mm_per_second);
    static double convert_volume_speed(float mm3_per_second);

    /*user*/
    static void request_remaining_optimizations(const std::string& helio_api_url, const std::string& helio_api_key,
        std::function<void(int times, int addons, const std::string& subscription_name, bool free_trial_eligible, bool is_free_trial_active, bool is_free_trial_claimed)> func);

    /*history*/
    static GetRecentRunsResult get_recent_runs(const std::string& helio_api_url, const std::string& helio_api_key);
    static std::chrono::system_clock::time_point parse_timestamp_from_name(const std::string& name);
};

// Per-plate Helio result storage
struct HelioPlateResult {
    int action{-1};  // -1=none, 0=simulation, 1=optimization

    // The annotated preview path is owned by GCodeProcessorResult::filename;
    // this separate path is the annotation-free file for export and upload.
    std::string printable_gcode_path;

    // Simulation data
    HelioQuery::SimulationResult simulation_result;
    int original_print_time_seconds{0};

    // Optimization data
    int optimized_print_time_seconds{0};
    std::string quality_mean_improvement;
    std::string quality_std_improvement;

    bool is_valid{false};

    void clear() {
        action = -1;
        printable_gcode_path.clear();
        simulation_result = HelioQuery::SimulationResult();
        original_print_time_seconds = 0;
        optimized_print_time_seconds = 0;
        quality_mean_improvement.clear();
        quality_std_improvement.clear();
        is_valid = false;
    }

    bool has_result() const { return is_valid && action >= 0; }
};

class HelioBackgroundProcess
{
public:
    enum State {
        // m_thread  is not running yet, or it did not reach the STATE_IDLE yet (it does not wait on the condition yet).
        STATE_INITIAL = 0,
        STATE_STARTED,
        STATE_RUNNING,
        STATE_FINISHED,
        STATE_CANCELED,
    };

private:
    State         m_state { STATE_INITIAL };
    std::uint64_t m_action_generation { 0 };
    bool          m_worker_completed { true };

    // Captured on the UI thread before the worker starts.
    ObjectID      m_source_plate_id;
    size_t        m_source_slice_epoch { 0 };
    std::string   m_source_printer_preset;
    Vec3d         m_source_origin { Vec3d::Zero() };
    float         m_source_print_time { 0.f };
    decltype(PrintEstimatedStatistics::Mode::roles_times) m_source_roles_times;
    decltype(GCodeProcessorResult::nozzle_group_result) m_source_nozzle_group;
    decltype(GCodeProcessorResult::used_filaments) m_source_filaments;
    decltype(GCodeProcessorResult::filament_change_sequence) m_source_filament_changes;
    decltype(GCodeProcessorResult::nozzle_change_sequence) m_source_nozzle_changes;
public:
    std::mutex              m_mutex;
    std::condition_variable m_condition;
    boost::thread           m_thread;
    std::string             helio_origin_key;
    std::string             helio_api_key;
    std::string             helio_api_url;
    std::string             printer_id;
    std::vector<HelioQuery::MaterialInput> materials;
    bool                    is_multi_color{false};
    bool                    is_multi_material{false};

    int                     action{-1}; // 0=simulation, 1=optimization

    /*task data*/
    HelioQuery::CreateSimulationResult current_simulation_result;
    HelioQuery::CreateOptimizationResult current_optimization_result;

    // Stored results for showing summary dialog later
    // -1=none, 0=simulation, 1=optimization
    int last_action{-1};
    
    // Simulation result data
    HelioQuery::SimulationResult last_simulation_result;
    int last_original_print_time_seconds{0};
    
    // Optimization result data
    int last_optimized_print_time_seconds{0};
    std::string last_quality_mean_improvement;
    std::string last_quality_std_improvement;

    // Clear stored simulation/optimization result (call when re-slicing)
    void clear_last_simulation_result() {
        last_action = -1;
        last_simulation_result = HelioQuery::SimulationResult();
        last_original_print_time_seconds = 0;
        last_optimized_print_time_seconds = 0;
        last_quality_mean_improvement.clear();
        last_quality_std_improvement.clear();
    }

    //for user input
    HelioQuery::SimulationInput         simulation_input_data;
    HelioQuery::OptimizationInput       optimization_input_data;

    Slic3r::GCodeProcessorResult* m_gcode_result{nullptr};
    std::string                   m_input_gcode_path;
    Slic3r::GCodeProcessor        m_gcode_processor;
    Slic3r::GUI::Preview*         m_preview;
    std::function<void()>         m_update_function;

    void set_action(int ac)
    {
        action = ac;
    }

    void set_simulation_input_data(HelioQuery::SimulationInput data)
    {
        simulation_input_data = data;
    }

    void set_optimization_input_data(HelioQuery::OptimizationInput data)
    {
        optimization_input_data = data;
    }

    void stop();

    bool is_running()
    {
        m_mutex.lock();
        bool running_state = (m_state == STATE_STARTED || m_state == STATE_RUNNING);
        m_mutex.unlock();

        return running_state;
    }

    bool was_canceled();
    bool is_action_current(std::uint64_t generation);
    // UI-thread checks for queued results and printer changes.
    bool is_source_plate() const;
    bool has_printer_changed() const;
    bool is_action_for_current_slice(std::uint64_t generation);


    void set_state(State state);

    State get_state()
    {
        m_mutex.lock();
        auto state = m_state;
        m_mutex.unlock();

        return state;
    }

    void stop_current_helio_action();
    void feedback_current_helio_action(float rating, std::string commend);
    void clear_helio_file_cache();

    void helio_threaded_process_start(std::mutex&                                slicing_mutex,
                                      std::condition_variable&                   slicing_condition,
                                      BackgroundSlicingProcess::State&           slicing_state,
                                      std::unique_ptr<GUI::NotificationManager>& notification_manager);

    bool helio_thread_start(std::mutex&                                slicing_mutex,
                            std::condition_variable&                   slicing_condition,
                            BackgroundSlicingProcess::State&           slicing_state,
                            std::unique_ptr<GUI::NotificationManager>& notification_manager);

    // Invalidates the prior action and reaps it only after it has completed.
    // Returns false immediately while a previous worker is still stopping.
    bool begin_action();

    ~HelioBackgroundProcess()
    {
        stop();
        if (m_thread.joinable())
            m_thread.join();
        m_gcode_result = nullptr;
    }

    // Per-slot materials (createGcodeV3)
    bool init(std::string                   api_key,
              std::string                   api_url,
              std::string                   printer_id,
              const std::vector<HelioQuery::MaterialInput>& materials,
              bool                          is_multi_color,
              bool                          is_multi_material,
              Slic3r::GCodeProcessorResult* gcode_result,
              std::string                   input_gcode_path,
              Slic3r::GUI::Preview*         preview,
              std::function<void()>         function)
    {
        if (!begin_action())
            return false;
        m_gcode_processor.reset();
        helio_origin_key       = api_key;
        helio_api_key          = "Bearer " + api_key;
        helio_api_url          = api_url;
        this->printer_id       = printer_id;
        this->materials        = materials;
        this->is_multi_color   = is_multi_color;
        this->is_multi_material = is_multi_material;
        m_gcode_result         = gcode_result;
        m_input_gcode_path     = std::move(input_gcode_path);
        m_preview              = preview;
        m_update_function      = function;
        return true;
    }


    void reset()
    {
        stop();
        boost::thread completed_thread;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_thread.joinable() && m_worker_completed)
                completed_thread.swap(m_thread);
            else if (m_thread.joinable())
                return;
        }
        if (completed_thread.joinable())
            completed_thread.join();
        m_gcode_processor.reset();
        m_gcode_result = nullptr;
    }
    void set_helio_api_key(std::string api_key);
    void set_gcode_result(Slic3r::GCodeProcessorResult* gcode_result);
    void create_simulation_step(HelioQuery::CreateGCodeResult create_gcode_res, std::unique_ptr<GUI::NotificationManager>& notification_manager);
    void create_optimization_step(HelioQuery::CreateGCodeResult create_gcode_res, std::unique_ptr<GUI::NotificationManager>& notification_manager);
    void save_downloaded_gcodes_and_load_preview(std::string                                preview_download_url,
                                                 std::string                                preview_gcode_path,
                                                 std::string                                printable_download_url,
                                                 std::string                                printable_gcode_path,
                                                 std::string                                tmp_path,
                                                std::unique_ptr<GUI::NotificationManager>& notification_manager,
                                                HelioQuery::RatingData                    rating_data);

    std::string artifact_generation_suffix();

    std::string create_path_for_simulated_gcode(std::string unsimulated_gcode_path)
    {
        boost::filesystem::path p(unsimulated_gcode_path);

        if (!p.has_filename()) {
            throw std::runtime_error("Invalid path: No filename present.");
        }

        boost::filesystem::path parent       = p.parent_path();
        std::string             new_filename = "simulated_" + artifact_generation_suffix() + "_" + p.filename().string();

        return (parent / new_filename).string();
    }

    std::string create_path_for_optimization_gcode(std::string unoptimized_gcode_path)
    {
        boost::filesystem::path p(unoptimized_gcode_path);

        if (!p.has_filename()) {
            throw std::runtime_error("Invalid path: No filename present.");
        }

        boost::filesystem::path parent = p.parent_path();
        std::string             new_filename = "optimized_" + artifact_generation_suffix() + "_" + p.filename().string();

        return (parent / new_filename).string();
    }

    std::string create_path_for_thermal_gcode(std::string printable_gcode_path)
    {
        boost::filesystem::path p(printable_gcode_path);
        if (!p.has_filename())
            throw std::runtime_error("Invalid path: No filename present.");
        return (p.parent_path() / ("thermal_" + p.filename().string())).string();
    }

    void load_helio_file_to_viewer(std::string preview_path, std::string printable_path, std::string tmp_path,
                                   HelioQuery::RatingData rating_data);
};
} // namespace Slic3r
#endif
