// Z contouring (Z anti-aliasing), ported from OrcaSlicer (https://github.com/OrcaSlicer/OrcaSlicer/pull/12736).
// Originally created by adob in https://github.com/adob/BambuStudio-ZAA
// The top surfaces, ironing and walls below a sloped or curved surface follow the surface of the model
// instead of staying flat at the print_z of their layer, which hides the stair steps.

#include "ExtrusionEntity.hpp"
#include "ExtrusionEntityCollection.hpp"
#include "Geometry.hpp"
#include "I18N.hpp"
#include "Layer.hpp"
#include "Model.hpp"
#include "Print.hpp"
#include "SLA/IndexedMesh.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

#include <boost/log/trivial.hpp>
#include <tbb/parallel_for.h>

//! macro used to mark string used at localization, return same string
#define L(s) Slic3r::I18N::translate(s)

namespace Slic3r {

// Distance of the points sampled along an extrusion, in mm.
static constexpr double CONTOUR_SAMPLE_DISTANCE = 0.1;
// Maximum deviation of the simplified Z profile from the sampled one, in mm.
static constexpr double CONTOUR_Z_TOLERANCE = 0.002;

ZContour::ZContour(const Points &points, const std::vector<coord_t> &z_offsets) : m_points(points), m_z_offsets(z_offsets)
{
    assert(m_points.size() == m_z_offsets.size() && ! m_points.empty());
    m_sorted.reserve(m_points.size());
    for (size_t i = 0; i < m_points.size(); ++ i)
        m_sorted.emplace_back(m_points[i], m_z_offsets[i]);
    std::sort(m_sorted.begin(), m_sorted.end());
    m_max_z_offset = *std::max_element(m_z_offsets.begin(), m_z_offsets.end());
}

coord_t ZContour::z_offset_at(const Point &point) const
{
    // Most of the points are the original ones.
    auto it = std::lower_bound(m_sorted.begin(), m_sorted.end(), point, [](const auto &l, const Point &r) { return l.first < r; });
    if (it != m_sorted.end() && it->first == point)
        return it->second;
    // Points added later (seam, clipping, scarf seam, speed transitions) lie on the original path.
    double best_distance2 = std::numeric_limits<double>::max();
    double best_z         = m_z_offsets.front();
    const Vec2d p = point.cast<double>();
    for (size_t i = 1; i < m_points.size(); ++ i) {
        const Vec2d  a         = m_points[i - 1].cast<double>();
        const Vec2d  v         = m_points[i].cast<double>() - a;
        const double l2        = v.squaredNorm();
        const double t         = l2 > 0. ? std::clamp((p - a).dot(v) / l2, 0., 1.) : 0.;
        const double distance2 = (a + t * v - p).squaredNorm();
        if (distance2 < best_distance2) {
            best_distance2 = distance2;
            best_z         = lerp(double(m_z_offsets[i - 1]), double(m_z_offsets[i]), t);
        }
    }
    return coord_t(std::round(best_z));
}

coordf_t z_contouring_min_z(const PrintRegionConfig &config, coordf_t layer_height)
{
    return std::clamp<coordf_t>(config.zaa_min_z.value, std::min(0.01, layer_height), layer_height);
}

// Model parts of a print object, in the coordinate system of its slices.
class ContourMesh
{
public:
    explicit ContourMesh(const PrintObject &object)
    {
        // The slices are scaled by the filament shrinkage compensation, the meshes are not.
        m_xy_scale = 1. / object.support_shrinkage_scale();
        const Transform3d object_trafo = object.trafo_centered();
        for (const ModelVolume *volume : object.model_object()->volumes)
            if (volume->is_model_part() && ! volume->mesh().empty()) {
                Part part;
                part.mesh = std::make_unique<TriangleMesh>(volume->mesh());
                part.mesh->transform(object_trafo * volume->get_matrix(), true);
                part.bbox = part.mesh->bounding_box();
                part.aabb = std::make_unique<sla::IndexedMesh>(*part.mesh);
                m_parts.emplace_back(std::move(part));
            }
    }

    // Find the surface above a point inside of the model, not farther than max_distance.
    // Overlapping parts are handled as a single solid. Returns false if the point is not inside of the model,
    // or if there is no surface close enough.
    bool surface_above(const Vec2d &xy, const double z, const double max_distance, double &distance, Vec3d &normal) const
    {
        const Vec2d p     = xy * m_xy_scale;
        double      top   = z;
        bool        found = false;
        for (bool raised = true; raised;) {
            raised = false;
            for (const Part &part : m_parts) {
                if (p.x() < part.bbox.min.x() || p.x() > part.bbox.max.x() || p.y() < part.bbox.min.y() || p.y() > part.bbox.max.y() ||
                    top < part.bbox.min.z() - EPSILON || top > part.bbox.max.z())
                    continue;
                const auto hit = part.aabb->query_ray_hit(Vec3d(p.x(), p.y(), top), Vec3d::UnitZ());
                // The ray leaves the part through a triangle facing up.
                if (! hit.is_hit() || hit.normal().z() <= 0. || hit.distance() < EPSILON)
                    continue;
                top += hit.distance();
                if (top - z > max_distance)
                    return false;
                normal = hit.normal();
                raised = found = true;
            }
        }
        distance = top - z;
        return found;
    }

private:
    struct Part
    {
        std::unique_ptr<TriangleMesh>     mesh;
        std::unique_ptr<sla::IndexedMesh> aabb;
        BoundingBoxf3                     bbox;
    };
    std::vector<Part> m_parts;
    double            m_xy_scale { 1. };
};

// Douglas-Peucker with a separate tolerance for Z. The end points are kept.
static std::vector<Vec3d> simplify_contour(const std::vector<Vec3d> &points, const double xy_tolerance, const double z_tolerance)
{
    const Vec3d       scale(1. / xy_tolerance, 1. / xy_tolerance, 1. / z_tolerance);
    std::vector<char> keep(points.size(), 0);
    keep.front() = keep.back() = 1;
    std::vector<std::pair<size_t, size_t>> stack { { 0, points.size() - 1 } };
    while (! stack.empty()) {
        const auto [first, last] = stack.back();
        stack.pop_back();
        const Vec3d  a    = points[first].cwiseProduct(scale);
        const Vec3d  v    = points[last].cwiseProduct(scale) - a;
        const double l2   = v.squaredNorm();
        double       max2 = 1.;
        size_t       split = 0;
        for (size_t i = first + 1; i < last; ++ i) {
            const Vec3d  p  = points[i].cwiseProduct(scale) - a;
            const double t  = l2 > 0. ? std::clamp(p.dot(v) / l2, 0., 1.) : 0.;
            const double d2 = (p - t * v).squaredNorm();
            if (d2 > max2) {
                max2  = d2;
                split = i;
            }
        }
        if (split > 0) {
            keep[split] = 1;
            stack.emplace_back(first, split);
            stack.emplace_back(split, last);
        }
    }
    std::vector<Vec3d> out;
    for (size_t i = 0; i < points.size(); ++ i)
        if (keep[i])
            out.emplace_back(points[i]);
    return out;
}

static void contour_extrusion_path(const Layer &layer, const PrintRegionConfig &config, const ContourMesh &mesh, ExtrusionPath &path)
{
    const ExtrusionRole role = path.role();
    if (role != erTopSolidInfill && role != erIroning && role != erExternalPerimeter && role != erPerimeter && role != erGapFill)
        return;
    // Contoured or simplified already: only the infill was generated again.
    if (path.z_contour || ! path.polyline.fitting_result.empty() || path.polyline.points.size() < 2)
        return;
    if (! config.zaa_enabled)
        return;

    const bool     perimeter = is_perimeter(role);
    const coordf_t height    = layer.height;
    const coordf_t min_z     = z_contouring_min_z(config, height);
    // From the slicing plane to the top of the layer. print_z includes the raft, slice_z does not.
    const coordf_t slice_to_top   = layer.print_z - layer.object()->slicing_parameters().object_print_z_min - layer.slice_z;
    const double   max_up         = role == erIroning ? height : min_z;
    const double   min_down       = role == erIroning ? - (height + 0.1) : - (height - min_z);
    const double   minimize_angle = config.zaa_minimize_perimeter_height;

    auto offset_at = [&](const Vec2d &p) {
        double distance;
        Vec3d  normal;
        if (! mesh.surface_above(p, layer.slice_z, slice_to_top + max_up + height, distance, normal))
            return 0.;
        double d = distance - slice_to_top;
        if (perimeter) {
            // Match the height of the model at the outer edge of the wall instead of its center.
            const double slope = std::acos(std::min(1., std::abs(normal.normalized().z())));
            if (d > min_down && minimize_angle > 0 && Geometry::rad2deg(slope) > minimize_angle)
                d = std::max(d - 0.5 * path.width * std::sin(slope), min_down);
        }
        // Too far from the surface, this is not a top surface.
        if (d < - height || d > max_up + 0.03)
            return 0.;
        d = std::clamp(d, min_down, max_up);
        // Raised walls would look like a seam. Gap fill lies next to the walls.
        return perimeter || role == erGapFill ? std::min(d, 0.) : d;
    };

    std::vector<Vec3d> contour;
    bool               contoured = false;
    const Points      &points    = path.polyline.points;
    for (size_t i = 0; i < points.size(); ++ i) {
        const Vec2d b = unscaled(points[i]);
        if (i > 0) {
            const Vec2d a     = unscaled(points[i - 1]);
            const int   steps = int(std::ceil((b - a).norm() / CONTOUR_SAMPLE_DISTANCE));
            for (int j = 1; j < steps; ++ j) {
                const Vec2d p = a + (b - a) * (double(j) / steps);
                contour.emplace_back(p.x(), p.y(), offset_at(p));
            }
        }
        contour.emplace_back(b.x(), b.y(), offset_at(b));
    }
    for (const Vec3d &p : contour)
        contoured |= std::abs(p.z()) > CONTOUR_Z_TOLERANCE;
    if (! contoured)
        return;

    const double xy_tolerance = std::max(0.001, layer.object()->print()->config().resolution.value);
    std::vector<Vec3d> simplified = simplify_contour(contour, xy_tolerance, CONTOUR_Z_TOLERANCE);
    // Don't collapse tiny loops.
    if (path.is_closed() && simplified.size() < 4)
        simplified = std::move(contour);

    Points               new_points;
    std::vector<coord_t> z_offsets;
    for (const Vec3d &p : simplified) {
        const Point point = Point::new_scale(p.x(), p.y());
        if (new_points.empty() || new_points.back() != point) {
            new_points.emplace_back(point);
            z_offsets.emplace_back(coord_t(scale_(p.z())));
        }
    }
    if (new_points.size() < 2)
        return;
    // Keep the end points exact, so that the paths of a loop stay connected.
    new_points.front() = points.front();
    new_points.back()  = points.back();
    path.z_contour     = std::make_shared<const ZContour>(new_points, z_offsets);
    path.polyline      = Polyline(std::move(new_points));
}

static void contour_extrusion_entity(const Layer &layer, const PrintRegionConfig &config, const ContourMesh &mesh, ExtrusionEntity &entity)
{
    if (auto *collection = dynamic_cast<ExtrusionEntityCollection*>(&entity)) {
        for (ExtrusionEntity *child : collection->entities)
            contour_extrusion_entity(layer, config, mesh, *child);
    } else if (auto *loop = dynamic_cast<ExtrusionLoop*>(&entity)) {
        for (ExtrusionPath &path : loop->paths)
            contour_extrusion_path(layer, config, mesh, path);
    } else if (auto *multipath = dynamic_cast<ExtrusionMultiPath*>(&entity)) {
        for (ExtrusionPath &path : multipath->paths)
            contour_extrusion_path(layer, config, mesh, path);
    } else if (auto *path = dynamic_cast<ExtrusionPath*>(&entity))
        contour_extrusion_path(layer, config, mesh, *path);
}

bool PrintObject::need_z_contouring() const
{
    // The spiral vase post-processing generates the Z coordinates on its own.
    if (this->print()->config().spiral_mode)
        return false;
    for (size_t region_id = 0; region_id < this->num_printing_regions(); ++ region_id)
        if (this->printing_region(region_id).config().zaa_enabled)
            return true;
    return false;
}

void PrintObject::contour_z()
{
    if (! this->set_started(posContouring))
        return;
    if (this->need_z_contouring() && m_layers.size() > 1) {
        m_print->set_status(45, L("Z contouring"));
        BOOST_LOG_TRIVIAL(debug) << "Z contouring in parallel - start";
        const ContourMesh mesh(*this);
        tbb::parallel_for(
            // Keep the first layer flat, the nozzle would hit the build plate.
            tbb::blocked_range<size_t>(1, m_layers.size()),
            [this, &mesh](const tbb::blocked_range<size_t> &range) {
                for (size_t layer_idx = range.begin(); layer_idx < range.end(); ++ layer_idx) {
                    m_print->throw_if_canceled();
                    const Layer &layer = *m_layers[layer_idx];
                    for (LayerRegion *layerm : layer.regions()) {
                        contour_extrusion_entity(layer, layerm->region().config(), mesh, layerm->perimeters);
                        contour_extrusion_entity(layer, layerm->region().config(), mesh, layerm->fills);
                    }
                }
            }
        );
        m_print->throw_if_canceled();
        BOOST_LOG_TRIVIAL(debug) << "Z contouring in parallel - end";
    }
    this->set_done(posContouring);
}

} // namespace Slic3r
