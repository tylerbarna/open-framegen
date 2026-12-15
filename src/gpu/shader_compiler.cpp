#include "gpu/shader_compiler.h"

#include "core/hr_check.h"

#include <d3dcompiler.h>

#include <filesystem>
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
        "cs_5_0",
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

    Microsoft::WRL::ComPtr<ID3D11ComputeShader> shader;
    throw_if_failed(
        device->CreateComputeShader(bytecode->GetBufferPointer(), bytecode->GetBufferSize(), nullptr, &shader),
        "CreateComputeShader failed");
    return shader;
}

} // namespace ofg
