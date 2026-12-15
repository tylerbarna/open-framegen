#include "gpu/shader_compiler.h"

#include "core/hr_check.h"

#include <d3dcompiler.h>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <vector>

namespace ofg {

namespace {

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    int needed = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

std::wstring exe_dir() {
    wchar_t buf[MAX_PATH]{};
    DWORD len = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (len == 0) return L".";
    std::filesystem::path p(std::wstring(buf, len));
    return p.parent_path().wstring();
}

bool try_read_binary(const std::filesystem::path& path, std::vector<uint8_t>& out_bytes) {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) return false;
    const auto sz = ifs.tellg();
    if (sz <= 0) return false;
    out_bytes.resize(static_cast<size_t>(sz));
    ifs.seekg(0, std::ios::beg);
    return static_cast<bool>(ifs.read(reinterpret_cast<char*>(out_bytes.data()), sz));
}

Microsoft::WRL::ComPtr<ID3DBlob> compile_hlsl_blob(
    const std::wstring& hlsl_path,
    const char* entry_point,
    const char* target) {
    UINT flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS;
#if defined(_DEBUG)
    flags |= D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#else
    flags |= D3DCOMPILE_OPTIMIZATION_LEVEL3;
#endif

    Microsoft::WRL::ComPtr<ID3DBlob> bytecode;
    Microsoft::WRL::ComPtr<ID3DBlob> errors;
    HRESULT hr = D3DCompileFromFile(
        hlsl_path.c_str(),
        nullptr,
        D3D_COMPILE_STANDARD_FILE_INCLUDE,
        entry_point,
        target,
        flags,
        0,
        &bytecode,
        &errors);

    if (FAILED(hr)) {
        std::string msg = "D3DCompileFromFile failed for ";
        msg += entry_point;
        if (errors && errors->GetBufferPointer()) {
            msg += ": ";
            msg.append(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize());
        }
        throw std::runtime_error(msg);
    }
    return bytecode;
}

Microsoft::WRL::ComPtr<ID3DBlob> load_or_compile_bytecode(
    const std::wstring& hlsl_path,
    const char* entry_point,
    const char* target) {
    std::filesystem::path hlsl(hlsl_path);
    std::filesystem::path cso_path = hlsl.parent_path() / (std::string(entry_point) + ".cso");

    std::vector<uint8_t> cso_bytes;
    if (try_read_binary(cso_path, cso_bytes)) {
        Microsoft::WRL::ComPtr<ID3DBlob> blob;
        if (SUCCEEDED(D3DCreateBlob(cso_bytes.size(), &blob)) && blob) {
            std::memcpy(blob->GetBufferPointer(), cso_bytes.data(), cso_bytes.size());
            return blob;
        }
    }
    return compile_hlsl_blob(hlsl_path, entry_point, target);
}

} // namespace

std::wstring default_shader_dir() {
    std::filesystem::path local = std::filesystem::path(exe_dir()) / L"shaders";
    if (std::filesystem::exists(local)) {
        return local.wstring();
    }
#ifdef OFG_SHADER_DIR_STR
    std::filesystem::path compiled = utf8_to_wide(OFG_SHADER_DIR_STR);
    if (std::filesystem::exists(compiled)) {
        return compiled.wstring();
    }
#endif
    return L"shaders";
}

Microsoft::WRL::ComPtr<ID3D11ComputeShader> compile_compute_shader(
    ID3D11Device* device,
    const std::wstring& hlsl_path,
    const char* entry_point) {
    auto blob = load_or_compile_bytecode(hlsl_path, entry_point, "cs_5_0");
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> shader;
    HRESULT hr = device->CreateComputeShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &shader);
    if (FAILED(hr)) {
        blob = compile_hlsl_blob(hlsl_path, entry_point, "cs_5_0");
        throw_if_failed(
            device->CreateComputeShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &shader),
            "CreateComputeShader failed");
    }
    return shader;
}

Microsoft::WRL::ComPtr<ID3D11VertexShader> compile_vertex_shader(
    ID3D11Device* device,
    const std::wstring& hlsl_path,
    const char* entry_point,
    Microsoft::WRL::ComPtr<ID3DBlob>* out_bytecode) {
    auto blob = load_or_compile_bytecode(hlsl_path, entry_point, "vs_5_0");
    Microsoft::WRL::ComPtr<ID3D11VertexShader> shader;
    HRESULT hr = device->CreateVertexShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &shader);
    if (FAILED(hr)) {
        blob = compile_hlsl_blob(hlsl_path, entry_point, "vs_5_0");
        throw_if_failed(
            device->CreateVertexShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &shader),
            "CreateVertexShader failed");
    }
    if (out_bytecode) {
        *out_bytecode = blob;
    }
    return shader;
}

Microsoft::WRL::ComPtr<ID3D11PixelShader> compile_pixel_shader(
    ID3D11Device* device,
    const std::wstring& hlsl_path,
    const char* entry_point) {
    auto blob = load_or_compile_bytecode(hlsl_path, entry_point, "ps_5_0");
    Microsoft::WRL::ComPtr<ID3D11PixelShader> shader;
    HRESULT hr = device->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &shader);
    if (FAILED(hr)) {
        blob = compile_hlsl_blob(hlsl_path, entry_point, "ps_5_0");
        throw_if_failed(
            device->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &shader),
            "CreatePixelShader failed");
    }
    return shader;
}

} // namespace ofg
