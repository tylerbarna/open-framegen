#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>
#include <vector>

namespace ofg {

// A small network that corrects the motion between two frames for one moment in between (see tools/neural).
// describe() runs once per real frame, estimate() once per generated frame.
class NeuralFlow {
public:
    void initialize(ID3D11Device* device, ID3D11DeviceContext* context, uint32_t width, uint32_t height, const std::wstring& shader_dir);

    // The newest frame becomes "after", the last one "before".
    void describe(ID3D11ShaderResourceView* frame);

    // motion: the app's motion before -> after at 1/4 size, in pixels of the full frame.
    // Returns a 1/4-size texture array. Slice 0: where to look in the frame before (xy) and after (zw), in 1/4-size
    // pixels. Slice 1, x: the mix; Sigmoid(x + log((1 - phase) / phase)) is the share of the frame before.
    ID3D11ShaderResourceView* estimate(ID3D11ShaderResourceView* motion, float phase);

private:
    static constexpr int kLevels = 4;  // 1/8, 1/16, 1/32, 1/64

    struct Array {
        Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
        Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> uav;
    };
    using Shader = Microsoft::WRL::ComPtr<ID3D11ComputeShader>;

    void load_shaders(const std::wstring& shader_dir);
    Array create_array(uint32_t w, uint32_t h, uint32_t channels) const;
    void bind_level(int level, float phase);
    void run(ID3D11ComputeShader* cs, const std::vector<ID3D11ShaderResourceView*>& inputs, const Array& out, int level,
             ID3D11UnorderedAccessView* second = nullptr);

    ID3D11Device* device_ = nullptr;
    ID3D11DeviceContext* context_ = nullptr;
    uint32_t w_[kLevels]{}, h_[kLevels]{};
    uint32_t fine_w_ = 0, fine_h_ = 0;

    Microsoft::WRL::ComPtr<ID3D11Buffer> params_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> linear_clamp_;
    Shader pack_;
    std::vector<std::vector<Shader>> describe_passes_;  // per level: first pass, then its blocks
    std::vector<std::vector<Shader>> look_passes_;      // per level: first pass, then its blocks
    Shader move_passes_[kLevels];

    Array packed_;
    Array features_[2][kLevels];  // before, after
    Array scratch_[kLevels];      // describe
    Array state_[2][kLevels];     // estimate: the blocks go back and forth between the two
    int state_at_[kLevels]{};
    Array peaks_[kLevels];        // where the search found the best match
    Array moves_[kLevels];        // result per level; the finest is at 1/4 size
};

} // namespace ofg
