cbuffer FpsOverlayCB : register(b0)
{
    uint2 target_size;
    uint2 box_origin;
    uint2 box_size;
    uint  char_count;
    uint  scale;
    uint4 packed_chars[3]; // Up to 48 ASCII bytes (little-endian 4 bytes per uint)
};

RWTexture2D<unorm float4> OutTex : register(u0);

uint GlyphBits(uint ch)
{
    // Normalize lowercase letters except 'm' and 's' ("ms") to uppercase
    if (ch >= 97u && ch <= 122u && ch != 109u && ch != 115u && ch != 120u)
        ch -= 32u;

    switch (ch)
    {
    case 48u: return 0x699996u; // '0'
    case 49u: return 0x262227u; // '1'
    case 50u: return 0x69248Fu; // '2'
    case 51u: return 0xE1611Eu; // '3'
    case 52u: return 0x99F111u; // '4'
    case 53u: return 0xF8E11Eu; // '5'
    case 54u: return 0x78E996u; // '6'
    case 55u: return 0xF12444u; // '7'
    case 56u: return 0x696996u; // '8'
    case 57u: return 0x69711Eu; // '9'

    case 65u: return 0x699F99u; // 'A'
    case 66u: return 0xE9E99Eu; // 'B'
    case 67u: return 0x788887u; // 'C'
    case 68u: return 0xE9999Eu; // 'D'
    case 69u: return 0xF8E88Fu; // 'E'
    case 70u: return 0xF8E888u; // 'F'
    case 71u: return 0x78B997u; // 'G'
    case 72u: return 0x99F999u; // 'H'
    case 73u: return 0xE4444Eu; // 'I'
    case 74u: return 0x7222A4u; // 'J'
    case 75u: return 0x9ACAA9u; // 'K'
    case 76u: return 0x88888Fu; // 'L'
    case 77u: return 0x9FF999u; // 'M'
    case 78u: return 0x9DB999u; // 'N'
    case 79u: return 0x699996u; // 'O'
    case 80u: return 0xE99E88u; // 'P'
    case 81u: return 0x699B61u; // 'Q'
    case 82u: return 0xE99EA9u; // 'R'
    case 83u: return 0x78611Eu; // 'S'
    case 84u: return 0xF44444u; // 'T'
    case 85u: return 0x999996u; // 'U'
    case 86u: return 0x999966u; // 'V'
    case 87u: return 0x999FF9u; // 'W'
    case 88u: return 0x996699u; // 'X'
    case 89u: return 0x996222u; // 'Y'
    case 90u: return 0xF1248Fu; // 'Z'

    case 109u: return 0x00F999u; // 'm'
    case 115u: return 0x07861Eu; // 's'
    case 120u: return 0x009669u; // 'x'

    case 46u:  return 0x000004u; // '.'
    case 58u:  return 0x004040u; // ':'
    case 45u:  return 0x000E00u; // '-'
    case 62u:  return 0x084248u; // '>'
    case 47u:  return 0x112248u; // '/'
    case 124u: return 0x444444u; // '|'
    case 40u:  return 0x244442u; // '('
    case 41u:  return 0x422224u; // ')'
    case 43u:  return 0x04E400u; // '+'
    case 37u:  return 0x912489u; // '%'
    default:   return 0u;
    }
}

uint ReadChar(uint idx)
{
    uint vec_idx = idx >> 4u;
    uint word_idx = (idx >> 2u) & 3u;
    uint byte_idx = idx & 3u;
    uint4 v = packed_chars[vec_idx];
    uint word = (word_idx == 0u) ? v.x : ((word_idx == 1u) ? v.y : ((word_idx == 2u) ? v.z : v.w));
    return (word >> (byte_idx * 8u)) & 0xFFu;
}

[numthreads(16, 16, 1)]
void CSFpsOverlay(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= box_size.x || dtid.y >= box_size.y)
        return;

    uint2 px = box_origin + dtid.xy;
    if (px.x >= target_size.x || px.y >= target_size.y)
        return;

    float4 bg = OutTex[px];
    bool is_border = (dtid.x == 0u || dtid.y == 0u || dtid.x + 1u == box_size.x || dtid.y + 1u == box_size.y);

    float4 pill_color = is_border ? float4(0.24f, 0.56f, 0.85f, 1.0f) : float4(0.05f, 0.07f, 0.11f, 1.0f);
    float pill_alpha = is_border ? 0.85f : 0.78f;
    float3 out_rgb = lerp(bg.rgb, pill_color.rgb, pill_alpha);

    uint s = max(scale, 1u);
    uint pad_x = 5u * s;
    uint pad_y = 3u * s;
    if (dtid.x >= pad_x && dtid.y >= pad_y)
    {
        uint lx = (dtid.x - pad_x) / s;
        uint ly = (dtid.y - pad_y) / s;
        uint char_idx = lx / 5u;
        uint gx = lx % 5u;
        if (char_idx < char_count && gx < 4u && ly < 6u)
        {
            uint ch = ReadChar(char_idx);
            uint bits = GlyphBits(ch);
            uint bit_pos = (5u - ly) * 4u + (3u - gx);
            if (((bits >> bit_pos) & 1u) != 0u)
            {
                // Highlight "OFG" prefix in cyan, rest in crisp off-white
                float3 text_col = (char_idx < 3u) ? float3(0.45f, 0.85f, 1.0f) : float3(0.95f, 0.97f, 1.0f);
                out_rgb = text_col;
            }
        }
    }

    OutTex[px] = float4(out_rgb, 1.0f);
}
