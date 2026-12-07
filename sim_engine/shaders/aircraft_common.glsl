// Shared tonemapping, normal mapping, procedural micro-grain, and glass crack helpers for aircraft.frag.

vec3 agx_tonemap(vec3 val) {
    val = max(val, vec3(0.0));
    const mat3 agx_mat = mat3(
        vec3(0.84247906, 0.04232824, 0.04237565),
        vec3(0.07843360, 0.87846864, 0.07843360),
        vec3(0.07922375, 0.07916613, 0.87914297)
    );
    const mat3 agx_mat_inv = mat3(
        vec3( 1.19687900, -0.05289685, -0.05297185),
        vec3(-0.09802088,  1.15190313, -0.09804345),
        vec3(-0.09902975, -0.09896118,  1.15107367)
    );
    vec3 v = agx_mat * val;
    v = clamp((log2(max(v, vec3(1e-6))) - (-12.47393)) / (4.026069 - (-12.47393)), 0.0, 1.0);
    vec3 v2 = v * v;
    vec3 v4 = v2 * v2;
    vec3 c = +15.5 * v4 * v2 - 40.14 * v4 * v + 31.96 * v4 - 6.868 * v2 * v + 0.4298 * v2 + 0.1191 * v - 0.00232;
    return clamp(agx_mat_inv * c, 0.0, 1.0);
}

vec3 native_display_color(vec3 linear_color) {
    if (u_native_output == 0) return linear_color;
    vec3 srgb = agx_tonemap(linear_color * u_output_exposure);
    srgb = max(srgb, vec3(0.0));
    srgb = srgb * (0.97 + 0.03 * srgb);
    srgb = mix(srgb, smoothstep(vec3(0.008), vec3(0.992), srgb), 0.14);
    float luma = dot(srgb, vec3(0.2126, 0.7152, 0.0722));
    float max_c = max(srgb.r, max(srgb.g, srgb.b));
    float min_c = min(srgb.r, min(srgb.g, srgb.b));
    float cur_sat = (max_c - min_c) / max(0.001, max_c);
    float vib_boost = 1.12 + 0.08 * (1.0 - cur_sat);
    srgb = clamp(mix(vec3(luma), srgb, vib_boost), 0.0, 1.0);
    return vec3(
        textureLod(u_output_lut, vec2(srgb.r, 0.5), 0.0).r,
        textureLod(u_output_lut, vec2(srgb.g, 0.5), 0.0).g,
        textureLod(u_output_lut, vec2(srgb.b, 0.5), 0.0).b
    );
}

vec3 perturb_normal(vec3 N, vec3 pos, vec2 uv, vec3 map_n, float strength) {
    vec3 dp1 = dFdx(pos);
    vec3 dp2 = dFdy(pos);
    vec2 duv1 = dFdx(uv);
    vec2 duv2 = dFdy(uv);
    vec3 dp2perp = cross(dp2, N);
    vec3 dp1perp = cross(N, dp1);
    vec3 T = dp2perp * duv1.x + dp1perp * duv2.x;
    vec3 B = dp2perp * duv1.y + dp1perp * duv2.y;
    float invmax = inversesqrt(max(dot(T, T), dot(B, B)) + 1e-8);
    mat3 TBN = mat3(T * invmax, B * invmax, N);
    vec3 tn = normalize(vec3(map_n.xy * strength, max(0.15, map_n.z)));
    return normalize(TBN * tn);
}

// Fast zero-trig tactile micro-grain for vinyl/leather & bead-blasted aluminum panel finish (~4 ALU ops!)
float cabin_hash3(vec3 p) {
    vec3 q = fract(p * vec3(0.1031, 0.1030, 0.0973));
    q += dot(q, q.yxz + 33.33);
    return fract((q.x + q.y) * q.z);
}
float cabin_grain(vec3 p) {
    vec3 i = floor(p);
    vec3 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    float n0 = mix(cabin_hash3(i), cabin_hash3(i + vec3(1.0, 0.0, 0.0)), f.x);
    float n1 = mix(cabin_hash3(i + vec3(0.0, 1.0, 0.0)), cabin_hash3(i + vec3(1.0, 1.0, 0.0)), f.x);
    return mix(n0, n1, f.y);
}

// Procedural glass spiderweb shatter + crazing field anchored at impact focal point.
float glass_crack_mask(vec2 uv, float crack, bool front_glass) {
    if (crack < 0.02) return 0.0;
    vec2 orig = front_glass ? vec2(0.42, 0.44) : vec2(0.48, 0.46);
    vec2 d = (uv - orig) * (front_glass ? vec2(1.15, 1.35) : vec2(1.0, 1.25));
    float rad = length(d);
    float reach = mix(0.08, 0.85, sqrt(crack));
    if (rad > reach) return 0.0;
    float env = 1.0 - smoothstep(reach * 0.45, reach, rad);
    float ang = atan(d.y, d.x);
    float n1 = cabin_grain(vec3(d * 19.0, 3.1));
    float n2 = cabin_grain(vec3(d * 48.0, 8.7));
    float rays = abs(fract((ang / 6.2831853) * 13.0 + (n1 - 0.5) * 0.48 + rad * 1.4) - 0.5) * 2.0;
    float ray_line = 1.0 - smoothstep(0.0, mix(0.045, 0.12, crack) / max(0.08, rad * 3.2), rays);
    float ring_pos = rad * (14.0 + crack * 8.0) + (n2 - 0.5) * 1.35;
    float rings = abs(fract(ring_pos) - 0.5) * 2.0;
    float ring_line = (1.0 - smoothstep(0.0, 0.085, rings)) * smoothstep(0.04, 0.14, rad);
    float core = (1.0 - smoothstep(0.02, 0.095, rad)) * smoothstep(0.20, 0.90, crack);
    return clamp(max(max(ray_line, ring_line * 0.85), core) * env, 0.0, 1.0);
}

// High-resolution triplanar procedural PBR detail sampling for F2/F3 cockpits (unit 11).
void sample_cockpit_pbr_detail(sampler2DArray det_arr, vec3 obj_pos, vec3 N, int mat_class,
                               out vec3 out_nrm, out float out_rough_delta, out float out_ao) {
    vec3 w = abs(N);
    w = pow(max(w, vec3(1e-4)), vec3(4.0));
    w /= max(1e-4, w.x + w.y + w.z);
    float freq = (mat_class == 0) ? 14.0 : (mat_class == 1 ? 18.0 : (mat_class == 2 ? 12.0 : 20.0));
    float layer = float(clamp(mat_class, 0, 3));
    vec4 sx = texture(det_arr, vec3(obj_pos.zy * freq, layer));
    vec4 sy = texture(det_arr, vec3(obj_pos.xz * freq, layer));
    vec4 sz = texture(det_arr, vec3(obj_pos.xy * freq, layer));
    vec4 d = sx * w.x + sy * w.y + sz * w.z;

    vec2 g = d.xy * 2.0 - 1.0;
    vec3 ref = (abs(N.y) < 0.92) ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
    vec3 T = normalize(cross(ref, N));
    vec3 B = cross(N, T);
    float str = (mat_class == 0) ? 0.28 : (mat_class == 1 ? 0.24 : (mat_class == 3 ? 0.28 : 0.20));
    out_nrm = normalize(N + (T * g.x + B * g.y) * str);
    out_rough_delta = (d.z - 0.5) * 0.26;
    out_ao = mix(0.84, 1.04, d.w);
}
