#include "Layer.hpp"
#include "ClipperUtils.hpp"
#include "Print.hpp"
#include "Fill/Fill.hpp"
#include "ShortestPath.hpp"
#include "SVG.hpp"
#include "BoundingBox.hpp"
#include "libslic3r/AABBTreeLines.hpp"
#include "PerimeterGenerator.hpp"
#include "Algorithm/LineSegmentation/LineSegmentation.hpp"
#include "libslic3r/Log.hpp"
static const int Continuitious_length = scale_(0.01);
static const int dist_scale_threshold = 1.2;

namespace Slic3r {

Layer::~Layer()
{
    this->lower_layer = this->upper_layer = nullptr;
    for (LayerRegion *region : m_regions)
        delete region;
    m_regions.clear();
}

// Test whether whether there are any slices assigned to this layer.
bool Layer::empty() const
{
	for (const LayerRegion *layerm : m_regions)
        if (layerm != nullptr && ! layerm->slices.empty())
            // Non empty layer.
            return false;
    return true;
}

LayerRegion* Layer::add_region(const PrintRegion *print_region)
{
    m_regions.emplace_back(new LayerRegion(this, print_region));
    return m_regions.back();
}
void Layer::apply_auto_circle_compensation()
{
    for (LayerRegion *layerm : m_regions) {
        layerm->auto_circle_compensation(layerm->slices, this->object()->get_auto_circle_compenstaion_params(), scale_(this->object()->config().circle_compensation_manual_offset));
    }
}

// merge all regions' slices to get islands
void Layer::make_slices()
{
    ExPolygons slices;
    if (m_regions.size() == 1) {
        // optimization: if we only have one region, take its slices
        slices = to_expolygons(m_regions.front()->slices.surfaces);
    } else {
        Polygons slices_p;
        for (LayerRegion *layerm : m_regions)
            polygons_append(slices_p, to_polygons(layerm->slices.surfaces));
        slices = union_safety_offset_ex(slices_p);
    }

    this->lslices.clear();
    this->lslices.reserve(slices.size());

    // prepare ordering points
    Points ordering_points;
    ordering_points.reserve(slices.size());
    for (const ExPolygon &ex : slices)
        ordering_points.push_back(ex.contour.first_point());

    // sort slices
    std::vector<Points::size_type> order = chain_points(ordering_points);

    // populate slices vector
    for (size_t i : order)
        this->lslices.emplace_back(std::move(slices[i]));
}

static inline bool layer_needs_raw_backup(const Layer *layer)
{
    // BBS: backup raw slice for generating support
    //return ! (layer->regions().size() == 1 && (layer->id() > 0 || layer->object()->config().elefant_foot_compensation.value == 0));
    return true;
}

void Layer::backup_untyped_slices()
{
    if (layer_needs_raw_backup(this)) {
        for (LayerRegion *layerm : m_regions) {
            layerm->raw_slices = to_expolygons(layerm->slices.surfaces);
            layerm->raw_counter_circle_compensation.clear();
            layerm->raw_holes_circle_compensation.clear();
            for (Surface &surface : layerm->slices.surfaces) {
                layerm->raw_counter_circle_compensation.push_back(surface.counter_circle_compensation);
                layerm->raw_holes_circle_compensation.push_back(surface.holes_circle_compensation);
            }
        }
    } else {
        assert(m_regions.size() == 1);
        m_regions.front()->raw_slices.clear();
        m_regions.front()->raw_counter_circle_compensation.clear();
        m_regions.front()->raw_holes_circle_compensation.clear();
    }
}

void Layer::restore_untyped_slices()
{
    if (layer_needs_raw_backup(this)) {
        for (LayerRegion *layerm : m_regions) {
            layerm->slices.set(layerm->raw_slices, stInternal);
            int surface_idx = 0;
            for (Surface &surface : layerm->slices.surfaces) {
                if (surface_idx < layerm->raw_counter_circle_compensation.size()
                    && surface_idx < layerm->raw_holes_circle_compensation.size()) {
                    surface.counter_circle_compensation = layerm->raw_counter_circle_compensation[surface_idx];
                    surface.holes_circle_compensation   = layerm->raw_holes_circle_compensation[surface_idx];
                }
            }
        }
    } else {
        assert(m_regions.size() == 1);
        m_regions.front()->slices.set(this->lslices, stInternal);
        if (0 < m_regions.front()->raw_counter_circle_compensation.size()
            && 0 < m_regions.front()->raw_holes_circle_compensation.size()
            && 0 < m_regions.front()->slices.surfaces.size()) {
            m_regions.front()->slices.surfaces.front().counter_circle_compensation = m_regions.front()->raw_counter_circle_compensation.front();
            m_regions.front()->slices.surfaces.front().holes_circle_compensation   = m_regions.front()->raw_holes_circle_compensation.front();
        }
    }
}

// Similar to Layer::restore_untyped_slices()
// To improve robustness of detect_surfaces_type() when reslicing (working with typed slices), see GH issue #7442.
// Only resetting layerm->slices if Slice::extra_perimeters is always zero or it will not be used anymore
// after the perimeter generator.
void Layer::restore_untyped_slices_no_extra_perimeters()
{
    if (layer_needs_raw_backup(this)) {
        for (LayerRegion *layerm : m_regions)
            //BBS: remove extra_perimeters. Always false
        	//if (! layerm->region().config().extra_perimeters.value)
            	layerm->slices.set(layerm->raw_slices, stInternal);
    } else {
    	assert(m_regions.size() == 1);
    	LayerRegion *layerm = m_regions.front();
    	// This optimization is correct, as extra_perimeters are only reused by prepare_infill() with multi-regions.
        //if (! layerm->region().config().extra_perimeters.value)
        	layerm->slices.set(this->lslices, stInternal);
    }
}

ExPolygons Layer::merged(float offset_scaled) const
{
	assert(offset_scaled >= 0.f);
    // If no offset is set, apply EPSILON offset before union, and revert it afterwards.
	float offset_scaled2 = 0;
	if (offset_scaled == 0.f) {
		offset_scaled  = float(  EPSILON);
		offset_scaled2 = float(- EPSILON);
    }
    Polygons polygons;
	for (LayerRegion *layerm : m_regions) {
		const PrintRegionConfig &config = layerm->region().config();
		// Our users learned to bend Slic3r to produce empty volumes to act as subtracters. Only add the region if it is non-empty.
		if (config.bottom_shell_layers > 0 || config.top_shell_layers > 0 || config.sparse_infill_density > 0. || config.wall_loops > 0)
			append(polygons, offset(layerm->slices.surfaces, offset_scaled));
	}
    ExPolygons out = union_ex(polygons);
	if (offset_scaled2 != 0.f)
		out = offset_ex(out, offset_scaled2);
    return out;
}

// If there is any incompatibility, the walls of the regions have to be generated separately.
bool Layer::has_compatible_wall_geometry(const PrintRegionConfig &config, const PrintRegionConfig &other_config)
{
    if (config.wall_filament != other_config.wall_filament)
        return false;
    // Gap fill is only generated if its speed is not zero.
    const size_t config_idx = get_process_config_idx(config.wall_filament - 1);
    if ((config.gap_infill_speed.get_at(config_idx) > 0) != (other_config.gap_infill_speed.get_at(config_idx) > 0))
        return false;
    return config.wall_loops == other_config.wall_loops
           && config.wall_sequence == other_config.wall_sequence
           && config.detect_overhang_wall == other_config.detect_overhang_wall
           && config.filter_out_gap_fill.value == other_config.filter_out_gap_fill.value
           && config.opt_serialize("inner_wall_line_width") == other_config.opt_serialize("inner_wall_line_width")
           && config.opt_serialize("outer_wall_line_width") == other_config.opt_serialize("outer_wall_line_width")
           && config.detect_thin_wall == other_config.detect_thin_wall
           // The following options never split the walls alone, but they shall not get lost if the regions differ by speed.
           && (has_compatible_layer_regions(config, other_config)
               || (config.enable_overhang_speed == other_config.enable_overhang_speed
                   && config.bridge_flow == other_config.bridge_flow
                   && config.precise_outer_wall == other_config.precise_outer_wall
                   && config.alternate_extra_wall == other_config.alternate_extra_wall
                   && config.counterbore_hole_bridging == other_config.counterbore_hole_bridging));
}

// If there is any incompatibility, separate LayerRegions have to be created.
bool Layer::has_compatible_layer_regions(const PrintRegionConfig &config, const PrintRegionConfig &other_config)
{
    return config.wall_filament == other_config.wall_filament
           && config.wall_loops == other_config.wall_loops
           && config.wall_sequence == other_config.wall_sequence
           && config.inner_wall_speed.get_at(get_process_config_idx(config.wall_filament - 1)) == other_config.inner_wall_speed.get_at(get_process_config_idx(config.wall_filament - 1))
           && config.outer_wall_speed.get_at(get_process_config_idx(config.wall_filament - 1)) == other_config.outer_wall_speed.get_at(get_process_config_idx(config.wall_filament - 1))
           && config.gap_infill_speed.get_at(get_process_config_idx(config.wall_filament - 1)) == other_config.gap_infill_speed.get_at(get_process_config_idx(config.wall_filament - 1))
           && config.bridge_speed.get_at(get_process_config_idx(config.wall_filament - 1)) == other_config.bridge_speed.get_at(get_process_config_idx(config.wall_filament - 1))
           && config.detect_overhang_wall == other_config.detect_overhang_wall
           && config.filter_out_gap_fill.value == other_config.filter_out_gap_fill.value
           && config.opt_serialize("inner_wall_line_width") == other_config.opt_serialize("inner_wall_line_width")
           && config.opt_serialize("outer_wall_line_width") == other_config.opt_serialize("outer_wall_line_width")
           && config.detect_thin_wall == other_config.detect_thin_wall
           && config.infill_wall_overlap == other_config.infill_wall_overlap
           && config.override_filament_scarf_seam_setting == other_config.override_filament_scarf_seam_setting
           && config.seam_slope_type == other_config.seam_slope_type
           && config.seam_slope_start_height == other_config.seam_slope_start_height
           && config.seam_slope_gap == other_config.seam_slope_gap
           && config.seam_slope_min_length == other_config.seam_slope_min_length
           && config.seam_slope_conditional == other_config.seam_slope_conditional
           && config.seam_slope_entire_loop == other_config.seam_slope_entire_loop
           && config.seam_slope_steps == other_config.seam_slope_steps
           && config.seam_slope_inner_walls == other_config.seam_slope_inner_walls
           && (this->id() != 0 || config.initial_layer_flow_ratio == other_config.initial_layer_flow_ratio);
}

// Mark the parts of walls or gap fills lying inside of the given regions, so that they are printed with the config of that region.
static void assign_extrusions_to_regions(ExtrusionEntityCollection &collection, const std::vector<ExPolygons> &areas, const std::vector<int> &region_ids)
{
    auto split_paths = [&areas, &region_ids](ExtrusionPaths &paths) {
        ExtrusionPaths out;
        for (const ExtrusionPath &path : paths) {
            // Merge segments shorter than the extrusion width with their neighbor.
            const double min_length = scale_(path.width);
            Algorithm::LineSegmentation::PolylineSegments segments;
            for (auto &segment : Algorithm::LineSegmentation::polyline_segmentation(path.polyline, areas)) {
                segment.polyline.remove_duplicate_points();
                if (segment.polyline.size() < 2)
                    continue;
                if (! segments.empty()) {
                    auto        &last        = segments.back();
                    const double last_length = last.polyline.length();
                    const double length      = segment.polyline.length();
                    if (last.clip_idx == segment.clip_idx || last_length < min_length || length < min_length) {
                        if (length > last_length)
                            last.clip_idx = segment.clip_idx;
                        last.polyline.append(std::move(segment.polyline));
                        continue;
                    }
                }
                segments.emplace_back(std::move(segment));
            }
            if (segments.empty())
                out.emplace_back(path);
            for (auto &segment : segments) {
                segment.polyline.remove_duplicate_points();
                out.emplace_back(std::move(segment.polyline), path);
                if (segment.clip_idx > 0)
                    out.back().set_region_id(region_ids[segment.clip_idx - 1]);
            }
        }
        paths = std::move(out);
    };

    for (ExtrusionEntity *&entity : collection.entities) {
        if (auto *children = dynamic_cast<ExtrusionEntityCollection*>(entity))
            assign_extrusions_to_regions(*children, areas, region_ids);
        else if (auto *loop = dynamic_cast<ExtrusionLoop*>(entity))
            split_paths(loop->paths);
        else if (auto *multipath = dynamic_cast<ExtrusionMultiPath*>(entity))
            split_paths(multipath->paths);
        else if (auto *path = dynamic_cast<ExtrusionPath*>(entity)) {
            ExtrusionPaths paths { *path };
            split_paths(paths);
            if (paths.size() == 1)
                path->set_region_id(paths.front().get_region_id());
            else {
                auto *split = new ExtrusionMultiPath(paths);
                if (! path->can_reverse())
                    split->set_reverse();
                delete entity;
                entity = split;
            }
        }
    }
}

// Here the perimeters are created cummulatively for all layer regions sharing the same parameters influencing the perimeters.
// The perimeter paths and the thin fills (ExtrusionEntityCollection) are assigned to the first compatible layer region.
// The resulting fill surface is split back among the originating regions.
void Layer::make_perimeters()
{
    BOOST_LOG_TRIVIAL(trace) << "Generating perimeters for layer " << this->id();
    // keep track of regions whose perimeters we have already generated
    std::vector<unsigned char> done(m_regions.size(), false);
    auto same_merge_patches = [](const LayerRegion *lhs, const LayerRegion *rhs) {
        const bool lhs_merged = ! lhs->adaptive_merge_patches.empty();
        const bool rhs_merged = ! rhs->adaptive_merge_patches.empty();
        if (lhs_merged != rhs_merged)
            return false;
        if (! lhs_merged)
            return true;
        // A layer may carry both markers of a slab above and a local group top of its own. The group top
        // of a secondary region would be lost in a shared pass, so any extruding group top forbids it.
        auto has_extruding_group_top = [](const LayerRegion *layerm) {
            return std::any_of(layerm->adaptive_merge_patches.begin(), layerm->adaptive_merge_patches.end(),
                               [](const AdaptiveMergePatch &patch) { return patch.group_top && ! patch.area().empty(); });
        };
        if (has_extruding_group_top(lhs) || has_extruding_group_top(rhs))
            return false;
        const AdaptiveMergePatch &a = lhs->adaptive_merge_patches.front();
        const AdaptiveMergePatch &b = rhs->adaptive_merge_patches.front();
        if (a.bottom_idx != b.bottom_idx || a.top_idx != b.top_idx || a.group_top != b.group_top)
            return false;
        // A layer swallowed by the band above it extrudes nothing, so its regions can share one shell
        // discovery pass. A group top clips against the contour it retained, which no two regions share.
        return ! a.group_top;
    };

    // Parts that limit color penetration to themselves cast no shadow on the other parts
    // below them, but still cover their own material: use the shadow-free upper coverage
    // so top-only walls are not drawn around their footprint on the layer underneath.
    ExPolygons        no_shadow_upper_slices;
    const ExPolygons *no_shadow_upper_ptr = nullptr;
    if (this->upper_layer != nullptr && ! this->part_limited_transparent.empty() && ! m_regions.empty()) {
        const float opening_r = m_regions.front()->flow(frExternalPerimeter).scaled_width() / 10.f;
        no_shadow_upper_slices = opening_ex(
            diff_ex(this->upper_layer->lslices, this->part_limited_transparent, ApplySafetyOffset::Yes),
            opening_r);
        no_shadow_upper_ptr = &no_shadow_upper_slices;
    }

    for (LayerRegionPtrs::iterator layerm = m_regions.begin(); layerm != m_regions.end(); ++ layerm) {
        const bool has_first_band_source = std::any_of(
            (*layerm)->adaptive_merge_patches.begin(), (*layerm)->adaptive_merge_patches.end(),
            [](const AdaptiveMergePatch &patch) {
                return patch.group_top && patch.bottom_idx == 0 && ! patch.area().empty();
            });
        if ((*layerm)->slices.empty() && ! has_first_band_source) {
 			(*layerm)->perimeters.clear();
 			(*layerm)->fills.clear();
 			(*layerm)->thin_fills.clear();
    	} else {
	        size_t region_id = layerm - m_regions.begin();
	        if (done[region_id])
	            continue;
	        BOOST_LOG_TRIVIAL(trace) << "Generating perimeters for layer " << this->id() << ", region " << region_id;
	        done[region_id] = true;
	        const PrintRegionConfig &config = (*layerm)->region().config();

	        // find compatible regions
            LayerRegionPtrs layerms;
            layerms.push_back(*layerm);

            PerimeterRegions perimeter_regions;
            for (LayerRegionPtrs::const_iterator it = layerm + 1; it != m_regions.end(); ++it) {
                if ((*it)->slices.empty())
                    continue;

                LayerRegion* other_layerm = *it;
                const size_t next_region_id = std::distance(m_regions.cbegin(), it);
                const PrintRegionConfig &other_config = other_layerm->region().config();
                if (!has_compatible_wall_geometry(config, other_config))
                    continue;
                if ((*layerm)->region().gradient_volume_id() != other_layerm->region().gradient_volume_id())
                    continue;
                // A shared perimeter pass can only honor the merge plan of its front region.
                if (! same_merge_patches(*layerm, other_layerm))
                    continue;

                other_layerm->perimeters.clear();
                other_layerm->fills.clear();
                other_layerm->thin_fills.clear();
                // layer_region_ids.push_back(next_region_id);
                layerms.push_back(other_layerm);
                done[it - m_regions.begin()] = true;

                if (!PerimeterRegion::has_compatible_perimeter_regions(config, other_config)) {
                    perimeter_regions.emplace_back(*other_layerm);
                }
            }

            // BBS multi-diameter adaptive layer height: a region inside a band is extruded on the group top
            // only, at the height of the whole band. The layers below it are dropped, not merged into it.
            auto generate_region_perimeters = [&](LayerRegion *lm, const SurfaceCollection &src,
                                                  SurfaceCollection *out_fill, ExPolygons *out_no_overlap) {
                if (lm->adaptive_merge_patches.empty()) {
                    lm->make_perimeters(src, perimeter_regions, out_fill, out_no_overlap, this->loop_nodes,
                                        0., true, nullptr, no_shadow_upper_ptr);
                    return;
                }

                const auto group_top_patch = std::find_if(
                    lm->adaptive_merge_patches.begin(), lm->adaptive_merge_patches.end(),
                    [](const AdaptiveMergePatch &patch) { return patch.group_top; });
                if (group_top_patch == lm->adaptive_merge_patches.end()) {
                    // Swallowed by the group top, so nothing is extruded here. The fill surfaces still have
                    // to pass through shell discovery, otherwise a solid layer inside the band disappears
                    // before combine_adaptive_infill() can promote it.
                    lm->make_perimeters(src, perimeter_regions, out_fill, out_no_overlap,
                                        this->loop_nodes, 0., true, nullptr, no_shadow_upper_ptr, true);
                    return;
                }

                // All local boundary pieces share this fixed group top, so their ceiling is identical.
                ExPolygons upper_slices_storage;
                const ExPolygons *upper_slices = nullptr;
                const size_t top_idx = group_top_patch->top_idx;
                if (top_idx + 1 < this->object()->layer_count()) {
                    // The next physical layer may be swallowed by another adaptive band. Build the
                    // footprint that band will actually extrude so top-only walls see the real ceiling.
                    const Layer *upper_layer = this->object()->get_layer(int(top_idx + 1));
                    Polygons upper_footprint;
                    for (const LayerRegion *upper_region : upper_layer->regions()) {
                        if (upper_region->adaptive_merge_patches.empty()) {
                            polygons_append(upper_footprint, to_polygons(upper_region->slices.surfaces));
                        } else {
                            for (const AdaptiveMergePatch &upper_patch : upper_region->adaptive_merge_patches)
                                polygons_append(upper_footprint, to_polygons(upper_patch.area()));
                        }
                    }
                    upper_slices_storage = union_ex(upper_footprint);
                    // Same shadow-free coverage as the regular path above.
                    if (const ExPolygons &transparent_above_top = this->object()->get_layer(int(top_idx))->part_limited_transparent;
                        ! transparent_above_top.empty()) {
                        const float opening_r = lm->flow(frExternalPerimeter).scaled_width() / 10.f;
                        upper_slices_storage = opening_ex(
                            diff_ex(upper_slices_storage, transparent_above_top, ApplySafetyOffset::Yes),
                            opening_r);
                    }
                    upper_slices = &upper_slices_storage;
                }

                bool generated = false;
                for (const AdaptiveMergePatch &patch : lm->adaptive_merge_patches) {
                    if (! patch.group_top || patch.area().empty())
                        continue;

                    SurfaceCollection core_slices;
                    const SurfaceCollection &patch_source = patch.bottom_idx == 0 ?
                        this->object()->get_layer(0)->get_region(region_id)->slices : src;
                    for (const Surface &s : patch_source.surfaces)
                        for (ExPolygon &e : intersection_ex(ExPolygons{ s.expolygon }, patch.area()))
                            core_slices.surfaces.emplace_back(s, std::move(e));
                    if (core_slices.surfaces.empty())
                        continue;

                    // Each local piece rests immediately above its own obstruction. A suppressed orphan there is
                    // sliced but not extruded, so the walls over it overhang.
                    const ExPolygons *lower_slices = nullptr;
                    ExPolygons        lower_storage;
                    if (patch.bottom_idx > 0) {
                        const Layer     *lower   = this->object()->get_layer(int(patch.bottom_idx - 1));
                        const ExPolygons dropped = adaptive_suppressed_orphan_area(*lower);
                        if (dropped.empty())
                            lower_slices = &lower->lslices;
                        else {
                            lower_storage = diff_ex(lower->lslices, dropped);
                            lower_slices  = &lower_storage;
                        }
                    }
                    lm->make_perimeters(core_slices, perimeter_regions, out_fill, out_no_overlap,
                                        this->loop_nodes, patch.merged_height, ! generated,
                                        lower_slices, upper_slices, false, patch.bottom_idx == 0);
                    generated = true;
                }

                // The part of the region a slab above extrudes still needs its fill surfaces here, as on a fully
                // swallowed layer: without them discover_vertical_shells() sees no sparse infill there and turns
                // the neighbouring layers solid. combine_adaptive_infill() handles them like any swallowed fill.
                Polygons swallowed_here;
                Polygons extruded_here;
                for (const AdaptiveMergePatch &patch : lm->adaptive_merge_patches)
                    polygons_append(patch.group_top ? extruded_here : swallowed_here, to_polygons(patch.area()));
                if (! swallowed_here.empty()) {
                    SurfaceCollection swallowed_fill;
                    ExPolygons        swallowed_no_overlap;
                    lm->make_perimeters(src, perimeter_regions, &swallowed_fill, &swallowed_no_overlap,
                                        this->loop_nodes, 0., true, nullptr, no_shadow_upper_ptr, true);
                    const ExPolygons swallowed_area = union_ex(swallowed_here);
                    const ExPolygons extruded       = union_ex(extruded_here);
                    auto clip_to_swallowed = [&](const ExPolygons &area) {
                        ExPolygons clipped = intersection_ex(area, swallowed_area);
                        return extruded.empty() ? clipped : diff_ex(clipped, extruded);
                    };
                    for (const Surface &surface : swallowed_fill.surfaces)
                        for (ExPolygon &expolygon : clip_to_swallowed(ExPolygons{ surface.expolygon }))
                            out_fill->surfaces.emplace_back(surface, std::move(expolygon));
                    if (out_no_overlap != nullptr)
                        append(*out_no_overlap, clip_to_swallowed(swallowed_no_overlap));
                }
                if (! generated) {
                    lm->perimeters.clear();
                    lm->thin_fills.clear();
                }
            };

	        if (layerms.size() == 1) {  // optimization
	            (*layerm)->fill_surfaces.surfaces.clear();
                (*layerm)->fill_no_overlap_expolygons.clear();
                generate_region_perimeters(*layerm, (*layerm)->slices, &(*layerm)->fill_surfaces, &(*layerm)->fill_no_overlap_expolygons);

	            (*layerm)->fill_expolygons = to_expolygons((*layerm)->fill_surfaces.surfaces);
	        } else {
	            SurfaceCollection new_slices;
	            {
	                // group slices (surfaces) according to number of extra perimeters
	                std::map<unsigned short, Surfaces> slices;  // extra_perimeters => [ surface, surface... ]
	                for (LayerRegion *layerm : layerms) {
	                    for (const Surface &surface : layerm->slices.surfaces)
	                        slices[surface.extra_perimeters].emplace_back(surface);
	                }
	                // merge the surfaces assigned to each group
	                for (std::pair<const unsigned short,Surfaces> &surfaces_with_extra_perimeters : slices)
	                    new_slices.append(offset_ex(surfaces_with_extra_perimeters.second, ClipperSafetyOffset), surfaces_with_extra_perimeters.second.front());
	            }

                // Try to merge compatible PerimeterRegions.
                if (perimeter_regions.size() > 1) {
                    PerimeterRegion::merge_compatible_perimeter_regions(perimeter_regions);
                }

	            // make perimeters
	            SurfaceCollection fill_surfaces;
                //BBS
                ExPolygons fill_no_overlap;
                generate_region_perimeters(*layerm, new_slices, &fill_surfaces, &fill_no_overlap);

                // Mark the parts of the shared walls to be printed with settings of the other regions.
                std::vector<ExPolygons> areas;
                std::vector<int>        region_ids;
                for (LayerRegion *l : layerms)
                    if (!has_compatible_layer_regions(config, l->region().config())) {
                        // Fuzzy skin may reach out of the slices.
                        Polygons other_slices;
                        for (const LayerRegion *other : layerms)
                            if (other != l)
                                polygons_append(other_slices, to_polygons(other->slices.surfaces));
                        areas.emplace_back(diff_ex(offset(l->slices.surfaces, scale_(1.)), other_slices));
                        region_ids.emplace_back(int(std::find(m_regions.begin(), m_regions.end(), l) - m_regions.begin()));
                    }
                if (!areas.empty()) {
                    assign_extrusions_to_regions((*layerm)->perimeters, areas, region_ids);
                    assign_extrusions_to_regions((*layerm)->thin_fills, areas, region_ids);
                }

	            // assign fill_surfaces to each layer
	            if (!fill_surfaces.surfaces.empty()) {
	                for (LayerRegionPtrs::iterator l = layerms.begin(); l != layerms.end(); ++l) {
	                    // Separate the fill surfaces.
	                    ExPolygons expp = intersection_ex(fill_surfaces.surfaces, (*l)->slices.surfaces);
	                    (*l)->fill_expolygons = expp;
	                    (*l)->fill_surfaces.set(std::move(expp), fill_surfaces.surfaces.front());
                        //BBS: Separate fill_no_overlap
                        (*l)->fill_no_overlap_expolygons = intersection_ex((*l)->slices.surfaces, fill_no_overlap);
	                }
	            }

                // The infill / wall overlap does not influence the walls, only the area to be filled.
                for (LayerRegion *l : layerms)
                    if (l->region().config().infill_wall_overlap != config.infill_wall_overlap && l->adaptive_merge_patches.empty()) {
                        SurfaceCollection region_fill;
                        ExPolygons        region_no_overlap;
                        l->make_perimeters(new_slices, perimeter_regions, &region_fill, &region_no_overlap, this->loop_nodes,
                                           0., true, nullptr, no_shadow_upper_ptr, true);
                        l->fill_expolygons = intersection_ex(region_fill.surfaces, l->slices.surfaces);
                        l->fill_surfaces.set(l->fill_expolygons, stInternal);
                        l->fill_no_overlap_expolygons = intersection_ex(l->slices.surfaces, region_no_overlap);
                    }
	        }
	    }
    }

    BOOST_LOG_TRIVIAL(trace) << "Generating perimeters for layer " << this->id() << " - Done";
}

//BBS: use aabbtree to get distance
class ContinuitiousDistancer
{
    std::vector<Linef>                lines;
    AABBTreeIndirect::Tree<2, double> tree;

public:
    ContinuitiousDistancer(const Points &pts)
    {
        Lines pt_to_lines = to_lines(pts);
        for (const auto &line : pt_to_lines)
            lines.emplace_back(line.a.cast<double>(), line.b.cast<double>());

        tree = AABBTreeLines::build_aabb_tree_over_indexed_lines(lines);
    }

    float distance_from_perimeter(const Vec2f &point) const
    {
        Vec2d  p = point.cast<double>();
        size_t hit_idx_out{};
        Vec2d  hit_point_out = Vec2d::Zero();
        auto   distance      = AABBTreeLines::squared_distance_to_indexed_lines(lines, tree, p, hit_idx_out, hit_point_out);
        if (distance < 0) {
            return std::numeric_limits<float>::max();
        }

        distance          = sqrt(distance);
        const Linef &line = lines[hit_idx_out];
        Vec2d        v1   = line.b - line.a;
        Vec2d        v2   = p - line.a;
        if ((v1.x() * v2.y()) - (v1.y() * v2.x()) > 0.0) { distance *= -1; }
        return distance;
    }

    Lines to_lines(const Points &pts)
    {
        Lines lines;
        if (pts.size() >= 2) {
            lines.reserve(pts.size() - 1);
            for (Points::const_iterator it = pts.begin(); it != pts.end() - 1; ++it) { lines.push_back(Line(*it, *(it + 1))); }
        }
        return lines;
    }
};


static double get_node_continuity_rang_limit(const std::vector<coord_t> &Prev_node_widths, int prev_pt_idx) {
    double width = 0;
    double prev_width = Prev_node_widths.front();
    if (prev_pt_idx!=0 && prev_pt_idx < Prev_node_widths.size()) {
            prev_width = static_cast<double>(Prev_node_widths[prev_pt_idx]);
    }

    width = prev_width * dist_scale_threshold;
    return width;
}

void Layer::calculate_perimeter_continuity(std::vector<LoopNode> &prev_nodes) {
    for (size_t node_pos = 0; node_pos < loop_nodes.size(); ++node_pos) {
        LoopNode &node=loop_nodes[node_pos];
        double width = 0;
        ContinuitiousDistancer node_distancer(node.node_contour.pts);
        for (size_t prev_pos = 0; prev_pos < prev_nodes.size(); ++prev_pos) {
            LoopNode &prev_node = prev_nodes[prev_pos];

            // no overlap or has diff speed
            if (!node.bbox.overlap(prev_node.bbox))
                continue;

            //calculate dist, checkout the continuity
            Polyline continuitious_pl;
            //check start pt
            size_t start = 0;
            bool conntiouitious_flag = false;
            int end = prev_node.node_contour.pts.size() - 1;

            //if the countor is loop
            if (prev_node.node_contour.is_loop) {
                for (; end >= 0; --end) {
                    if (continuitious_pl.length() >= Continuitious_length) {
                        node.lower_node_id.push_back(prev_node.node_id);
                        prev_node.upper_node_id.push_back(node.node_id);
                        conntiouitious_flag = true;
                        break;
                    }

                    Point pt   = prev_node.node_contour.pts[end];
                    float dist = node_distancer.distance_from_perimeter(pt.cast<float>());
                    // get corr width
                    width = get_node_continuity_rang_limit(prev_node.node_contour.widths, end);

                    if (dist < width && dist > -width)
                        continuitious_pl.append_before(pt);
                    else
                        break;
                }

                if (conntiouitious_flag || end < 0)
                    continue;
            }

            int last_pt_idx = end;
            // line need to check end point
            if (!prev_node.node_contour.is_loop)
                last_pt_idx ++;

            for (; start < last_pt_idx; ++start) {
                Point pt   = prev_node.node_contour.pts[start];
                float dist = node_distancer.distance_from_perimeter(pt.cast<float>());
                //get corr width
                width = get_node_continuity_rang_limit(prev_node.node_contour.widths, start);

                if (dist < width && dist > -width) {
                    continuitious_pl.append(pt);
                    continue;
                }

                if (continuitious_pl.empty() || continuitious_pl.length() < Continuitious_length) {
                    continuitious_pl.clear();
                    continue;
                }

                node.lower_node_id.push_back(prev_node.node_id);
                prev_node.upper_node_id.push_back(node.node_id);
                continuitious_pl.clear();
                break;

            }

            if (continuitious_pl.length() >= Continuitious_length) {
                node.lower_node_id.push_back(prev_node.node_id);
                prev_node.upper_node_id.push_back(node.node_id);
            }
        }
    }

}

void Layer::recrod_cooling_node_for_each_extrusion() {
    for (LayerRegion *region : this->regions()) {
        for (int extrusion_idx = 0; extrusion_idx < region->perimeters.entities.size(); extrusion_idx++) {
            const auto *extrusions = static_cast<const ExtrusionEntityCollection *>(region->perimeters.entities[extrusion_idx]);
            int         start      = extrusions->loop_node_range.first;
            int         end        = extrusions->loop_node_range.second;
            if (start >= end)
                continue;

            int cooling_node = this->loop_nodes[start].merged_id;
            int pos          = this->loop_nodes[start].loop_id;
            int next_pos     = start + 1 < end ? this->loop_nodes[start + 1].loop_id : -1;
            for (int idx = 0; idx < extrusions->entities.size(); idx++) {
                if (idx == next_pos && next_pos > 0) {
                    start++;
                    cooling_node = this->loop_nodes[start].merged_id;
                    next_pos     = start + 1 < end ? this->loop_nodes[start + 1].loop_id : -1;
                }

                extrusions->entities[idx]->set_cooling_node(cooling_node);
            }

        }
    }
}

void Layer::export_region_slices_to_svg(const char *path) const
{
    BoundingBox bbox;
    for (const auto *region : m_regions)
        for (const auto &surface : region->slices.surfaces)
            bbox.merge(get_extents(surface.expolygon));
    Point legend_size = export_surface_type_legend_to_svg_box_size();
    Point legend_pos(bbox.min(0), bbox.max(1));
    bbox.merge(Point(std::max(bbox.min(0) + legend_size(0), bbox.max(0)), bbox.max(1) + legend_size(1)));

    SVG svg(path, bbox);
    const float transparency = 0.5f;
    for (const auto *region : m_regions)
        for (const auto &surface : region->slices.surfaces)
            svg.draw(surface.expolygon, surface_type_to_color_name(surface.surface_type), transparency);
    export_surface_type_legend_to_svg(svg, legend_pos);
    svg.Close();
}

// Export to "out/LayerRegion-name-%d.svg" with an increasing index with every export.
void Layer::export_region_slices_to_svg_debug(const char *name) const
{
    static size_t idx = 0;
    this->export_region_slices_to_svg(debug_out_path("Layer-slices-%s-%d.svg", name, idx ++).c_str());
}

void Layer::export_region_fill_surfaces_to_svg(const char *path) const
{
    BoundingBox bbox;
    for (const auto *region : m_regions)
        for (const auto &surface : region->slices.surfaces)
            bbox.merge(get_extents(surface.expolygon));
    Point legend_size = export_surface_type_legend_to_svg_box_size();
    Point legend_pos(bbox.min(0), bbox.max(1));
    bbox.merge(Point(std::max(bbox.min(0) + legend_size(0), bbox.max(0)), bbox.max(1) + legend_size(1)));

    SVG svg(path, bbox);
    const float transparency = 0.5f;
    for (const auto *region : m_regions)
        for (const auto &surface : region->slices.surfaces)
            svg.draw(surface.expolygon, surface_type_to_color_name(surface.surface_type), transparency);
    export_surface_type_legend_to_svg(svg, legend_pos);
    svg.Close();
}

//BBS: method to simplify support path
void Layer::simplify_support_entity_collection(ExtrusionEntityCollection* entity_collection)
{
    for (size_t i = 0; i < entity_collection->entities.size(); i++) {
        if (ExtrusionEntityCollection* collection = dynamic_cast<ExtrusionEntityCollection*>(entity_collection->entities[i]))
            this->simplify_support_entity_collection(collection);
        else if (ExtrusionPath* path = dynamic_cast<ExtrusionPath*>(entity_collection->entities[i]))
            this->simplify_support_path(path);
        else if (ExtrusionMultiPath* multipath = dynamic_cast<ExtrusionMultiPath*>(entity_collection->entities[i]))
            this->simplify_support_multi_path(multipath);
        else if (ExtrusionLoop* loop = dynamic_cast<ExtrusionLoop*>(entity_collection->entities[i]))
            this->simplify_support_loop(loop);
        else
            throw Slic3r::InvalidArgument("Invalid extrusion entity supplied to simplify_support_entity_collection()");
    }
}
//BBS: method to simplify support path
// 支撑始终做圆弧拟合，不受 enable_arc_fitting 控制，避免低分辨率支撑圆共振和倒塌；
// 保持 SUPPORT_RESOLUTION 阈值，过大会导致支撑圆上下错层易断裂
void Layer::simplify_support_path(ExtrusionPath * path)
{
    const auto print_config = this->object()->print()->config();
    const bool spiral_mode = print_config.spiral_mode;
    const auto scaled_resolution = scaled<double>(print_config.resolution.value);

    if (!spiral_mode) {
        path->simplify_by_fitting_arc(SCALED_SUPPORT_RESOLUTION);
    } else {
        path->simplify(scaled_resolution);
    }
}
//BBS: method to simplify support path
void Layer::simplify_support_multi_path(ExtrusionMultiPath* multipath)
{
    const auto print_config = this->object()->print()->config();
    const bool spiral_mode = print_config.spiral_mode;
    const auto scaled_resolution = scaled<double>(print_config.resolution.value);

    for (size_t i = 0; i < multipath->paths.size(); ++i) {
        if (!spiral_mode) {
            multipath->paths[i].simplify_by_fitting_arc(SCALED_SUPPORT_RESOLUTION);
        } else {
            multipath->paths[i].simplify(scaled_resolution);
        }
    }
}
//BBS: method to simplify support path
void Layer::simplify_support_loop(ExtrusionLoop* loop)
{
    const auto print_config = this->object()->print()->config();
    const bool spiral_mode = print_config.spiral_mode;
    const auto scaled_resolution = scaled<double>(print_config.resolution.value);

    for (size_t i = 0; i < loop->paths.size(); ++i) {
        if (!spiral_mode) {
            loop->paths[i].simplify_by_fitting_arc(SCALED_SUPPORT_RESOLUTION);
        } else {
            loop->paths[i].simplify(scaled_resolution);
        }
    }
}

// Export to "out/LayerRegion-name-%d.svg" with an increasing index with every export.
void Layer::export_region_fill_surfaces_to_svg_debug(const char *name) const
{
    static size_t idx = 0;
    this->export_region_fill_surfaces_to_svg(debug_out_path("Layer-fill_surfaces-%s-%d.svg", name, idx ++).c_str());
}

coordf_t Layer::get_sparse_infill_max_void_area()
{
    double max_void_area = 0.;
    for (auto layerm : m_regions) {
        Flow flow = layerm->flow(frInfill);
        float density = layerm->region().config().sparse_infill_density;
        InfillPattern pattern = layerm->region().config().sparse_infill_pattern;
        if (density == 0.)
            return -1;

        //BBS: rough estimation and need to be optimized
        double spacing = flow.scaled_spacing() * (100 - density) / density;
        switch (pattern) {
            case ipConcentric:
            case ipRectilinear:
            case ipLine:
            case ipGyroid:
            case ipAlignedRectilinear:
            case ipOctagramSpiral:
            case ipHilbertCurve:
            case ip3DHoneycomb:
            case ipArchimedeanChords:
            case ip2DLattice: //this function seems to have been abandoned, there's no anywhere called this
                max_void_area = std::max(max_void_area, spacing * spacing);
                break;
            case ipGrid:
            case ipHoneycomb:
            case ipLightning:
                max_void_area = std::max(max_void_area, 4.0 * spacing * spacing);
                break;
            case ipCubic:
            case ipAdaptiveCubic:
            case ipTriangles:
            case ipStars:
            case ipSupportCubic:
                max_void_area = std::max(max_void_area, 4.5 * spacing * spacing);
                break;
            default:
                max_void_area = std::max(max_void_area, spacing * spacing);
                break;
        }
    };
    return max_void_area;
}

size_t Layer::get_filament_config_idx(unsigned int filament_id) const
{
    return m_object->print()->get_filament_config_idx(filament_id);
}

size_t Layer::get_process_config_idx(unsigned int filament_id) const
{
    return m_object->print()->get_process_config_idx(filament_id);
}


BoundingBox get_extents(const LayerRegion &layer_region)
{
    BoundingBox bbox;
    if (!layer_region.slices.surfaces.empty()) {
        bbox = get_extents(layer_region.slices.surfaces.front());
        for (auto it = layer_region.slices.surfaces.cbegin() + 1; it != layer_region.slices.surfaces.cend(); ++it)
            bbox.merge(get_extents(*it));
    }
    return bbox;
}

BoundingBox get_extents(const LayerRegionPtrs &layer_regions)
{
    BoundingBox bbox;
    if (!layer_regions.empty()) {
        bbox = get_extents(*layer_regions.front());
        for (auto it = layer_regions.begin() + 1; it != layer_regions.end(); ++it)
            bbox.merge(get_extents(**it));
    }
    return bbox;
}

}
