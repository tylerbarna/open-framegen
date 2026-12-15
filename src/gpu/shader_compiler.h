#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <string>

namespace ofg {

std::wstring default_shader_dir();

Microsoft::WRL::ComPtr<ID3D11ComputeShader> compile_compute_shader(
    ID3D11Device* device,
    const std::wstring& hlsl_path,
    const char* entry_point);

Microsoft::WRL::ComPtr<ID3D11VertexShader> compile_vertex_shader(
    ID3D11Device* device,
    const std::wstring& hlsl_path,
    const char* entry_point,
    Microsoft::WRL::ComPtr<ID3DBlob>* out_bytecode = nullptr);

Microsoft::WRL::ComPtr<ID3D11PixelShader> compile_pixel_shader(
    ID3D11Device* device,
    const std::wstring& hlsl_path,
    const char* entry_point);

} // namespace ofg
