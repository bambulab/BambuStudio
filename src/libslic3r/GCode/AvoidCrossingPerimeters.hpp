#ifndef slic3r_AvoidCrossingPerimeters_hpp_
#define slic3r_AvoidCrossingPerimeters_hpp_

#include "../libslic3r.h"
#include "../ExPolygon.hpp"
#include "../EdgeGrid.hpp"

#include <map>
#include <unordered_map>
#include <utility>

namespace Slic3r {

// Forward declarations.
class GCode;
class Layer;
class Point;
class PrintObject;

class AvoidCrossingPerimeters
{
public:
    // Routing around the objects vs. inside a single object.
    void        use_external_mp(bool use = true) { m_use_external_mp = use; };
    bool        used_external_mp() { return m_use_external_mp; }
    void        use_external_mp_once()  { m_use_external_mp_once = true; }
    bool        used_external_mp_once() { return m_use_external_mp_once; }
    void        disable_once()          { m_disabled_once = true; }
    bool        disabled_once() const   { return m_disabled_once; }
    void        reset_once_modifiers()  { m_use_external_mp_once = false; m_disabled_once = false; }

    void        init_layer(const Layer &layer);

    Polyline    travel_to(const GCode& gcodegen, const Point& point)
    {
        bool could_be_wipe_disabled;
        return this->travel_to(gcodegen, point, &could_be_wipe_disabled);
    }

    Polyline    travel_to(const GCode& gcodegen, const Point& point, bool* could_be_wipe_disabled);

    struct Boundary {
        // Collection of boundaries used for detection of crossing perimeters for travels
        Polygons                        boundaries;
        // Bounding box of boundaries
        BoundingBoxf                    bbox;
        // Bounding box of boundaries, without and with the travel end points the grid was made to cover.
        BoundingBox                     extents;
        BoundingBox                     grid_extents;
        // Precomputed distances of all points in boundaries
        std::vector<std::vector<float>> boundaries_params;
        // Used for detection of intersection between line and any polygon from boundaries
        EdgeGrid::Grid                  grid;

        void clear()
        {
            boundaries.clear();
            boundaries_params.clear();
        }
    };

    // Cache of the objects' boundaries at one print height, used by get_boundary_external(). A boundary depends on
    // the object's layers and not on where its instances are placed, so it is computed once per height.
    // The height rather than a Layer pointer tells when to start over: GCode::process_layer() switches
    // gcodegen.layer() between the objects' own layers while printing one height.
    struct ObjectBoundaryCache {
        // The object's layer at the print height and the layer below it, null where not used.
        using Key   = std::pair<const Layer *, const Layer *>;
        using Entry = std::pair<const Key, ExPolygons>;
        std::map<Key, ExPolygons>                        by_layers;
        std::unordered_map<const PrintObject *, Entry *> by_object;
        coordf_t                                         built_for_print_z { -1. };
    };

private:
    bool           m_use_external_mp { false };
    // just for the next travel move
    bool           m_use_external_mp_once { false };
    // this flag disables reduce_crossing_wall just for the next travel move
    // we enable it by default for the first travel move in print
    bool           m_disabled_once { true };

    // Lslices offseted by half an external perimeter width. Used for detection if line or polyline is inside of any polygon.
    struct LslicesOffset {
        ExPolygons               expolygons;
        std::vector<BoundingBox> bboxes;
        EdgeGrid::Grid           grid;
    };
    // The entry of m_lslices_offset_cache for the layer passed to init_layer(). Null before the first call.
    const LslicesOffset *m_lslices { nullptr };

    // Results for the layers at the current print height. Copies of an object share their layers and a layer is
    // printed once per filament, so the same layer is often initialized many times.
    coordf_t                                         m_layer_caches_print_z { -1. };
    std::unordered_map<const Layer *, LslicesOffset> m_lslices_offset_cache;
    // Keyed also by whether supports are part of the boundary.
    std::map<std::pair<const Layer *, bool>, Polygons> m_internal_boundary_cache;

    // Store all needed data for travels inside object
    Boundary m_internal;
    // Store all needed data for travels outside object
    Boundary m_external;
    // Print height m_external was built for.
    coordf_t m_external_print_z { -1. };
    // Set by init_layer(): the next external travel checks that m_external matches its print height.
    bool     m_external_unchecked { false };
    ObjectBoundaryCache m_object_boundary_cache;
};

} // namespace Slic3r

#endif // slic3r_AvoidCrossingPerimeters_hpp_
