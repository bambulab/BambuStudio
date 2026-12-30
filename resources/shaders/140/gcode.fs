#version 140

#define INTENSITY_CORRECTION 0.6

// normalized values for (-0.6/1.31, 0.6/1.31, 1./1.31)
const vec3 LIGHT_TOP_DIR = vec3(-0.4574957, 0.4574957, 0.7624929);
#define LIGHT_TOP_DIFFUSE    (0.8 * INTENSITY_CORRECTION)
#define LIGHT_TOP_SPECULAR   (0.125 * INTENSITY_CORRECTION)
#define LIGHT_TOP_SHININESS  20.0

// normalized values for (1./1.43, 0.2/1.43, 1./1.43)
const vec3 LIGHT_FRONT_DIR = vec3(0.6985074, 0.1397015, 0.6985074);
#define LIGHT_FRONT_DIFFUSE  (0.3 * INTENSITY_CORRECTION)

#define INTENSITY_AMBIENT    0.3

const vec3 KTravel_Colors[3] = vec3[3](
    vec3(0.505, 0.064, 0.028),  
    vec3(0.219, 0.282, 0.609), 
    vec3(0.112, 0.422, 0.103) 
);

uniform vec2 u_isTopLayer_hasCustomOptins;
uniform mat3 normal_matrix;
uniform float emission_factor;
uniform bool enable_moire_filter;
uniform bool enable_wall_texture;
uniform bool strong_moire_filter;
uniform vec3 u_rangeType_isUnlit_topLayerIndex;
uniform vec4 u_isRangeView_isRangeVaild_topLayerOnly_viewType;
uniform vec2 u_pathDataRange;
uniform sampler2D s_color_range_texture;
uniform samplerBuffer s_per_move_data_texture;
uniform vec2 viewport_size;
uniform mat4 projection_matrix;
uniform mat4 view_model_matrix;
in float moveId;
in vec3 frag_normal;
in vec3 frag_pos;
flat in vec4 segment_side_width;
flat in vec4 segment_up_height;

out vec4 frag_color;

bool is_top_layer()
{
    return u_isTopLayer_hasCustomOptins.x > 0.5;
}

vec4 extrusion_color(vec3 type_rangeData_deltaExtruder)
{
    vec4 final_color = vec4(0.25, 0.25, 0.25, 1.0); // Neutral_Color
    float path_data = type_rangeData_deltaExtruder.y;
    if (u_isRangeView_isRangeVaild_topLayerOnly_viewType.x > 0.5)
    {
        float view_type = u_isRangeView_isRangeVaild_topLayerOnly_viewType.w;
        if (view_type < 0.5 || (view_type > 8.5 && view_type < 9.5)) // Summer or ColorPrint
        {
            if (int(path_data + 0.5) > int(u_pathDataRange.y + 0.5))
            {
                final_color = vec4(0.5, 0.5, 0.5, 1.0);
                return final_color;
            }
        }
        else if (view_type > 15.5 && view_type < 16.5) // Objects
        {
            if (path_data < u_pathDataRange.x - 0.5 || path_data > u_pathDataRange.y + 0.5)
            {
                final_color = vec4(0.5, 0.5, 0.5, 1.0);
                return final_color;
            }
        }
        else if (view_type > 9.5 && view_type < 10.5) // FilamentId
        {
            float path_data2 = type_rangeData_deltaExtruder.z;
            float id = path_data / (u_pathDataRange.y - u_pathDataRange.x);
            float role = path_data2 / (u_pathDataRange.y - u_pathDataRange.x);
            final_color = vec4(id, role, id, 1.0);
            return final_color;
        }
        // helio
        else if (view_type > 11.5 && view_type < 14.5)
        {
            if (path_data < u_pathDataRange.x - 0.01)
            {
                final_color = vec4(0.5, 0.5, 0.5, 1.0);
                return final_color;
            }
        }
        // end helio
        vec2 uv = vec2(0.0, 0.5);
        if (u_isRangeView_isRangeVaild_topLayerOnly_viewType.y > 0.5)
        {
            if (u_rangeType_isUnlit_topLayerIndex.x < 0.5)
            {
                uv.x = (path_data - u_pathDataRange.x) / (u_pathDataRange.y - u_pathDataRange.x);
            }
            else
            {
                uv.x = (log(path_data) - u_pathDataRange.x) / (u_pathDataRange.y - u_pathDataRange.x);
            }
            uv.x = clamp(uv.x, 0.0, 1.0);
        }
        final_color = texture(s_color_range_texture, uv);
    }
    return final_color;
}

bool is_extrusion(float path_type)
{
    return path_type > 9.5 && path_type < 10.5;
}

vec4 get_base_color(vec3 type_rangeData_deltaExtruder)
{
    vec4 final_color = vec4(0.0, 0.0, 0.0, 1.0);
    float path_type = type_rangeData_deltaExtruder.x;

    if (path_type > 7.5 && path_type < 8.5) //EMoveType::Travel
    {
        bool is_top_layer_only = u_isRangeView_isRangeVaild_topLayerOnly_viewType.z > 0.5;
        if (!is_top_layer_only || is_top_layer())
        {
            float view_type = u_isRangeView_isRangeVaild_topLayerOnly_viewType.w;
            if ((view_type > 3.5 && view_type < 4.5) || (view_type > 7.5 && view_type < 8.5))
            {
                final_color = extrusion_color(type_rangeData_deltaExtruder);
            }
            else
            {
                float flag = sign(type_rangeData_deltaExtruder.z);
                final_color.rgb = KTravel_Colors[int(flag) + 1];
            }
        }
        else
        {
           final_color = vec4(0.25, 0.25, 0.25, 1.0); // Neutral_Color
        }
    }
    else if (path_type > 8.5 && path_type < 9.5)
    {
        final_color = vec4(1.0, 1.0, 0.0, 1.0); // Wipe_Color
    }
    else if (is_extrusion(path_type))
    {
        bool is_top_layer_only = u_isRangeView_isRangeVaild_topLayerOnly_viewType.z > 0.5;
        if (!is_top_layer_only || is_top_layer())
        {
            final_color = extrusion_color(type_rangeData_deltaExtruder);
        }
        else
        {
            final_color = vec4(0.25, 0.25, 0.25, 1.0); // Neutral_Color
        }
    }
    return final_color;
}

// Gauss-Legendre quadrature of the original lighting over a visible
// interval of a diamond facet. x is diffuse, y is specular.
vec2 facetLighting(vec3 a, vec3 b, float extent, vec3 view)
{
    vec3 n0 = normalize(mix(a, b, extent * 0.2113249));
    vec3 n1 = normalize(mix(a, b, extent * 0.7886751));
    vec2 top = max(vec2(dot(n0, LIGHT_TOP_DIR), dot(n1, LIGHT_TOP_DIR)), vec2(0.0));
    vec2 front = max(vec2(dot(n0, LIGHT_FRONT_DIR), dot(n1, LIGHT_FRONT_DIR)), vec2(0.0));
    vec2 dots = vec2(dot(view, reflect(-LIGHT_TOP_DIR, n0)), dot(view, reflect(-LIGHT_TOP_DIR, n1)));
    float diffuse = INTENSITY_AMBIENT + dot(vec2(0.5), LIGHT_TOP_DIFFUSE * top + LIGHT_FRONT_DIFFUSE * front);
    float spec = LIGHT_TOP_SPECULAR * dot(vec2(0.5), pow(clamp(dots, 0.0, 1.0), vec2(LIGHT_TOP_SHININESS)));
    return vec2(diffuse, spec);
}

// A smooth fundamental preserves the layer pitch without folding the
// second and third harmonics back into broad bands near 2-3 px/layer.
float layerContrast(float phase, float pitch, vec3 wall, vec3 vertical, float mean)
{
    float center = INTENSITY_AMBIENT + LIGHT_TOP_DIFFUSE * max(dot(wall, LIGHT_TOP_DIR), 0.0)
                 + LIGHT_FRONT_DIFFUSE * max(dot(wall, LIGHT_FRONT_DIR), 0.0);
    float slope = LIGHT_TOP_DIFFUSE * dot(vertical, LIGHT_TOP_DIR)
                + LIGHT_FRONT_DIFFUSE * dot(vertical, LIGHT_FRONT_DIR);
    float angle = 6.2831853 * phase;
    float w = 3.14159265 / max(pitch, 1.0);
    return (clamp(center - mean, -0.11, 0.11) * cos(angle)
          + clamp(0.48 * slope, -0.18, 0.18) * sin(angle)) * (sin(w) / w);
}

// Project the two diagonals of the diamond cross section onto the screen
// perpendicular to the extrusion. The longer span sets the pitch in pixels.
vec2 projected_span(vec3 side, vec3 up, vec2 wh, vec3 eye)
{
    vec3 across = cross(eye, cross(up, side));
    vec2 scale = 0.5 * viewport_size * vec2(projection_matrix[0][0], projection_matrix[1][1]);
    float pixels = gl_FragCoord.w / max(length(across.xy / scale), 1e-8);
    return wh * abs(vec2(dot(side, across), dot(up, across))) * pixels;
}

vec2 filter_extrusion(vec2 intensity, bool perimeter)
{
    vec2 wh = vec2(segment_side_width.w, segment_up_height.w);
    if (min(wh.x, wh.y) <= 0.0)
        return intensity;

    vec3 side = normal_matrix * segment_side_width.xyz;
    vec3 up = normal_matrix * segment_up_height.xyz;
    vec3 view = -normalize(frag_pos);
    vec3 eye = projection_matrix[3][3] == 0.0 ? view : vec3(0.0, 0.0, 1.0);
    vec2 span = projected_span(side, up, wh, eye);
    float pitch = max(span.x, span.y);
    float inclination = smoothstep(0.6, 0.95, abs(dot(up, eye)));
    float weight = 1.0 - mix(smoothstep(1.4, 3.5, pitch), smoothstep(3.0, 6.0, pitch),
                             strong_moire_filter ? inclination : 0.0);
    float aspect = span.x / max(span.y, 1e-6);
    float wallWeight = 1.0 - smoothstep(0.65, 1.0, aspect);
    float bandWeight = wallWeight * (1.0 - smoothstep(4.0, 7.0, pitch));
    if (pitch <= 1e-6 || max(weight, bandWeight) <= 0.0)
        return intensity;

    // Integrate the visible pair of facets. When looking down the
    // top ridge is shared, so integrate left/right instead of up/down.
    side *= dot(side, eye) < 0.0 ? -1.0 : 1.0;
    up *= dot(up, eye) < 0.0 ? -1.0 : 1.0;
    if (span.x > span.y) {
        vec3 tmp = side;
        side = up;
        up = tmp;
    }
    vec2 filtered;
    if (perimeter && span.x > span.y) {
        // Stacked walls expose at most one layer pitch of a facet.
        float visible = 2.0 * span.y / (span.x + span.y);
        filtered = facetLighting(up, side, visible, view);
    } else {
        float bias = min(span.x, span.y) / max(pitch, 1e-6);
        filtered = mix(facetLighting(side, -up, 1.0, view),
                       facetLighting(side,  up, 1.0, view), 0.5 + 0.5 * bias);
    }
    // The wall model loses accuracy for sloping surfaces and gaps.
    // At steep views, downweight large deviations from the actual sample.
    vec2 delta = filtered - intensity;
    float steep = strong_moire_filter ? 0.0 : inclination;
    float limit = perimeter ? 0.075 : 0.035;
    vec2 scaled = delta / limit;
    vec2 result = intensity + weight * mix(delta, delta / (1.0 + scaled * scaled), steep);
    if (bandWeight > 0.0) {
        // Project into the local layer coordinate. Use the unnormalized
        // interpolant so both faces meet with the same phase.
        vec3 raw = normal_matrix * frag_normal;
        float shift = 0.5 * aspect * (1.0 - dot(raw, side));
        float phase = 0.5 * dot(raw, up) + shift;
        float detail = smoothstep(2.0, 2.85, pitch);
        float contrast = detail * layerContrast(phase, pitch, side, up, filtered.x);
        if (enable_wall_texture && pitch < 2.85 && pitch > 0.25) {
            // Coarse cue only. Anchor to model Z, never to screen pixels.
            float z = dot(frag_pos - view_model_matrix[3].xyz, normal_matrix[2]);
            // Use a fixed model-space scale so adaptive layer heights
            // do not randomly rephase the texture between layers.
            const float textureUnit = 0.2; // mm, independent of the current extrusion
            float cycles = (z + shift * wh.y * dot(up, normal_matrix[2])) / textureUnit;
            // Both octaves stay above two pixels per cycle.
            float lod = log2(4.2 * wh.y / (textureUnit * pitch));
            float a = 6.2831853 * cycles * exp2(-floor(lod));
            float cue = mix(cos(a), cos(0.5 * a), smoothstep(0.0, 1.0, fract(lod)));
            contrast += 0.055 * (1.0 - detail) * smoothstep(0.25, 0.65, pitch) * cue;
        }
        vec2 band = filtered + vec2(contrast, 0.0);
        result = mix(result, band, bandWeight);
    }
    return result;
}

void main()
{
    vec4 custom_option_color = vec4(0.5, 0.5, 0.5, 1.0);

    vec4 moveData = texelFetch(s_per_move_data_texture, int(moveId));
    vec4 base_color = get_base_color(moveData.rgb);

    vec4 mixed_color = mix(custom_option_color, base_color, u_isTopLayer_hasCustomOptins.y > 0.5 ? 0.0 : 1.0);
    // x = tainted, y = specular;
    vec2 intensity = vec2(0.0, 0.0);
    float t_emission_factor = 1.0;
    if (u_rangeType_isUnlit_topLayerIndex.y < 0.5)
    {
        vec3 norm = normal_matrix * normalize(frag_normal);
        norm = normalize(norm);
        // Compute the cos of the angle between the normal and lights direction. The light is directional so the direction is constant for every vertex.
        // Since these two are normalized the cosine is the dot product. We also need to clamp the result to the [0,1] range.
        float NdotL = max(dot(norm, LIGHT_TOP_DIR), 0.0);

        intensity.x = INTENSITY_AMBIENT + NdotL * LIGHT_TOP_DIFFUSE;

        intensity.y = LIGHT_TOP_SPECULAR * pow(max(dot(-normalize(frag_pos.xyz), reflect(-LIGHT_TOP_DIR, norm)), 0.0), LIGHT_TOP_SHININESS);

        // Perform the same lighting calculation for the 2nd light source (no specular applied).
        NdotL = max(dot(norm, LIGHT_FRONT_DIR), 0.0);
        intensity.x += NdotL * LIGHT_FRONT_DIFFUSE;

        if (enable_moire_filter && is_extrusion(moveData.x))
            intensity = filter_extrusion(intensity, moveData.w > 0.5);

        t_emission_factor = emission_factor;
    }

    frag_color = vec4(vec3(intensity.y) + mixed_color.rgb * (intensity.x + t_emission_factor), mixed_color.a);
}
