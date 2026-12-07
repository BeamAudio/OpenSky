#version 460 core
in vec2 v_uv;
layout(location = 0) out vec4 frag_color;
layout(binding = 0) uniform sampler2D u_land;
layout(binding = 1) uniform sampler2DArray u_relief;
layout(binding = 2) uniform sampler2D u_wx_field;
layout(binding = 3) uniform sampler2D u_local_wx_field;
layout(std430, binding = 0) readonly buffer InstalledBounds { vec4 bounds[]; };
uniform vec3 u_globe; // centre latitude, longitude, and radius / viewport height
uniform float u_aspect;
uniform int u_region_count;
uniform vec4 u_wx_geo; // lon_min, lat_min, inv_lon_span, inv_lat_span of the published model
uniform vec4 u_local_wx_geo;
uniform vec2 u_local_wx_span_m;
uniform bool u_wx_wind;
uniform bool u_wx_cloud_rain;
uniform float u_wx_time;

vec2 hash22(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * vec3(0.1031, 0.1030, 0.0973));
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.xx + p3.yz) * p3.zy);
}

vec2 grid_uv(vec2 uv, ivec2 size) {
    return (uv * vec2(size - 1) + 0.5) / vec2(size);
}

bool sample_model(vec2 deg, out vec4 wx) {
    vec2 uv = (deg - u_wx_geo.xy) * u_wx_geo.zw;
    if (u_wx_geo.z <= 0.0 || any(lessThan(uv, vec2(0))) || any(greaterThan(uv, vec2(1)))) return false;
    wx = textureLod(u_wx_field, grid_uv(uv, textureSize(u_wx_field, 0)), 0.0);
    vec2 local = (deg - u_local_wx_geo.xy) * u_local_wx_geo.zw;
    vec2 edge_m = min(local, 1.0 - local) * u_local_wx_span_m;
    float weight = smoothstep(600.0, 2200.0, min(edge_m.x, edge_m.y));
    if (weight > 0.0)
        wx = mix(wx, textureLod(u_local_wx_field, grid_uv(local, textureSize(u_local_wx_field, 0)), 0.0), weight);
    return true;
}

bool sample_wind(vec2 deg, out vec2 wind) {
    vec4 wx;
    if (!sample_model(deg, wx)) return false;
    wind = wx.xy;
    return true;
}

vec3 wind_palette(float spd) {
    vec3 c0 = vec3(0.38, 0.78, 0.98); // light (<8 kt)
    vec3 c1 = vec3(0.32, 0.94, 0.86); // moderate (~18 kt)
    vec3 c2 = vec3(0.95, 0.88, 0.34); // fresh/strong (~30 kt)
    vec3 c3 = vec3(1.00, 0.46, 0.28); // gale (40+ kt)
    vec3 col = mix(c0, c1, smoothstep(3.0, 9.0, spd));
    col = mix(col, c2, smoothstep(9.0, 15.5, spd));
    return mix(col, c3, smoothstep(15.5, 22.0, spd));
}

// One zoom-octave of animated multi-segment curved streamlines wrapping around ridges and valleys.
float flow_streaks(vec2 mpos, float cos_lat, float cell_size, float time_s) {
    vec2 base_id = floor(mpos / cell_size);
    float best = 0.0;
    for (int oy = -1; oy <= 1; ++oy) {
        for (int ox = -1; ox <= 1; ++ox) {
            vec2 cid = base_id + vec2(float(ox), float(oy));
            vec2 h = hash22(cid);
            vec2 p0 = (cid + 0.14 + 0.72 * h) * cell_size;
            vec2 cw;
            if (!sample_wind(vec2(p0.x / cos_lat, p0.y), cw)) continue;
            float spd = length(cw);
            if (spd < 0.25) continue;
            vec2 d0 = cw / spd;
            float rate = clamp(0.24 + spd * 0.044, 0.28, 1.45);
            float phase = fract(h.x * 1.73 + h.y * 2.41 + time_s * rate);
            float life = sin(phase * 3.14159265);
            // Advect head forward along curved field, then trace 3-segment curved tail backward.
            // Keep all three segments within reach of the nine seeds searched above.
            vec2 head = p0 + d0 * ((phase - 0.35) * cell_size * 0.40);
            float seg_len = cell_size * min(0.15 + spd * 0.009, 0.26);
            vec2 cur = head;
            vec2 dir = d0;
            float best_s = 0.0;
            for (int s = 0; s < 3; ++s) {
                vec2 sw;
                if (sample_wind(vec2(cur.x / cos_lat, cur.y), sw) && length(sw) > 0.25)
                    dir = normalize(sw);
                vec2 prev = cur - dir * seg_len;
                vec2 ba = prev - cur;
                float denom = max(1e-7, dot(ba, ba));
                float u = clamp(dot(mpos - cur, ba) / denom, 0.0, 1.0);
                float dist = length((mpos - cur) - ba * u) / cell_size;
                float t_tail = (float(s) + u) / 3.0;
                float half_w = mix(0.048, 0.011, t_tail);
                float seg_mask = 1.0 - smoothstep(half_w * 0.42, half_w + 0.022, dist);
                float fade = mix(1.0, 0.12, pow(t_tail, 0.72));
                best_s = max(best_s, seg_mask * fade);
                cur = prev;
            }
            float val = best_s * (0.28 + 0.72 * life);
            best = max(best, val);
        }
    }
    return best;
}

void main() {
    vec2 p = (v_uv - .5) * vec2(u_aspect, 1.0) / u_globe.z;
    float r2 = dot(p, p);
    vec3 space = mix(vec3(.023, .042, .061), vec3(.068, .106, .149), v_uv.y);
    vec3 color = space;
    if (r2 <= 1.0) {
        float z = sqrt(max(0.0, 1.0 - r2));
        float sl = sin(u_globe.x), cl = cos(u_globe.x);
        float lat = asin(clamp(p.y * cl + z * sl, -1.0, 1.0));
        float lon = u_globe.y + atan(p.x, z * cl - p.y * sl);
        vec2 geo = vec2(fract(lon / 6.2831853 + .5), .5 - lat / 3.14159265);
        float land = texture(u_land, geo).r;
        float coast = 1.0 - smoothstep(.02,.28,abs(land - .5));
        color = mix(vec3(.116, .137, .159), vec3(.37, .41, .45), land) + .052 * coast;
        vec2 degrees = vec2(geo.x * 360.0 - 180.0, lat * 57.29578);
        bool installed = false;
        int relief_layer = -1;
        vec2 relief_uv = vec2(0);
        vec2 relief_scale = vec2(1);
        vec2 geo_dx = dFdx(degrees), geo_dy = dFdy(degrees);
        for (int i = 0; i < u_region_count; ++i) {
            vec4 b = bounds[2 * i];
            if (any(lessThan(degrees, b.xy)) || any(greaterThan(degrees, b.zw))) continue;
            installed = true;
            int layer = int(bounds[2 * i + 1].x);
            if (relief_layer < 0 && layer >= 0) {
                relief_layer = layer;
                relief_scale = 1.0 / (b.zw - b.xy);
                relief_uv = (degrees - b.xy) * relief_scale;
            }
        }
        if (installed) {
            color = mix(vec3(.072, .29, .34), vec3(.20, .49, .38), land);
            if (relief_layer >= 0) {
                vec2 texture_scale = relief_scale * vec2(1.0, -1.0);
                vec4 relief = textureGrad(u_relief, vec3(relief_uv.x, 1.0 - relief_uv.y, relief_layer),
                                          geo_dx * texture_scale, geo_dy * texture_scale);
                color = mix(color, relief.rgb, relief.a * land);
            }
        }
        // Weather coverage follows the published grid even where there is no installed relief.
        // Use one coordinate scale for the whole view so seeds don't slide sideways with latitude.
        float cos_lat = max(0.25, cos(u_globe.x));
        if (u_wx_cloud_rain) {
            vec4 wx;
            if (sample_model(degrees, wx)) {
                float cl = clamp(wx.z, 0.0, 1.0);
                // Crisp multi-scale cloud edge modulation (breaks bilinear grid smoothing when zoomed on map)
                vec2 h1 = hash22(floor(degrees * 24.0));
                vec2 f1 = fract(degrees * 24.0);
                vec2 u1 = f1 * f1 * (3.0 - 2.0 * f1);
                float n_wisp = mix(
                    mix(hash22(floor(degrees * 24.0)).x, hash22(floor(degrees * 24.0) + vec2(1, 0)).x, u1.x),
                    mix(hash22(floor(degrees * 24.0) + vec2(0, 1)).x, hash22(floor(degrees * 24.0) + vec2(1, 1)).x, u1.x),
                    u1.y);
                float cl_mod = clamp(cl * (0.86 + 0.28 * n_wisp), 0.0, 1.0);
                // Clear thin haze floor (< 0.08) so dry valleys stay crisp while cloud banks pop like 0.3.6 satellite map!
                float cl_vis = smoothstep(0.06, 0.92, cl_mod);
                if (cl_vis > 0.004) {
                    vec2 cell_deg = 1.0 / max(vec2(textureSize(u_wx_field, 0)) * u_wx_geo.zw, vec2(1e-4));
                    float dsx = max(cell_deg.x * 0.85, 0.015);
                    float dsy = max(cell_deg.y * 0.85, 0.015);
                    vec4 wx_e, wx_w, wx_n, wx_s;
                    float ce = sample_model(degrees + vec2( dsx, 0.0), wx_e) ? clamp(wx_e.z, 0.0, 1.0) : cl;
                    float cw = sample_model(degrees + vec2(-dsx, 0.0), wx_w) ? clamp(wx_w.z, 0.0, 1.0) : cl;
                    float cn = sample_model(degrees + vec2(0.0,  dsy), wx_n) ? clamp(wx_n.z, 0.0, 1.0) : cl;
                    float cs = sample_model(degrees + vec2(0.0, -dsy), wx_s) ? clamp(wx_s.z, 0.0, 1.0) : cl;
                    float slope_n = ((cn - cs) - (ce - cw)) * 0.5;
                    float light = 0.14 * tanh(clamp(16.0 * slope_n, -8.0, 8.0));
                    float cloud_alpha = 1.0 - exp(-3.4 * cl_vis);
                    vec3 cloud_col = clamp(vec3(0.86, 0.91, 0.97) + vec3(light * 0.95, light, light * 1.08),
                                           vec3(0.68, 0.74, 0.82), vec3(1.0));
                    vec4 wx_sh;
                    float cl_sh = sample_model(degrees + vec2(-dsx * 1.2, dsy * 1.2), wx_sh) ? clamp(wx_sh.z, 0.0, 1.0) : cl;
                    float sh_alpha = (1.0 - exp(-2.8 * smoothstep(0.08, 0.90, cl_sh))) * 0.48;
                    color = mix(color * (1.0 - sh_alpha), cloud_col, cloud_alpha * 0.94);
                }
                vec3 precip = mix(vec3(.17,.71,.56), vec3(.98,.76,.20), smoothstep(.2, 8.0, wx.w));
                precip = mix(precip, vec3(.94,.24,.28), smoothstep(8.0, 28.0, wx.w));
                float light_rain = .30 * smoothstep(.05, .65, wx.w);
                float stronger_rain = .38 * smoothstep(.65, 6.5, wx.w) + .17 * smoothstep(8.0, 28.0, wx.w);
                color = mix(color, precip, light_rain + stronger_rain);
            }
        }
        if (u_wx_wind) {
            vec2 wind;
            if (sample_wind(degrees, wind)) {
                // Dual-octave zoom-adaptive flowmap streamlines stay crisp from globe to valley zoom.
                vec2 mpos = vec2(degrees.x * cos_lat, degrees.y);
                float target_cell = clamp(2.2 / max(0.45, u_globe.z), 0.018, 0.48);
                float oct_f = log2(target_cell);
                float oct0 = floor(oct_f);
                float blend = fract(oct_f);
                float cell0 = exp2(oct0);
                float f0 = flow_streaks(mpos, cos_lat, cell0, u_wx_time);
                float f1 = flow_streaks(mpos, cos_lat, cell0 * 2.0, u_wx_time * 0.72);
                float flow = mix(f0, f1, blend);
                vec3 streak_col = mix(wind_palette(length(wind)), vec3(0.96, 0.99, 1.0), 0.40);
                color = mix(color, streak_col, clamp(flow * 0.94, 0.0, 0.96));
            }
        }
        vec2 grid = degrees / (u_globe.z < 4.0 ? 15.0 : 1.0);
        vec2 cell = abs(fract(grid - .5) - .5) / max(fwidth(grid), vec2(.001));
        color += (1.0 - smoothstep(.15, 1.0, min(cell.x, cell.y))) * .047;
        color *= .74 + .26 * max(0, dot(vec3(p, z), normalize(vec3(-.3,.5,1))));
        color = mix(space, color, smoothstep(0, max(fwidth(r2), .00001), 1.0-r2));
    }
    frag_color = vec4(color, 1.0);
}
