cbuffer TestSceneCB : register(b0)
{
    float4x4 world_view_proj;
    float4x4 world_mat;
    uint2 viewport_size;
    uint  scene_mode;    // 0=MotionGrid2D, 1=Parallax2D, 2=Orbital3D, 3=Corridor3D
    uint  hud_mode;      // 0=None, 1=Shooter, 2=ActionRPG, 3=OpenWorld, 4=Platformer, 5=MOBA
    float time_sec;
    float motion_phase;
    uint  frame_index;
    uint  cut_flash;
};

struct QuadVSOut
{
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

QuadVSOut VSTestQuad(uint vid : SV_VertexID)
{
    QuadVSOut o;
    float2 p = float2((vid == 2) ? 3.0f : -1.0f, (vid == 1) ? 3.0f : -1.0f);
    o.pos = float4(p, 0.0f, 1.0f);
    o.uv  = float2((p.x + 1.0f) * 0.5f, (1.0f - p.y) * 0.5f);
    return o;
}

struct Scene3DVSIn
{
    float3 pos    : POSITION;
    float3 normal : NORMAL;
    float2 uv     : TEXCOORD0;
    float  mat_id : TEXCOORD1;
};

struct Scene3DVSOut
{
    float4 pos       : SV_Position;
    float3 world_pos : TEXCOORD0;
    float3 normal    : TEXCOORD1;
    float2 uv        : TEXCOORD2;
    float  mat_id    : TEXCOORD3;
};

Scene3DVSOut VS3DScene(Scene3DVSIn i)
{
    Scene3DVSOut o;
    o.pos = mul(float4(i.pos, 1.0f), world_view_proj);
    o.world_pos = mul(float4(i.pos, 1.0f), world_mat).xyz;
    o.normal = normalize(mul(float4(i.normal, 0.0f), world_mat).xyz);
    o.uv = i.uv;
    o.mat_id = i.mat_id;
    return o;
}

float4 PS3DScene(Scene3DVSOut i) : SV_Target
{
    float3 n = normalize(i.normal);
    float3 light_dir = normalize(float3(0.45f, 0.80f, -0.40f));
    float3 fill_dir  = normalize(float3(-0.60f, 0.25f, 0.70f));

    float ndl = saturate(dot(n, light_dir));
    float fill = saturate(dot(n, fill_dir)) * 0.35f;
    float3 view_dir = normalize(float3(0.0f, 1.8f, -5.0f) - i.world_pos);
    float3 half_v = normalize(light_dir + view_dir);
    float spec = pow(saturate(dot(n, half_v)), 36.0f) * 0.45f;
    float rim = pow(1.0f - saturate(dot(n, view_dir)), 3.0f) * 0.28f;

    float3 base_col = float3(0.18f, 0.22f, 0.30f);

    if (i.mat_id < 0.5f)
    {
        // Floor / Corridor panels: crisp geometric checker + grid lines
        float2 g = i.uv * float2(14.0f, 14.0f);
        float2 cell = floor(g);
        float2 f = frac(g);
        float chk = fmod(abs(cell.x + cell.y), 2.0f);
        float line_m = step(f.x, 0.05f) + step(f.y, 0.05f);
        float3 c_dark = (cut_flash != 0u) ? float3(0.10f, 0.14f, 0.20f) : float3(0.11f, 0.13f, 0.18f);
        float3 c_lite = (cut_flash != 0u) ? float3(0.20f, 0.27f, 0.36f) : float3(0.22f, 0.25f, 0.33f);
        base_col = lerp(c_dark, c_lite, chk);
        base_col = lerp(base_col, float3(0.35f, 0.46f, 0.62f), saturate(line_m) * 0.45f);
    }
    else if (i.mat_id < 1.5f)
    {
        // Center orbital ring: high-contrast spiral bands
        float spiral = frac(i.uv.x * 12.0f + i.uv.y * 2.0f);
        float band = step(0.5f, spiral);
        float stripe = step(0.88f, frac(i.uv.y * 8.0f));
        float3 warm_a = (cut_flash != 0u) ? float3(0.20f, 0.66f, 0.92f) : float3(0.95f, 0.46f, 0.14f);
        float3 warm_b = float3(0.18f, 0.21f, 0.27f);
        base_col = lerp(warm_b, warm_a, band);
        base_col = lerp(base_col, float3(0.96f, 0.96f, 0.96f), stripe * 0.75f);
    }
    else
    {
        // Orbiting pillars / foreground targets: crisp cyan/slate bands
        float band = step(0.5f, frac(i.uv.y * 5.0f));
        float edge = step(0.88f, max(frac(i.uv.x * 4.0f), 1.0f - frac(i.uv.x * 4.0f)));
        float3 fg_a = (cut_flash != 0u) ? float3(0.92f, 0.40f, 0.25f) : float3(0.16f, 0.76f, 0.86f);
        float3 fg_b = float3(0.14f, 0.18f, 0.24f);
        base_col = lerp(fg_b, fg_a, band);
        base_col = lerp(base_col, float3(0.92f, 0.96f, 1.0f), edge * 0.6f);
    }

    float3 lit = base_col * (0.24f + 0.76f * ndl + fill) + float3(1.0f, 0.98f, 0.94f) * spec + float3(0.35f, 0.58f, 0.90f) * rim;
    float dist = length(i.world_pos - float3(0.0f, 1.5f, -5.0f));
    float fog = saturate((dist - 10.0f) / 22.0f);
    float3 fog_col = (cut_flash != 0u) ? float3(0.07f, 0.11f, 0.16f) : float3(0.07f, 0.09f, 0.13f);
    return float4(lerp(lit, fog_col, fog), 1.0f);
}

float RectMask(float2 p, float2 min_p, float2 max_p)
{
    float2 s = step(min_p, p) * step(p, max_p);
    return s.x * s.y;
}

float BorderMask(float2 p, float2 min_p, float2 max_p, float thickness)
{
    float outer = RectMask(p, min_p, max_p);
    float inner = RectMask(p, min_p + thickness, max_p - thickness);
    return saturate(outer - inner);
}

float4 PS2DScene(QuadVSOut i) : SV_Target
{
    float2 res = max(float2(viewport_size), float2(64.0f, 64.0f));
    float2 px = i.uv * res;
    float3 bg = (cut_flash != 0u) ? float3(0.08f, 0.12f, 0.17f) : float3(0.07f, 0.09f, 0.13f);

    if (scene_mode == 0u)
    {
        // 2D Motion Grid: multi-speed bars, vernier cadence scale, and diagonal target
        float gx = step(fmod(px.x, 48.0f), 1.0f);
        float gy = step(fmod(px.y, 48.0f), 1.0f);
        float3 col = lerp(bg, float3(0.12f, 0.16f, 0.23f), saturate(gx + gy));

        // Band 1 (top): 3 panning high-contrast bars (420 px/s) with 2px white edge
        float y1a = res.y * 0.18f;
        float y1b = res.y * 0.36f;
        if (px.y >= y1a && px.y <= y1b)
        {
            col = float3(0.09f, 0.12f, 0.18f);
            float period = max(240.0f, res.x * 0.28f);
            float x_mod = fmod(px.x - fmod(time_sec * 420.0f, period) + period * 4.0f, period);
            if (x_mod < 60.0f)
            {
                bool is_edge = (x_mod < 2.0f || x_mod > 58.0f);
                col = is_edge ? float3(0.98f, 0.98f, 0.98f) : float3(0.94f, 0.45f, 0.15f);
            }
        }

        // Band 2 (middle): Stationary tick ruler + fast gliding vernier block (600 px/s)
        float y2a = res.y * 0.42f;
        float y2b = res.y * 0.62f;
        if (px.y >= y2a && px.y <= y2b)
        {
            col = float3(0.06f, 0.08f, 0.12f);
            if (px.y < y2a + 10.0f || px.y > y2b - 10.0f)
            {
                float tick = step(fmod(px.x, 24.0f), 1.5f);
                col = lerp(col, float3(0.45f, 0.52f, 0.65f), tick);
            }
            float span = res.x + 80.0f;
            float bx = -40.0f + fmod(time_sec * 600.0f, span);
            if (px.x >= bx - 22.0f && px.x <= bx + 22.0f && px.y >= y2a + 14.0f && px.y <= y2b - 14.0f)
            {
                float inner_x = abs(px.x - bx);
                col = (inner_x < 1.5f) ? float3(1.0f, 1.0f, 1.0f) : float3(0.16f, 0.78f, 0.90f);
            }
        }

        // Band 3 (bottom): Moving picket bars (280 px/s) + bouncing diagonal sprite
        float y3a = res.y * 0.68f;
        float y3b = res.y * 0.86f;
        if (px.y >= y3a && px.y <= y3b)
        {
            float p_x = fmod(px.x - fmod(time_sec * 280.0f, 40.0f) + 80.0f, 40.0f);
            float bar = step(p_x, 18.0f);
            col = lerp(float3(0.10f, 0.13f, 0.19f), float3(0.32f, 0.44f, 0.66f), bar);

            // Diagonal triangle-wave bouncing diamond
            float tx = abs(frac(time_sec * 0.35f) * 2.0f - 1.0f);
            float ty = abs(frac(time_sec * 0.55f) * 2.0f - 1.0f);
            float2 dpos = float2(lerp(80.0f, res.x - 80.0f, tx), lerp(y3a + 24.0f, y3b - 24.0f, ty));
            float md = abs(px.x - dpos.x) + abs(px.y - dpos.y);
            if (md < 22.0f)
            {
                col = (md > 18.0f) ? float3(1.0f, 1.0f, 1.0f) : float3(0.95f, 0.72f, 0.18f);
            }
        }

        return float4(col, 1.0f);
    }
    else
    {
        // Scene 1: 2D Parallax Scroller (3 depth layers + foreground fast sprite)
        float t = i.uv.y;
        float3 sky = lerp(float3(0.06f, 0.10f, 0.18f), float3(0.16f, 0.25f, 0.38f), saturate(t * 1.25f));
        if (cut_flash != 0u)
        {
            sky = lerp(float3(0.12f, 0.09f, 0.18f), float3(0.28f, 0.19f, 0.30f), saturate(t * 1.25f));
        }
        float3 col = sky;

        // Far star/grid layer (45 px/s)
        float sx = fmod(px.x + time_sec * 45.0f, 120.0f);
        float sy = fmod(px.y, 90.0f);
        if (sx < 2.0f && sy < 2.0f && t < 0.65f)
        {
            col = float3(0.68f, 0.76f, 0.90f);
        }

        // Far ridge silhouette (110 px/s)
        float far_x = (px.x + time_sec * 110.0f) * 0.008f;
        float far_h = 0.52f + 0.10f * sin(far_x) + 0.05f * cos(far_x * 2.3f);
        if (t > far_h)
        {
            col = float3(0.12f, 0.17f, 0.26f);
        }

        // Midground platforms/blocks (260 px/s)
        float mid_period = 260.0f;
        float mid_x = fmod(px.x + time_sec * 260.0f, mid_period);
        if (t > 0.62f && t < 0.78f && mid_x < 130.0f)
        {
            bool rim_m = (mid_x < 2.0f || mid_x > 128.0f || t < 0.625f);
            col = rim_m ? float3(0.40f, 0.52f, 0.72f) : float3(0.18f, 0.24f, 0.35f);
        }

        // Ground strip (540 px/s)
        if (t >= 0.82f)
        {
            float gx = fmod(px.x + time_sec * 540.0f, 64.0f);
            float chk = step(gx, 32.0f);
            col = lerp(float3(0.14f, 0.18f, 0.24f), float3(0.24f, 0.30f, 0.40f), chk);
            if (t < 0.828f) col = float3(0.36f, 0.78f, 0.52f);
        }

        // Foreground tall pillars passing in front of mid/far layers (540 px/s)
        float fg_period = 460.0f;
        float fg_x = fmod(px.x + time_sec * 540.0f, fg_period);
        if (fg_x < 34.0f && t > 0.30f && t < 0.82f)
        {
            bool is_edge = (fg_x < 2.0f || fg_x > 32.0f || t < 0.305f);
            col = is_edge ? float3(0.95f, 0.88f, 0.72f) : float3(0.86f, 0.38f, 0.18f);
        }

        // Gliding foreground projectile/orb moving opposite direction (380 px/s)
        float orb_x = res.x - fmod(time_sec * 380.0f, res.x + 80.0f) + 40.0f;
        float orb_y = res.y * (0.48f + 0.08f * sin(time_sec * 3.1f));
        float d_orb = length(px - float2(orb_x, orb_y));
        if (d_orb < 18.0f)
        {
            col = (d_orb > 15.0f) ? float3(1.0f, 1.0f, 1.0f) : float3(0.22f, 0.88f, 0.96f);
        }

        return float4(col, 1.0f);
    }
}

// Compact 3x5 bitmap glyphs for HUD digits & labels (15 bits packed per char)
uint GlyphBits3x5(uint ch)
{
    // 0..9
    if (ch == 0u) return 0x7B6Fu;
    if (ch == 1u) return 0x2C97u;
    if (ch == 2u) return 0x73E7u;
    if (ch == 3u) return 0x73CFu;
    if (ch == 4u) return 0x5BE9u;
    if (ch == 5u) return 0x79CFu;
    if (ch == 6u) return 0x79EFu;
    if (ch == 7u) return 0x7249u;
    if (ch == 8u) return 0x7BEFu;
    if (ch == 9u) return 0x7BCFu;
    // 10 = '/', 11 = 'Q', 12 = 'W', 13 = 'E', 14 = 'R', 15 = 'N'
    if (ch == 10u) return 0x12A4u;
    if (ch == 11u) return 0x7B79u;
    if (ch == 12u) return 0x5BFDu;
    if (ch == 13u) return 0x79A7u;
    if (ch == 14u) return 0x6BADu;
    return 0x5FEDu;
}

float SampleGlyph3x5(float2 local_px, float scale, uint ch)
{
    int gx = int(floor(local_px.x / scale));
    int gy = int(floor(local_px.y / scale));
    if (gx < 0 || gx >= 3 || gy < 0 || gy >= 5) return 0.0f;
    uint bit_idx = uint((4 - gy) * 3 + (2 - gx));
    uint bits = GlyphBits3x5(ch);
    return ((bits >> bit_idx) & 1u) != 0u ? 1.0f : 0.0f;
}

float4 BlendOver(float4 dst, float4 src)
{
    float out_a = src.a + dst.a * (1.0f - src.a);
    float3 out_rgb = src.rgb * src.a + dst.rgb * (1.0f - src.a);
    return float4(out_rgb, out_a);
}

float4 PSHudOverlay(QuadVSOut i) : SV_Target
{
    if (hud_mode == 0u)
    {
        return float4(0.0f, 0.0f, 0.0f, 0.0f);
    }

    float2 res = max(float2(viewport_size), float2(64.0f, 64.0f));
    float2 px = floor(i.uv * res);
    float4 out_col = float4(0.0f, 0.0f, 0.0f, 0.0f);

    if (hud_mode == 1u)
    {
        // Shooter — Static HUD: 1px center crosshair, top compass strip, bottom-left minimap, bottom-right ammo
        float2 c = floor(res * 0.5f);
        float2 dc = abs(px - c);
        bool on_cross_h = (dc.y < 1.0f && dc.x >= 4.0f && dc.x <= 13.0f);
        bool on_cross_v = (dc.x < 1.0f && dc.y >= 4.0f && dc.y <= 13.0f);
        bool on_outline = (dc.y < 2.0f && dc.x >= 3.0f && dc.x <= 14.0f) || (dc.x < 2.0f && dc.y >= 3.0f && dc.y <= 14.0f);
        if (on_cross_h || on_cross_v)
            out_col = float4(0.20f, 1.0f, 0.55f, 1.0f);
        else if (on_outline)
            out_col = float4(0.05f, 0.06f, 0.08f, 0.85f);

        // Top compass
        float2 comp_min = float2(c.x - 160.0f, 18.0f);
        float2 comp_max = float2(c.x + 160.0f, 42.0f);
        if (RectMask(px, comp_min, comp_max) > 0.5f)
        {
            out_col = BlendOver(out_col, float4(0.06f, 0.08f, 0.11f, 0.65f));
            if (BorderMask(px, comp_min, comp_max, 1.0f) > 0.5f)
                out_col = float4(0.75f, 0.82f, 0.90f, 0.95f);
            float tick = step(fmod(px.x - comp_min.x, 20.0f), 1.0f);
            if (tick > 0.5f && px.y > comp_max.y - 8.0f)
                out_col = float4(0.88f, 0.92f, 0.96f, 0.95f);
            if (SampleGlyph3x5(px - float2(c.x - 3.0f, 23.0f), 2.0f, 15u) > 0.5f)
                out_col = float4(0.98f, 0.82f, 0.30f, 1.0f);
        }

        // Bottom-left square minimap
        float2 mm_min = float2(22.0f, res.y - 166.0f);
        float2 mm_max = float2(166.0f, res.y - 22.0f);
        if (RectMask(px, mm_min, mm_max) > 0.5f)
        {
            out_col = BlendOver(out_col, float4(0.07f, 0.10f, 0.14f, 0.82f));
            float gx = step(fmod(px.x - mm_min.x, 24.0f), 1.0f);
            float gy = step(fmod(px.y - mm_min.y, 24.0f), 1.0f);
            if (gx + gy > 0.5f)
                out_col = BlendOver(out_col, float4(0.24f, 0.34f, 0.45f, 0.60f));
            if (BorderMask(px, mm_min, mm_max, 2.0f) > 0.5f)
                out_col = float4(0.85f, 0.90f, 0.96f, 1.0f);
            float2 mm_c = (mm_min + mm_max) * 0.5f;
            if (length(px - mm_c) < 4.5f)
                out_col = float4(0.25f, 0.95f, 0.55f, 1.0f);
        }

        // Bottom-right ammo box: "30 / 120"
        float2 am_min = float2(res.x - 176.0f, res.y - 72.0f);
        float2 am_max = float2(res.x - 22.0f, res.y - 22.0f);
        if (RectMask(px, am_min, am_max) > 0.5f)
        {
            out_col = BlendOver(out_col, float4(0.06f, 0.08f, 0.12f, 0.80f));
            if (BorderMask(px, am_min, am_max, 2.0f) > 0.5f)
                out_col = float4(0.85f, 0.88f, 0.94f, 1.0f);
            float2 tp = am_min + float2(16.0f, 14.0f);
            float g = 0.0f;
            g = max(g, SampleGlyph3x5(px - (tp + float2(0.0f, 0.0f)), 4.0f, 3u));
            g = max(g, SampleGlyph3x5(px - (tp + float2(16.0f, 0.0f)), 4.0f, 0u));
            g = max(g, SampleGlyph3x5(px - (tp + float2(36.0f, 0.0f)), 4.0f, 10u));
            g = max(g, SampleGlyph3x5(px - (tp + float2(56.0f, 0.0f)), 4.0f, 1u));
            g = max(g, SampleGlyph3x5(px - (tp + float2(72.0f, 0.0f)), 4.0f, 2u));
            g = max(g, SampleGlyph3x5(px - (tp + float2(88.0f, 0.0f)), 4.0f, 0u));
            if (g > 0.5f) out_col = float4(0.98f, 0.98f, 0.98f, 1.0f);
        }
    }
    else if (hud_mode == 2u)
    {
        // Action RPG — Mixed HUD: static frames + dynamic HP/Stamina/cooldown fills
        float cx = floor(res.x * 0.5f);
        float2 boss_min = float2(cx - 220.0f, 28.0f);
        float2 boss_max = float2(cx + 220.0f, 44.0f);
        if (RectMask(px, boss_min, boss_max) > 0.5f)
        {
            out_col = float4(0.08f, 0.07f, 0.08f, 0.88f);
            float hp_frac = 0.35f + 0.55f * (0.5f + 0.5f * cos(motion_phase * 0.45f));
            float fill_x = lerp(boss_min.x + 2.0f, boss_max.x - 2.0f, hp_frac);
            if (px.x < fill_x && px.y > boss_min.y + 2.0f && px.y < boss_max.y - 2.0f)
                out_col = float4(0.76f, 0.14f, 0.16f, 1.0f);
            if (BorderMask(px, boss_min, boss_max, 2.0f) > 0.5f)
                out_col = float4(0.78f, 0.68f, 0.46f, 1.0f);
        }

        // Bottom-left HP / FP / Stamina bars
        float3 bar_cols[3] = {
            float3(0.80f, 0.16f, 0.18f),
            float3(0.18f, 0.48f, 0.86f),
            float3(0.20f, 0.72f, 0.34f)
        };
        float bar_fracs[3] = {
            0.82f,
            0.64f,
            0.30f + 0.65f * abs(frac(motion_phase * 0.30f) * 2.0f - 1.0f)
        };
        [unroll]
        for (int b = 0; b < 3; ++b)
        {
            float by = res.y - 92.0f + float(b) * 22.0f;
            float2 bmin = float2(24.0f, by);
            float2 bmax = float2(260.0f - float(b) * 18.0f, by + 14.0f);
            if (RectMask(px, bmin, bmax) > 0.5f)
            {
                out_col = float4(0.08f, 0.08f, 0.10f, 0.90f);
                float fx = lerp(bmin.x + 2.0f, bmax.x - 2.0f, bar_fracs[b]);
                if (px.x < fx && px.y > bmin.y + 2.0f && px.y < bmax.y - 2.0f)
                    out_col = float4(bar_cols[b], 1.0f);
                if (BorderMask(px, bmin, bmax, 1.5f) > 0.5f)
                    out_col = float4(0.76f, 0.72f, 0.62f, 1.0f);
            }
        }

        // Bottom-right quick slots (one with vertical cooldown sweep)
        float2 q_base = float2(res.x - 118.0f, res.y - 118.0f);
        float2 q_offs[4] = {float2(24.0f, 0.0f), float2(0.0f, 24.0f), float2(48.0f, 24.0f), float2(24.0f, 48.0f)};
        [unroll]
        for (int q = 0; q < 4; ++q)
        {
            float2 smin = q_base + q_offs[q];
            float2 smax = smin + float2(38.0f, 38.0f);
            if (RectMask(px, smin, smax) > 0.5f)
            {
                out_col = float4(0.10f, 0.11f, 0.14f, 0.88f);
                if (q == 2)
                {
                    float cd = frac(motion_phase * 0.4f);
                    if (px.y > lerp(smin.y, smax.y, cd))
                        out_col = float4(0.24f, 0.52f, 0.85f, 0.85f);
                }
                if (BorderMask(px, smin, smax, 2.0f) > 0.5f)
                    out_col = float4(0.80f, 0.74f, 0.56f, 1.0f);
            }
        }
    }
    else if (hud_mode == 3u)
    {
        // Open-World — Dynamic HUD: translucent panels + rotating minimap + animated subtitle
        float2 mc = float2(96.0f, res.y - 96.0f);
        float md = length(px - mc);
        if (md <= 72.0f)
        {
            out_col = float4(0.07f, 0.10f, 0.15f, 0.68f);
            float ang = motion_phase * 0.7f;
            float2 rel = px - mc;
            float2 rot = float2(rel.x * cos(ang) - rel.y * sin(ang), rel.x * sin(ang) + rel.y * cos(ang));
            float mg = step(fmod(abs(rot.x), 22.0f), 1.0f) + step(fmod(abs(rot.y), 22.0f), 1.0f);
            if (mg > 0.5f)
                out_col = BlendOver(out_col, float4(0.28f, 0.52f, 0.72f, 0.45f));
            float2 blip = float2(cos(motion_phase * 1.1f) * 36.0f, sin(motion_phase * 0.8f) * 28.0f);
            if (length(rel - blip) < 5.0f)
                out_col = float4(0.98f, 0.76f, 0.22f, 1.0f);
            if (md >= 69.0f)
                out_col = float4(0.75f, 0.85f, 0.96f, 0.92f);
        }

        // Top-right translucent quest tracker
        float2 qt_min = float2(res.x - 242.0f, 24.0f);
        float2 qt_max = float2(res.x - 22.0f, 110.0f);
        if (RectMask(px, qt_min, qt_max) > 0.5f)
        {
            out_col = BlendOver(out_col, float4(0.06f, 0.08f, 0.12f, 0.58f));
            if (BorderMask(px, qt_min, qt_max, 1.0f) > 0.5f)
                out_col = float4(0.62f, 0.78f, 0.94f, 0.80f);
            if (RectMask(px, qt_min + float2(14.0f, 16.0f), qt_min + float2(140.0f, 24.0f)) > 0.5f)
                out_col = float4(0.95f, 0.82f, 0.38f, 0.92f);
            float pulse_w = 120.0f + 50.0f * sin(motion_phase * 1.3f);
            if (RectMask(px, qt_min + float2(14.0f, 40.0f), qt_min + float2(14.0f + pulse_w, 46.0f)) > 0.5f)
                out_col = float4(0.84f, 0.90f, 0.96f, 0.85f);
            if (RectMask(px, qt_min + float2(14.0f, 58.0f), qt_min + float2(170.0f, 64.0f)) > 0.5f)
                out_col = float4(0.72f, 0.80f, 0.88f, 0.75f);
        }

        // Bottom-center subtitle bar (width changes every 2s)
        float sub_phase = floor(fmod(motion_phase * 0.5f, 3.0f));
        float sub_half = 130.0f + sub_phase * 45.0f;
        float2 sb_min = float2(res.x * 0.5f - sub_half, res.y - 54.0f);
        float2 sb_max = float2(res.x * 0.5f + sub_half, res.y - 24.0f);
        if (RectMask(px, sb_min, sb_max) > 0.5f)
        {
            out_col = BlendOver(out_col, float4(0.03f, 0.04f, 0.06f, 0.62f));
            if (RectMask(px, sb_min + float2(18.0f, 12.0f), sb_max - float2(18.0f, 12.0f)) > 0.5f)
                out_col = float4(0.96f, 0.96f, 0.94f, 0.92f);
        }
    }
    else if (hud_mode == 4u)
    {
        // Platformer — 1px Pixel HUD: hard un-antialiased pixel hearts & score
        float2 ppx = floor(px * 0.5f) * 2.0f;
        [unroll]
        for (int h = 0; h < 5; ++h)
        {
            float2 hmin = float2(24.0f + float(h) * 30.0f, 24.0f);
            float2 hmax = hmin + float2(22.0f, 20.0f);
            if (RectMask(ppx, hmin, hmax) > 0.5f)
            {
                out_col = float4(0.92f, 0.20f, 0.26f, 1.0f);
                if (BorderMask(ppx, hmin, hmax, 2.0f) > 0.5f)
                    out_col = float4(0.98f, 0.98f, 0.98f, 1.0f);
            }
        }

        // Top-right pixel coin counter
        float2 sc_min = float2(res.x - 136.0f, 22.0f);
        float2 sc_max = float2(res.x - 22.0f, 52.0f);
        if (RectMask(ppx, sc_min, sc_max) > 0.5f)
        {
            out_col = float4(0.08f, 0.09f, 0.13f, 0.92f);
            if (BorderMask(ppx, sc_min, sc_max, 2.0f) > 0.5f)
                out_col = float4(0.95f, 0.95f, 0.95f, 1.0f);
            uint val = uint(motion_phase * 4.0f) % 1000u;
            uint d0 = (val / 100u) % 10u;
            uint d1 = (val / 10u) % 10u;
            uint d2 = val % 10u;
            float2 tp = sc_min + float2(34.0f, 6.0f);
            float g = 0.0f;
            g = max(g, SampleGlyph3x5(ppx - tp, 3.0f, d0));
            g = max(g, SampleGlyph3x5(ppx - (tp + float2(14.0f, 0.0f)), 3.0f, d1));
            g = max(g, SampleGlyph3x5(ppx - (tp + float2(28.0f, 0.0f)), 3.0f, d2));
            if (g > 0.5f) out_col = float4(0.98f, 0.85f, 0.25f, 1.0f);
            if (RectMask(ppx, sc_min + float2(10.0f, 8.0f), sc_min + float2(22.0f, 22.0f)) > 0.5f)
                out_col = float4(0.98f, 0.82f, 0.18f, 1.0f);
        }

        // Bottom-left static ability square
        float2 ab_min = float2(24.0f, res.y - 72.0f);
        float2 ab_max = float2(72.0f, res.y - 24.0f);
        if (RectMask(ppx, ab_min, ab_max) > 0.5f)
        {
            out_col = float4(0.10f, 0.14f, 0.22f, 0.95f);
            if (BorderMask(ppx, ab_min, ab_max, 2.0f) > 0.5f)
                out_col = float4(0.95f, 0.95f, 0.95f, 1.0f);
        }
    }
    else if (hud_mode == 5u)
    {
        // MOBA — Dense Ability Bar + corner minimap + top team strip
        float cx = floor(res.x * 0.5f);
        float mm_size = (res.x < 760.0f) ? 124.0f : 156.0f;
        float2 mm_min = float2(res.x - 18.0f - mm_size, res.y - 18.0f - mm_size);
        float2 mm_max = float2(res.x - 18.0f, res.y - 18.0f);
        float bar_cx = min(cx, max(204.0f, mm_min.x - 16.0f - 196.0f));
        float2 bar_min = float2(bar_cx - 196.0f, res.y - 84.0f);
        float2 bar_max = float2(bar_cx + 196.0f, res.y - 16.0f);
        if (RectMask(px, bar_min, bar_max) > 0.5f)
        {
            out_col = float4(0.06f, 0.08f, 0.12f, 0.90f);
            if (BorderMask(px, bar_min, bar_max, 2.0f) > 0.5f)
                out_col = float4(0.68f, 0.60f, 0.40f, 1.0f);

            // 6 ability slots
            uint glyphs[6] = {11u, 12u, 13u, 14u, 1u, 2u};
            [unroll]
            for (int s = 0; s < 6; ++s)
            {
                float2 smin = bar_min + float2(14.0f + float(s) * 62.0f, 10.0f);
                float2 smax = smin + float2(48.0f, 36.0f);
                if (RectMask(px, smin, smax) > 0.5f)
                {
                    out_col = float4(0.14f, 0.22f, 0.34f, 1.0f);
                    if (s == 1 || s == 3)
                    {
                        float cd = frac(motion_phase * (0.25f + 0.12f * float(s)));
                        if (px.y > lerp(smin.y, smax.y, cd))
                            out_col = float4(0.20f, 0.58f, 0.88f, 1.0f);
                    }
                    if (BorderMask(px, smin, smax, 1.5f) > 0.5f)
                        out_col = float4(0.84f, 0.78f, 0.60f, 1.0f);
                    if (SampleGlyph3x5(px - (smin + float2(18.0f, 10.0f)), 3.0f, glyphs[s]) > 0.5f)
                        out_col = float4(0.96f, 0.96f, 0.98f, 1.0f);
                }
            }
            // HP & MP bars below slots
            if (RectMask(px, bar_min + float2(14.0f, 52.0f), bar_max - float2(14.0f, 10.0f)) > 0.5f)
                out_col = float4(0.18f, 0.76f, 0.36f, 1.0f);
            if (RectMask(px, bar_min + float2(14.0f, 60.0f), bar_max - float2(46.0f, 4.0f)) > 0.5f)
                out_col = float4(0.18f, 0.52f, 0.92f, 1.0f);
        }

        // Bottom-right dense minimap with diagonal lane & moving dots
        if (RectMask(px, mm_min, mm_max) > 0.5f)
        {
            out_col = float4(0.06f, 0.09f, 0.10f, 0.90f);
            float2 rel = (px - mm_min) / (mm_max - mm_min);
            if (abs((1.0f - rel.y) - rel.x) < 0.04f)
                out_col = float4(0.24f, 0.32f, 0.34f, 1.0f);
            float2 d1 = lerp(mm_min + 22.0f, mm_max - 22.0f, frac(motion_phase * 0.18f));
            float2 d2 = lerp(mm_max - 24.0f, mm_min + 24.0f, frac(motion_phase * 0.22f + 0.3f));
            if (length(px - d1) < 4.5f) out_col = float4(0.25f, 0.85f, 0.96f, 1.0f);
            if (length(px - d2) < 4.5f) out_col = float4(0.95f, 0.28f, 0.28f, 1.0f);
            if (BorderMask(px, mm_min, mm_max, 2.0f) > 0.5f)
                out_col = float4(0.72f, 0.65f, 0.44f, 1.0f);
        }

        // Top-center team portrait strip
        [unroll]
        for (int p = 0; p < 4; ++p)
        {
            float2 pmin = float2(cx - 104.0f + float(p) * 54.0f, 16.0f);
            float2 pmax = pmin + float2(44.0f, 28.0f);
            if (RectMask(px, pmin, pmax) > 0.5f)
            {
                out_col = float4(0.12f, 0.15f, 0.20f, 0.90f);
                if (BorderMask(px, pmin, pmax, 1.5f) > 0.5f)
                    out_col = float4(0.70f, 0.76f, 0.84f, 1.0f);
            }
        }
    }

    return out_col;
}
