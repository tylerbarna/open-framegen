#include "app/test_viewport.h"

#include "core/hr_check.h"
#include "core/qpc_clock.h"
#include "gpu/d3d11_context.h"
#include "gpu/shader_compiler.h"

#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>

namespace ofg {

namespace {

constexpr float kPi = 3.14159265358979323846f;

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

Vec3 operator+(const Vec3& a, const Vec3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 operator-(const Vec3& a, const Vec3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 operator*(const Vec3& a, float s) { return {a.x * s, a.y * s, a.z * s}; }

float dot3(const Vec3& a, const Vec3& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

Vec3 cross3(const Vec3& a, const Vec3& b) {
    return {
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x
    };
}

Vec3 normalize3(const Vec3& v) {
    const float len = std::sqrt(dot3(v, v));
    if (len <= 1e-6f) return {0.0f, 1.0f, 0.0f};
    return {v.x / len, v.y / len, v.z / len};
}

struct Mat4 {
    float m[4][4]{};

    static Mat4 identity() {
        Mat4 r{};
        r.m[0][0] = r.m[1][1] = r.m[2][2] = r.m[3][3] = 1.0f;
        return r;
    }

    Mat4 transposed() const {
        Mat4 r{};
        for (int i = 0; i < 4; ++i) {
            for (int j = 0; j < 4; ++j) {
                r.m[i][j] = m[j][i];
            }
        }
        return r;
    }

    static Mat4 translation(float tx, float ty, float tz) {
        Mat4 r = identity();
        r.m[3][0] = tx;
        r.m[3][1] = ty;
        r.m[3][2] = tz;
        return r;
    }

    static Mat4 scale(float sx, float sy, float sz) {
        Mat4 r{};
        r.m[0][0] = sx;
        r.m[1][1] = sy;
        r.m[2][2] = sz;
        r.m[3][3] = 1.0f;
        return r;
    }

    static Mat4 rotation_x(float rad) {
        Mat4 r = identity();
        const float c = std::cos(rad);
        const float s = std::sin(rad);
        r.m[1][1] = c;  r.m[1][2] = s;
        r.m[2][1] = -s; r.m[2][2] = c;
        return r;
    }

    static Mat4 rotation_y(float rad) {
        Mat4 r = identity();
        const float c = std::cos(rad);
        const float s = std::sin(rad);
        r.m[0][0] = c; r.m[0][2] = -s;
        r.m[2][0] = s; r.m[2][2] = c;
        return r;
    }

    static Mat4 rotation_z(float rad) {
        Mat4 r = identity();
        const float c = std::cos(rad);
        const float s = std::sin(rad);
        r.m[0][0] = c;  r.m[0][1] = s;
        r.m[1][0] = -s; r.m[1][1] = c;
        return r;
    }

    static Mat4 perspective_lh(float fov_y_rad, float aspect, float zn, float zf) {
        Mat4 r{};
        const float h = 1.0f / std::tan(fov_y_rad * 0.5f);
        const float w = h / std::max(aspect, 0.1f);
        const float q = zf / (zf - zn);
        r.m[0][0] = w;
        r.m[1][1] = h;
        r.m[2][2] = q;
        r.m[2][3] = 1.0f;
        r.m[3][2] = -zn * q;
        return r;
    }

    static Mat4 look_at_lh(const Vec3& eye, const Vec3& at, const Vec3& up) {
        const Vec3 zaxis = normalize3(at - eye);
        const Vec3 xaxis = normalize3(cross3(up, zaxis));
        const Vec3 yaxis = cross3(zaxis, xaxis);
        Mat4 r = identity();
        r.m[0][0] = xaxis.x; r.m[0][1] = yaxis.x; r.m[0][2] = zaxis.x;
        r.m[1][0] = xaxis.y; r.m[1][1] = yaxis.y; r.m[1][2] = zaxis.y;
        r.m[2][0] = xaxis.z; r.m[2][1] = yaxis.z; r.m[2][2] = zaxis.z;
        r.m[3][0] = -dot3(xaxis, eye);
        r.m[3][1] = -dot3(yaxis, eye);
        r.m[3][2] = -dot3(zaxis, eye);
        return r;
    }
};

Mat4 operator*(const Mat4& a, const Mat4& b) {
    Mat4 r{};
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) {
                sum += a.m[i][k] * b.m[k][j];
            }
            r.m[i][j] = sum;
        }
    }
    return r;
}

struct Vertex3D {
    float pos[3];
    float normal[3];
    float uv[2];
    float mat_id;
};

struct alignas(16) TestSceneCB {
    Mat4 world_view_proj;
    Mat4 world_mat;
    uint32_t viewport_size[2];
    uint32_t scene_mode;
    uint32_t hud_mode;
    float time_sec;
    float motion_phase;
    uint32_t frame_index;
    uint32_t cut_flash;
};
static_assert(sizeof(TestSceneCB) == 160, "TestSceneCB must be 160 bytes");

struct Mesh {
    std::vector<Vertex3D> vertices;
    std::vector<uint32_t> indices;
};

void append_quad(
    Mesh& m,
    const Vec3& p0, const Vec3& p1, const Vec3& p2, const Vec3& p3,
    const Vec3& n, float mat_id, float u_scale = 1.0f, float v_scale = 1.0f) {
    const uint32_t base = static_cast<uint32_t>(m.vertices.size());
    m.vertices.push_back({{p0.x, p0.y, p0.z}, {n.x, n.y, n.z}, {0.0f, 0.0f}, mat_id});
    m.vertices.push_back({{p1.x, p1.y, p1.z}, {n.x, n.y, n.z}, {u_scale, 0.0f}, mat_id});
    m.vertices.push_back({{p2.x, p2.y, p2.z}, {n.x, n.y, n.z}, {u_scale, v_scale}, mat_id});
    m.vertices.push_back({{p3.x, p3.y, p3.z}, {n.x, n.y, n.z}, {0.0f, v_scale}, mat_id});
    m.indices.push_back(base + 0);
    m.indices.push_back(base + 1);
    m.indices.push_back(base + 2);
    m.indices.push_back(base + 0);
    m.indices.push_back(base + 2);
    m.indices.push_back(base + 3);
}

Mesh build_torus_mesh(float major_r, float minor_r, int major_segs, int minor_segs, float mat_id) {
    Mesh m;
    for (int i = 0; i <= major_segs; ++i) {
        const float u = static_cast<float>(i) / static_cast<float>(major_segs);
        const float theta = u * 2.0f * kPi;
        const float ct = std::cos(theta);
        const float st = std::sin(theta);
        for (int j = 0; j <= minor_segs; ++j) {
            const float v = static_cast<float>(j) / static_cast<float>(minor_segs);
            const float phi = v * 2.0f * kPi;
            const float cp = std::cos(phi);
            const float sp = std::sin(phi);
            const float r = major_r + minor_r * cp;
            Vec3 pos{r * ct, minor_r * sp, r * st};
            Vec3 nrm{cp * ct, sp, cp * st};
            m.vertices.push_back({{pos.x, pos.y, pos.z}, {nrm.x, nrm.y, nrm.z}, {u, v}, mat_id});
        }
    }
    const int stride = minor_segs + 1;
    for (int i = 0; i < major_segs; ++i) {
        for (int j = 0; j < minor_segs; ++j) {
            const uint32_t a = static_cast<uint32_t>(i * stride + j);
            const uint32_t b = static_cast<uint32_t>((i + 1) * stride + j);
            const uint32_t c = static_cast<uint32_t>((i + 1) * stride + j + 1);
            const uint32_t d = static_cast<uint32_t>(i * stride + j + 1);
            m.indices.push_back(a); m.indices.push_back(b); m.indices.push_back(c);
            m.indices.push_back(a); m.indices.push_back(c); m.indices.push_back(d);
        }
    }
    return m;
}

Mesh build_box_mesh(float sx, float sy, float sz, float mat_id) {
    Mesh m;
    const float hx = sx * 0.5f, hy = sy * 0.5f, hz = sz * 0.5f;
    append_quad(m, {-hx, hy, -hz}, {hx, hy, -hz}, {hx, -hy, -hz}, {-hx, -hy, -hz}, {0, 0, -1}, mat_id);
    append_quad(m, {hx, hy, hz}, {-hx, hy, hz}, {-hx, -hy, hz}, {hx, -hy, hz}, {0, 0, 1}, mat_id);
    append_quad(m, {-hx, hy, hz}, {-hx, hy, -hz}, {-hx, -hy, -hz}, {-hx, -hy, hz}, {-1, 0, 0}, mat_id);
    append_quad(m, {hx, hy, -hz}, {hx, hy, hz}, {hx, -hy, hz}, {hx, -hy, -hz}, {1, 0, 0}, mat_id);
    append_quad(m, {-hx, hy, hz}, {hx, hy, hz}, {hx, hy, -hz}, {-hx, hy, -hz}, {0, 1, 0}, mat_id);
    append_quad(m, {-hx, -hy, -hz}, {hx, -hy, -hz}, {hx, -hy, hz}, {-hx, -hy, hz}, {0, -1, 0}, mat_id);
    return m;
}

Mesh build_plane_mesh(float half_w, float half_d, float y, float mat_id) {
    Mesh m;
    append_quad(m, {-half_w, y, half_d}, {half_w, y, half_d}, {half_w, y, -half_d}, {-half_w, y, -half_d}, {0, 1, 0}, mat_id, 2.0f, 2.0f);
    return m;
}

Mesh build_corridor_mesh(float mat_id) {
    Mesh m;
    const float w = 4.5f;
    const float h = 3.2f;
    const float z0 = -8.0f;
    const float z1 = 22.0f;
    // Floor, ceiling, left wall, right wall
    append_quad(m, {-w, -h, z1}, {w, -h, z1}, {w, -h, z0}, {-w, -h, z0}, {0, 1, 0}, mat_id, 1.5f, 4.0f);
    append_quad(m, {-w, h, z0}, {w, h, z0}, {w, h, z1}, {-w, h, z1}, {0, -1, 0}, mat_id, 1.5f, 4.0f);
    append_quad(m, {-w, h, z1}, {-w, h, z0}, {-w, -h, z0}, {-w, -h, z1}, {1, 0, 0}, mat_id, 4.0f, 1.2f);
    append_quad(m, {w, h, z0}, {w, h, z1}, {w, -h, z1}, {w, -h, z0}, {-1, 0, 0}, mat_id, 4.0f, 1.2f);
    // Back wall
    append_quad(m, {-w, h, z1}, {w, h, z1}, {w, -h, z1}, {-w, -h, z1}, {0, 0, -1}, mat_id, 1.5f, 1.2f);
    return m;
}

struct GpuMesh {
    Microsoft::WRL::ComPtr<ID3D11Buffer> vb;
    Microsoft::WRL::ComPtr<ID3D11Buffer> ib;
    UINT index_count = 0;

    void create(ID3D11Device* dev, const Mesh& m) {
        index_count = static_cast<UINT>(m.indices.size());
        D3D11_BUFFER_DESC vbd{};
        vbd.ByteWidth = static_cast<UINT>(m.vertices.size() * sizeof(Vertex3D));
        vbd.Usage = D3D11_USAGE_IMMUTABLE;
        vbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        D3D11_SUBRESOURCE_DATA vsd{m.vertices.data(), 0, 0};
        throw_if_failed(dev->CreateBuffer(&vbd, &vsd, &vb), "CreateBuffer(VB) failed");

        D3D11_BUFFER_DESC ibd{};
        ibd.ByteWidth = static_cast<UINT>(m.indices.size() * sizeof(uint32_t));
        ibd.Usage = D3D11_USAGE_IMMUTABLE;
        ibd.BindFlags = D3D11_BIND_INDEX_BUFFER;
        D3D11_SUBRESOURCE_DATA isd{m.indices.data(), 0, 0};
        throw_if_failed(dev->CreateBuffer(&ibd, &isd, &ib), "CreateBuffer(IB) failed");
    }

    void draw(ID3D11DeviceContext* ctx) const {
        UINT stride = sizeof(Vertex3D);
        UINT offset = 0;
        ID3D11Buffer* vbs[] = {vb.Get()};
        ctx->IASetVertexBuffers(0, 1, vbs, &stride, &offset);
        ctx->IASetIndexBuffer(ib.Get(), DXGI_FORMAT_R32_UINT, 0);
        ctx->DrawIndexed(index_count, 0, 0);
    }
};

struct TestRenderer {
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;

    Microsoft::WRL::ComPtr<ID3D11VertexShader> vs_quad;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> vs_3d;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_2d;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_3d;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_hud;
    Microsoft::WRL::ComPtr<ID3D11InputLayout> il_3d;
    Microsoft::WRL::ComPtr<ID3D11Buffer> cbuffer;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> rs_solid;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilState> ds_3d;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilState> ds_off;
    Microsoft::WRL::ComPtr<ID3D11BlendState> bs_opaque;
    Microsoft::WRL::ComPtr<ID3D11BlendState> bs_alpha;

    GpuMesh torus_mesh;
    GpuMesh pillar_mesh;
    GpuMesh floor_mesh;
    GpuMesh corridor_mesh;

    void init(ID3D11Device* d, ID3D11DeviceContext* c) {
        dev = d;
        ctx = c;
        const std::wstring hlsl = (std::filesystem::path(default_shader_dir()) / L"test_scene.hlsl").wstring();
        Microsoft::WRL::ComPtr<ID3DBlob> vs3d_blob;
        vs_quad = compile_vertex_shader(dev, hlsl, "VSTestQuad", nullptr);
        vs_3d = compile_vertex_shader(dev, hlsl, "VS3DScene", &vs3d_blob);
        ps_2d = compile_pixel_shader(dev, hlsl, "PS2DScene");
        ps_3d = compile_pixel_shader(dev, hlsl, "PS3DScene");
        ps_hud = compile_pixel_shader(dev, hlsl, "PSHudOverlay");

        const D3D11_INPUT_ELEMENT_DESC layout[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex3D, pos), D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex3D, normal), D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,    0, offsetof(Vertex3D, uv), D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 1, DXGI_FORMAT_R32_FLOAT,       0, offsetof(Vertex3D, mat_id), D3D11_INPUT_PER_VERTEX_DATA, 0},
        };
        throw_if_failed(
            dev->CreateInputLayout(
                layout, static_cast<UINT>(std::size(layout)),
                vs3d_blob->GetBufferPointer(), vs3d_blob->GetBufferSize(), &il_3d),
            "CreateInputLayout failed");

        D3D11_BUFFER_DESC cbd{};
        cbd.ByteWidth = sizeof(TestSceneCB);
        cbd.Usage = D3D11_USAGE_DYNAMIC;
        cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        throw_if_failed(dev->CreateBuffer(&cbd, nullptr, &cbuffer), "CreateBuffer(TestSceneCB) failed");

        D3D11_RASTERIZER_DESC rd{};
        rd.FillMode = D3D11_FILL_SOLID;
        rd.CullMode = D3D11_CULL_NONE;
        rd.DepthClipEnable = TRUE;
        throw_if_failed(dev->CreateRasterizerState(&rd, &rs_solid), "CreateRasterizerState failed");

        D3D11_DEPTH_STENCIL_DESC dsd{};
        dsd.DepthEnable = TRUE;
        dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
        dsd.DepthFunc = D3D11_COMPARISON_LESS;
        throw_if_failed(dev->CreateDepthStencilState(&dsd, &ds_3d), "CreateDepthStencilState(3D) failed");

        dsd.DepthEnable = FALSE;
        dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
        throw_if_failed(dev->CreateDepthStencilState(&dsd, &ds_off), "CreateDepthStencilState(off) failed");

        D3D11_BLEND_DESC bd{};
        bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        throw_if_failed(dev->CreateBlendState(&bd, &bs_opaque), "CreateBlendState(opaque) failed");

        bd.RenderTarget[0].BlendEnable = TRUE;
        bd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
        bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        throw_if_failed(dev->CreateBlendState(&bd, &bs_alpha), "CreateBlendState(alpha) failed");

        torus_mesh.create(dev, build_torus_mesh(1.55f, 0.52f, 48, 24, 1.0f));
        pillar_mesh.create(dev, build_box_mesh(0.62f, 2.2f, 0.62f, 2.0f));
        floor_mesh.create(dev, build_plane_mesh(18.0f, 18.0f, -2.1f, 0.0f));
        corridor_mesh.create(dev, build_corridor_mesh(0.0f));
    }

    void update_cb(
        const Mat4& wvp, const Mat4& world,
        uint32_t w, uint32_t h,
        TestSceneKind scene, TestHudKind hud,
        float time_sec, float motion_phase,
        uint32_t frame_idx, uint32_t cut_flash) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(ctx->Map(cbuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return;
        auto* cb = static_cast<TestSceneCB*>(mapped.pData);
        cb->world_view_proj = wvp.transposed();
        cb->world_mat = world.transposed();
        cb->viewport_size[0] = w;
        cb->viewport_size[1] = h;
        cb->scene_mode = static_cast<uint32_t>(scene);
        cb->hud_mode = static_cast<uint32_t>(hud);
        cb->time_sec = time_sec;
        cb->motion_phase = motion_phase;
        cb->frame_index = frame_idx;
        cb->cut_flash = cut_flash;
        ctx->Unmap(cbuffer.Get(), 0);
    }

    void render(
        ID3D11RenderTargetView* rtv,
        ID3D11DepthStencilView* dsv,
        uint32_t w, uint32_t h,
        TestSceneKind scene, TestHudKind hud,
        float time_sec, float motion_phase,
        uint32_t frame_idx, bool cut_flash) {
        D3D11_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h), 0.0f, 1.0f};
        ctx->RSSetViewports(1, &vp);
        ctx->RSSetState(rs_solid.Get());
        ID3D11RenderTargetView* rtvs[] = {rtv};
        ID3D11Buffer* cbs[] = {cbuffer.Get()};
        const uint32_t flash_u = cut_flash ? 1u : 0u;

        if (scene == TestSceneKind::MotionGrid2D || scene == TestSceneKind::Parallax2D) {
            ctx->OMSetRenderTargets(1, rtvs, nullptr);
            ctx->OMSetDepthStencilState(ds_off.Get(), 0u);
            ctx->OMSetBlendState(bs_opaque.Get(), nullptr, 0xFFFFFFFFu);
            ctx->IASetInputLayout(nullptr);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            update_cb(Mat4::identity(), Mat4::identity(), w, h, scene, hud, time_sec, motion_phase, frame_idx, flash_u);
            ctx->VSSetShader(vs_quad.Get(), nullptr, 0);
            ctx->PSSetShader(ps_2d.Get(), nullptr, 0);
            ctx->PSSetConstantBuffers(0, 1, cbs);
            ctx->Draw(3, 0);
        } else {
            const float bg[4] = {cut_flash ? 0.09f : 0.06f, 0.09f, cut_flash ? 0.16f : 0.13f, 1.0f};
            ctx->ClearRenderTargetView(rtv, bg);
            if (dsv) {
                ctx->ClearDepthStencilView(dsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
            }
            ctx->OMSetRenderTargets(1, rtvs, dsv);
            ctx->OMSetDepthStencilState(ds_3d.Get(), 0u);
            ctx->OMSetBlendState(bs_opaque.Get(), nullptr, 0xFFFFFFFFu);
            ctx->IASetInputLayout(il_3d.Get());
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->VSSetShader(vs_3d.Get(), nullptr, 0);
            ctx->PSSetShader(ps_3d.Get(), nullptr, 0);
            ctx->VSSetConstantBuffers(0, 1, cbs);
            ctx->PSSetConstantBuffers(0, 1, cbs);

            const float aspect = static_cast<float>(w) / static_cast<float>(std::max(1u, h));
            const Mat4 proj = Mat4::perspective_lh(kPi / 3.0f, aspect, 0.1f, 60.0f);

            if (scene == TestSceneKind::Orbital3D) {
                const float cam_ang = time_sec * 0.28f;
                const Vec3 eye{std::sin(cam_ang) * 0.9f, 1.25f, -5.6f};
                const Mat4 view = Mat4::look_at_lh(eye, {0.0f, 0.1f, 0.0f}, {0.0f, 1.0f, 0.0f});
                const Mat4 vp_mat = view * proj;

                // Ground floor
                {
                    Mat4 world = Mat4::identity();
                    update_cb(world * vp_mat, world, w, h, scene, hud, time_sec, motion_phase, frame_idx, flash_u);
                    floor_mesh.draw(ctx);
                }
                // Center rotating torus
                {
                    Mat4 world = Mat4::rotation_x(time_sec * 1.15f) *
                                 Mat4::rotation_y(time_sec * 0.85f) *
                                 Mat4::translation(0.0f, 0.25f, 0.0f);
                    update_cb(world * vp_mat, world, w, h, scene, hud, time_sec, motion_phase, frame_idx, flash_u);
                    torus_mesh.draw(ctx);
                }
                // 6 orbiting 3D pillars creating foreground/background disocclusion
                for (int p = 0; p < 6; ++p) {
                    const float a = time_sec * 1.35f + static_cast<float>(p) * (2.0f * kPi / 6.0f);
                    const float rad = 3.1f;
                    const float py = 0.2f + 0.55f * std::sin(time_sec * 1.8f + static_cast<float>(p));
                    Mat4 world = Mat4::rotation_y(-a * 1.5f) *
                                 Mat4::translation(std::cos(a) * rad, py, std::sin(a) * rad);
                    update_cb(world * vp_mat, world, w, h, scene, hud, time_sec, motion_phase, frame_idx, flash_u);
                    pillar_mesh.draw(ctx);
                }
            } else {
                // Corridor3D: lateral camera pan + depth parallax columns
                const float pan_x = std::sin(time_sec * 1.35f) * 2.1f;
                const float pan_y = std::cos(time_sec * 0.85f) * 0.45f;
                const float look_x = std::sin(time_sec * 1.35f + 0.25f) * 1.1f;
                const Vec3 eye{pan_x, pan_y, -5.0f};
                const Vec3 at{look_x, 0.0f, 8.0f};
                const Mat4 view = Mat4::look_at_lh(eye, at, {0.0f, 1.0f, 0.0f});
                const Mat4 vp_mat = view * proj;

                {
                    Mat4 world = Mat4::identity();
                    update_cb(world * vp_mat, world, w, h, scene, hud, time_sec, motion_phase, frame_idx, flash_u);
                    corridor_mesh.draw(ctx);
                }
                for (int i = 0; i < 6; ++i) {
                    const float z = 1.0f + static_cast<float>(i) * 3.1f;
                    const float side = (i % 2 == 0) ? -1.8f : 1.8f;
                    const float bob = 0.7f * std::sin(time_sec * 1.6f + static_cast<float>(i) * 1.1f);
                    Mat4 world = Mat4::scale(0.9f, 2.3f, 0.9f) *
                                 Mat4::rotation_y(time_sec * 0.9f + static_cast<float>(i)) *
                                 Mat4::translation(side, bob, z);
                    update_cb(world * vp_mat, world, w, h, scene, hud, time_sec, motion_phase, frame_idx, flash_u);
                    pillar_mesh.draw(ctx);
                }
                // Center moving torus target down the corridor
                {
                    const float tx = std::cos(time_sec * 1.7f) * 1.3f;
                    Mat4 world = Mat4::scale(0.55f, 0.55f, 0.55f) *
                                 Mat4::rotation_x(time_sec * 1.4f) *
                                 Mat4::rotation_y(time_sec * 1.1f) *
                                 Mat4::translation(tx, 0.0f, 5.0f);
                    update_cb(world * vp_mat, world, w, h, scene, hud, time_sec, motion_phase, frame_idx, flash_u);
                    torus_mesh.draw(ctx);
                }
            }
        }

        // HUD Overlay Pass (drawn directly on top of scene)
        if (hud != TestHudKind::None) {
            ctx->OMSetRenderTargets(1, rtvs, nullptr);
            ctx->OMSetDepthStencilState(ds_off.Get(), 0u);
            ctx->OMSetBlendState(bs_alpha.Get(), nullptr, 0xFFFFFFFFu);
            ctx->IASetInputLayout(nullptr);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            update_cb(Mat4::identity(), Mat4::identity(), w, h, scene, hud, time_sec, motion_phase, frame_idx, flash_u);
            ctx->VSSetShader(vs_quad.Get(), nullptr, 0);
            ctx->PSSetShader(ps_hud.Get(), nullptr, 0);
            ctx->PSSetConstantBuffers(0, 1, cbs);
            ctx->Draw(3, 0);
        }

        ID3D11RenderTargetView* null_rtv[1] = {};
        ctx->OMSetRenderTargets(1, null_rtv, nullptr);
    }
};

struct ViewportWndState {
    uint32_t width = 960;
    uint32_t height = 600;
    bool resize_needed = false;
    bool close_requested = false;
    bool toggle_fullscreen = false;
    bool toggle_bypass = false;
    bool exit_fullscreen = false;
};

LRESULT CALLBACK viewport_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* vst = reinterpret_cast<ViewportWndState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
    case WM_CREATE: {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return 0;
    }
    case WM_SIZE:
        if (vst && wp != SIZE_MINIMIZED) {
            const UINT nw = LOWORD(lp);
            const UINT nh = HIWORD(lp);
            if (nw >= 64 && nh >= 64) {
                vst->width = nw;
                vst->height = nh;
                vst->resize_needed = true;
            }
        }
        return 0;
    case WM_KEYDOWN:
        if (vst) {
            if (wp == VK_ESCAPE) {
                vst->exit_fullscreen = true;
                return 0;
            }
            if (wp == VK_F9) {
                vst->toggle_bypass = true;
                return 0;
            }
            if (wp == VK_F11) {
                vst->toggle_fullscreen = true;
                return 0;
            }
        }
        break;
    case WM_CLOSE:
        if (vst) {
            vst->close_requested = true;
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

TestViewport::~TestViewport() {
    stop();
}

bool TestViewport::start(const TestViewportConfig& cfg) {
    stop();
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        cfg_ = cfg;
        cfg_dirty_.store(false);
    }
    stop_requested_.store(false);
    measured_fps_.store(0.0);
    active_target_fps_.store(cfg.source_fps);
    rendered_frames_.store(0);
    stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);

    auto ready_state = std::make_shared<ReadyState>();
    worker_ = std::thread(&TestViewport::thread_main, this, cfg, ready_state);
    bool init_ok = false;
    {
        std::unique_lock<std::mutex> lk(ready_state->mu);
        if (ready_state->cv.wait_for(lk, std::chrono::seconds(15), [&] { return ready_state->ready; })) {
            init_ok = ready_state->ok;
        }
    }
    if (!init_ok) {
        stop();
        return false;
    }
    return true;
}

void TestViewport::stop() {
    stop_requested_.store(true);
    if (stop_event_) {
        SetEvent(stop_event_);
    }
    HWND h = hwnd_.load();
    if (h && IsWindow(h)) {
        PostMessageW(h, WM_NULL, 0, 0);
    }
    if (worker_.joinable()) {
        worker_.join();
    }
    if (stop_event_) {
        CloseHandle(stop_event_);
        stop_event_ = nullptr;
    }
    hwnd_.store(nullptr);
    running_.store(false);
}

void TestViewport::update_config(const TestViewportConfig& cfg) {
    std::lock_guard<std::mutex> lk(cfg_mu_);
    cfg_ = cfg;
    cfg_dirty_.store(true);
}

TestViewportConfig TestViewport::config() const {
    std::lock_guard<std::mutex> lk(cfg_mu_);
    return cfg_;
}

void TestViewport::thread_main(TestViewportConfig cur_cfg, std::shared_ptr<ReadyState> ready_state) {
    ViewportWndState wstate{};
    HWND hwnd = nullptr;
    bool initialized = false;
    auto signal_ready = [&](bool ok) {
        if (!ready_state) return;
        std::lock_guard<std::mutex> lk(ready_state->mu);
        ready_state->ok = ok;
        ready_state->ready = true;
        ready_state->cv.notify_all();
    };

    try {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = viewport_wnd_proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"OpenFrameGenTestViewportClass";
        RegisterClassExW(&wc);

        const RECT wb = cur_cfg.windowed_bounds;
        int win_x = wb.left;
        int win_y = wb.top;
        int win_w = std::max<int>(320, wb.right - wb.left);
        int win_h = std::max<int>(240, wb.bottom - wb.top);
        DWORD style = WS_OVERLAPPEDWINDOW;
        if (cur_cfg.borderless_fullscreen) {
            HMONITOR mon = MonitorFromPoint(POINT{win_x + win_w / 2, win_y + win_h / 2}, MONITOR_DEFAULTTONEAREST);
            MONITORINFO mi{sizeof(mi)};
            if (GetMonitorInfoW(mon, &mi)) {
                win_x = mi.rcMonitor.left;
                win_y = mi.rcMonitor.top;
                win_w = mi.rcMonitor.right - mi.rcMonitor.left;
                win_h = mi.rcMonitor.bottom - mi.rcMonitor.top;
            }
            style = WS_POPUP;
        }

        hwnd = CreateWindowExW(
            0,
            wc.lpszClassName,
            L"OpenFrameGen \u2014 Test Viewport (F9 Bypass \u00B7 F11 Fullscreen)",
            style,
            win_x, win_y, win_w, win_h,
            nullptr, nullptr, wc.hInstance, &wstate);
        if (!hwnd) {
            throw std::runtime_error("CreateWindowExW failed for TestViewport");
        }

        RECT crc{};
        GetClientRect(hwnd, &crc);
        wstate.width = static_cast<uint32_t>(std::max<LONG>(64, crc.right - crc.left));
        wstate.height = static_cast<uint32_t>(std::max<LONG>(64, crc.bottom - crc.top));
        RECT saved_windowed_rect = wb;
        bool is_fullscreen = cur_cfg.borderless_fullscreen;

        D3D11Context d3d(cur_cfg.force_warp, cur_cfg.adapter_index, cur_cfg.adapter_filter);

        DXGI_SWAP_CHAIN_DESC1 sc_desc{};
        sc_desc.Width = wstate.width;
        sc_desc.Height = wstate.height;
        sc_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        sc_desc.SampleDesc.Count = 1;
        sc_desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sc_desc.BufferCount = 2;
        sc_desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;

        Microsoft::WRL::ComPtr<IDXGISwapChain1> sc;
        throw_if_failed(
            d3d.factory()->CreateSwapChainForHwnd(d3d.device(), hwnd, &sc_desc, nullptr, nullptr, &sc),
            "CreateSwapChainForHwnd(TestViewport) failed");
        d3d.factory()->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);

        Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> depth_tex;
        Microsoft::WRL::ComPtr<ID3D11DepthStencilView> dsv;

        auto recreate_targets = [&](uint32_t rw, uint32_t rh) {
            rtv.Reset();
            dsv.Reset();
            depth_tex.Reset();
            throw_if_failed(
                sc->ResizeBuffers(2, rw, rh, DXGI_FORMAT_B8G8R8A8_UNORM, 0),
                "ResizeBuffers(TestViewport) failed");
            Microsoft::WRL::ComPtr<ID3D11Texture2D> bb;
            throw_if_failed(sc->GetBuffer(0, IID_PPV_ARGS(&bb)), "GetBuffer failed");
            throw_if_failed(d3d.device()->CreateRenderTargetView(bb.Get(), nullptr, &rtv), "CreateRTV failed");

            D3D11_TEXTURE2D_DESC dd{};
            dd.Width = rw;
            dd.Height = rh;
            dd.MipLevels = 1;
            dd.ArraySize = 1;
            dd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
            dd.SampleDesc.Count = 1;
            dd.Usage = D3D11_USAGE_DEFAULT;
            dd.BindFlags = D3D11_BIND_DEPTH_STENCIL;
            throw_if_failed(d3d.device()->CreateTexture2D(&dd, nullptr, &depth_tex), "CreateTexture2D(depth) failed");
            throw_if_failed(d3d.device()->CreateDepthStencilView(depth_tex.Get(), nullptr, &dsv), "CreateDSV failed");
        };
        recreate_targets(wstate.width, wstate.height);

        TestRenderer renderer;
        renderer.init(d3d.device(), d3d.context());

        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        UpdateWindow(hwnd);
        hwnd_.store(hwnd);
        running_.store(true);
        initialized = true;
        signal_ready(true);

        auto apply_fullscreen = [&](bool want_fs) {
            if (want_fs == is_fullscreen) return;
            if (want_fs) {
                GetWindowRect(hwnd, &saved_windowed_rect);
                HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
                MONITORINFO mi{sizeof(mi)};
                GetMonitorInfoW(mon, &mi);
                SetWindowLongPtrW(hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
                SetWindowPos(
                    hwnd, HWND_TOP,
                    mi.rcMonitor.left, mi.rcMonitor.top,
                    mi.rcMonitor.right - mi.rcMonitor.left,
                    mi.rcMonitor.bottom - mi.rcMonitor.top,
                    SWP_FRAMECHANGED | SWP_NOACTIVATE);
            } else {
                SetWindowLongPtrW(hwnd, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
                SetWindowPos(
                    hwnd, HWND_TOP,
                    saved_windowed_rect.left, saved_windowed_rect.top,
                    std::max<int>(320, saved_windowed_rect.right - saved_windowed_rect.left),
                    std::max<int>(240, saved_windowed_rect.bottom - saved_windowed_rect.top),
                    SWP_FRAMECHANGED | SWP_NOACTIVATE);
            }
            is_fullscreen = want_fs;
            cur_cfg.borderless_fullscreen = want_fs;
            {
                std::lock_guard<std::mutex> lk(cfg_mu_);
                cfg_.borderless_fullscreen = want_fs;
            }
            if (cur_cfg.on_fullscreen_changed) {
                cur_cfg.on_fullscreen_changed(want_fs);
            }
        };

        QpcClock clock;
        const uint64_t t0_us = clock.now_us();
        uint64_t next_frame_us = t0_us;
        uint64_t fps_window_start_us = t0_us;
        uint64_t fps_window_frames = 0;
        uint64_t frame_idx = 0;
        uint64_t last_cut_bucket = 0;
        bool cut_flash = false;
        float cut_offset_sec = 0.0f;

        MSG msg{};
        while (!stop_requested_.load()) {
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) {
                    stop_requested_.store(true);
                    break;
                }
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            if (stop_requested_.load() || wstate.close_requested) {
                break;
            }

            if (wstate.exit_fullscreen && is_fullscreen) {
                wstate.exit_fullscreen = false;
                apply_fullscreen(false);
            } else {
                wstate.exit_fullscreen = false;
            }
            if (wstate.toggle_fullscreen) {
                wstate.toggle_fullscreen = false;
                apply_fullscreen(!is_fullscreen);
            }
            if (wstate.toggle_bypass) {
                wstate.toggle_bypass = false;
                if (cur_cfg.on_toggle_bypass) {
                    cur_cfg.on_toggle_bypass();
                }
            }

            if (cfg_dirty_.exchange(false)) {
                std::lock_guard<std::mutex> lk(cfg_mu_);
                const bool fs_changed = (cfg_.borderless_fullscreen != cur_cfg.borderless_fullscreen);
                cur_cfg = cfg_;
                if (fs_changed) {
                    apply_fullscreen(cur_cfg.borderless_fullscreen);
                }
            }

            if (wstate.resize_needed) {
                wstate.resize_needed = false;
                recreate_targets(wstate.width, wstate.height);
            }

            const uint64_t now_us = clock.now_us();
            const float elapsed_sec = static_cast<float>(now_us - t0_us) / 1000000.0f;

            double target_fps = std::clamp(cur_cfg.source_fps, 10.0, 240.0);
            if (cur_cfg.cycle_fps) {
                constexpr double kCycleRates[4] = {30.0, 45.0, 60.0, 45.0};
                const size_t bucket = static_cast<size_t>(elapsed_sec / 3.5f) % 4u;
                target_fps = kCycleRates[bucket];
            }
            active_target_fps_.store(target_fps);

            if (cur_cfg.simulate_cuts) {
                const uint64_t bucket = static_cast<uint64_t>(elapsed_sec / 2.5f);
                if (bucket != last_cut_bucket) {
                    last_cut_bucket = bucket;
                    cut_flash = !cut_flash;
                    cut_offset_sec += 2.7f;
                }
            } else {
                cut_flash = false;
                cut_offset_sec = 0.0f;
            }

            renderer.render(
                rtv.Get(), dsv.Get(),
                wstate.width, wstate.height,
                cur_cfg.scene, cur_cfg.hud,
                elapsed_sec + cut_offset_sec,
                elapsed_sec,
                static_cast<uint32_t>(frame_idx),
                cut_flash);

            const HRESULT phr = sc->Present(0, DXGI_PRESENT_DO_NOT_WAIT);
            if (phr == DXGI_ERROR_WAS_STILL_DRAWING) {
                Sleep(1);
                continue;
            }
            ++frame_idx;
            rendered_frames_.store(frame_idx);
            ++fps_window_frames;

            const uint64_t after_present_us = clock.now_us();
            if (after_present_us >= fps_window_start_us + 500000ULL) {
                const double dt_s = static_cast<double>(after_present_us - fps_window_start_us) / 1000000.0;
                if (dt_s > 0.0) {
                    measured_fps_.store(static_cast<double>(fps_window_frames) / dt_s);
                }
                fps_window_start_us = after_present_us;
                fps_window_frames = 0;
            }

            const uint64_t period_us = static_cast<uint64_t>(std::llround(1000000.0 / target_fps));
            next_frame_us += period_us;
            if (after_present_us > next_frame_us + period_us) {
                next_frame_us = after_present_us;
            }
            const void* waits[1] = {stop_event_};
            clock.sleep_until_us_interruptible(next_frame_us, waits, 1);
        }

        const bool closed_by_user = wstate.close_requested && !stop_requested_.load();
        rtv.Reset();
        dsv.Reset();
        depth_tex.Reset();
        sc.Reset();
        if (hwnd && IsWindow(hwnd)) {
            DestroyWindow(hwnd);
            hwnd = nullptr;
        }
        hwnd_.store(nullptr);
        running_.store(false);
        if (closed_by_user && cur_cfg.on_closed) {
            cur_cfg.on_closed();
        }
    } catch (...) {
        if (hwnd && IsWindow(hwnd)) {
            DestroyWindow(hwnd);
        }
        hwnd_.store(nullptr);
        running_.store(false);
        if (!initialized) {
            signal_ready(false);
        }
    }
}

std::vector<uint8_t> TestViewport::render_offscreen_frame_for_test(
    uint32_t width,
    uint32_t height,
    TestSceneKind scene,
    TestHudKind hud,
    float time_sec,
    bool force_warp) {
    D3D11Context d3d(force_warp);

    D3D11_TEXTURE2D_DESC td{};
    td.Width = width;
    td.Height = height;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> rt_tex;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
    throw_if_failed(d3d.device()->CreateTexture2D(&td, nullptr, &rt_tex), "CreateTexture2D(offscreen) failed");
    throw_if_failed(d3d.device()->CreateRenderTargetView(rt_tex.Get(), nullptr, &rtv), "CreateRTV(offscreen) failed");

    D3D11_TEXTURE2D_DESC dd = td;
    dd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    dd.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> ds_tex;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView> dsv;
    throw_if_failed(d3d.device()->CreateTexture2D(&dd, nullptr, &ds_tex), "CreateTexture2D(offscreen depth) failed");
    throw_if_failed(d3d.device()->CreateDepthStencilView(ds_tex.Get(), nullptr, &dsv), "CreateDSV(offscreen) failed");

    TestRenderer renderer;
    renderer.init(d3d.device(), d3d.context());
    renderer.render(rtv.Get(), dsv.Get(), width, height, scene, hud, time_sec, time_sec, 1u, false);

    D3D11_TEXTURE2D_DESC stg_desc = td;
    stg_desc.Usage = D3D11_USAGE_STAGING;
    stg_desc.BindFlags = 0;
    stg_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
    throw_if_failed(d3d.device()->CreateTexture2D(&stg_desc, nullptr, &staging), "CreateTexture2D(staging) failed");
    d3d.context()->CopyResource(staging.Get(), rt_tex.Get());

    D3D11_MAPPED_SUBRESOURCE mapped{};
    throw_if_failed(d3d.context()->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped), "Map(offscreen) failed");
    std::vector<uint8_t> out(static_cast<size_t>(width) * height * 4u);
    const auto* src = static_cast<const uint8_t*>(mapped.pData);
    for (uint32_t y = 0; y < height; ++y) {
        std::memcpy(out.data() + static_cast<size_t>(y) * width * 4u, src + static_cast<size_t>(y) * mapped.RowPitch, width * 4u);
    }
    d3d.context()->Unmap(staging.Get(), 0);
    return out;
}

} // namespace ofg
