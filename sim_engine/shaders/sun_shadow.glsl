// Shared real-time directional sun shadow sampling (F2 2048x2048 / F3 4096x4096 PCF).
// Expects u_sun_shadow, u_sun_shadow_enable, u_sun_shadow_vp, u_sun_shadow_bounds declared above.
float sample_rt_sun_shadow_biased(vec3 rel_pos, vec3 N, vec3 L, float extra_bias) {
    if (u_sun_shadow_enable == 0) return 1.0;
    float d = length(rel_pos.xz - u_sun_shadow_bounds.xy);
    float fade = 1.0 - smoothstep(u_sun_shadow_bounds.z * 0.78, u_sun_shadow_bounds.z * 0.96, d);
    if (fade <= 0.01) return 1.0;
    vec3 pb = rel_pos + N * (0.24 + 0.48 * (1.0 - max(0.0, dot(N, L)))) + L * (0.16 + extra_bias);
    vec4 sc = u_sun_shadow_vp * vec4(pb, 1.0);
    vec3 suv = sc.xyz / max(1e-5, sc.w);
    suv.xy = suv.xy * 0.5 + 0.5;
    if (any(lessThan(suv.xy, vec2(0.002))) || any(greaterThan(suv.xy, vec2(0.998))) || suv.z <= 0.0 || suv.z >= 1.0) return 1.0;

    float tex_sz = float(max(512, textureSize(u_sun_shadow, 0).x));
    float ang = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715)))) * 6.2831853;
    float ca = cos(ang), sa = sin(ang);
    mat2 rot = mat2(ca, -sa, sa, ca);
    float rad = (tex_sz >= 3072.0 ? 1.85 : 1.35) / tex_sz;

    float pcf = 0.0;
    if (tex_sz >= 3072.0) {
        const vec2 taps[8] = vec2[8](
            vec2(-0.7071,  0.7071), vec2(-0.0001, -0.8750), vec2( 0.5303,  0.5303), vec2(-0.6250,  0.0000),
            vec2( 0.3536, -0.3536), vec2(-0.3125, -0.3125), vec2( 0.8750,  0.0000), vec2( 0.0000,  0.6250)
        );
        for (int i = 0; i < 8; ++i) {
            pcf += texture(u_sun_shadow, vec3(suv.xy + (rot * taps[i]) * rad, suv.z));
        }
        pcf *= 0.125;
    } else {
        const vec2 taps[4] = vec2[4](
            vec2(-0.7, -0.4), vec2(0.7, 0.4), vec2(-0.4, 0.7), vec2(0.4, -0.7)
        );
        for (int i = 0; i < 4; ++i) {
            pcf += texture(u_sun_shadow, vec3(suv.xy + (rot * taps[i]) * rad, suv.z));
        }
        pcf *= 0.25;
    }
    return mix(1.0, mix(0.18, 1.0, pcf), fade);
}

float sample_rt_sun_shadow(vec3 rel_pos, vec3 N, vec3 L) {
    return sample_rt_sun_shadow_biased(rel_pos, N, L, 0.0);
}
