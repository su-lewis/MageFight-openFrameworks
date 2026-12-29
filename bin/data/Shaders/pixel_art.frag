#version 150

in vec2 vTexCoord;
out vec4 fragColor;

uniform sampler2D tex0;
uniform int levels;
uniform int useDither;
uniform vec2 uResolution;   // Kept for compatibility (unused here)
uniform vec2 uLowRes;
uniform vec3 edgeColor;
uniform float edgeStrength;

// --- Easy tuning constants ---
const float SATURATION         = 1.15;
const float BRIGHTNESS         = 1.05;
const float DITHER_STRENGTH    = 0.75; // 0.0 = off, 1.0 = full step spread
const float HUE_SHIFT_STRENGTH = 0.25; // 0.0 = off; subtle cool shadows / warm highlights
const float EDGE_LOW           = 0.10;
const float EDGE_HIGH          = 0.24;
const float EDGE_MIX_SCALE     = 0.65;

const float BAYER4[16] = float[16](
     0.0,  8.0,  2.0, 10.0,
    12.0,  4.0, 14.0,  6.0,
     3.0, 11.0,  1.0,  9.0,
    15.0,  7.0, 13.0,  5.0
);

float bayer4(vec2 cell) {
    ivec2 c = ivec2(floor(cell)) & 3;
    return (BAYER4[c.x + c.y * 4] + 0.5) / 16.0;
}

float lum(vec3 c) {
    // Rec. 709 luminance weights
    return dot(c, vec3(0.2126, 0.7152, 0.0722));
}

vec3 sampleSafe(vec2 uv, vec2 uvMin, vec2 uvMax) {
    return texture(tex0, clamp(uv, uvMin, uvMax)).rgb;
}

void main() {
    vec2 lowRes    = max(uLowRes, vec2(1.0));
    vec2 texelLow  = 1.0 / lowRes;
    vec2 gridCell  = clamp(floor(vTexCoord * lowRes), vec2(0.0), lowRes - 1.0);
    vec2 lowCoord  = (gridCell + 0.5) * texelLow;

    // Prevent wrap-around artifacts at texture borders
    vec2 texelHigh = 1.0 / vec2(textureSize(tex0, 0));
    vec2 uvMin     = texelHigh * 0.5;
    vec2 uvMax     = 1.0 - uvMin;

    // 4-tap box filter within the low-res cell
    // (Preserves thin 1px/2px details and reduces dropout flicker in motion)
    vec2 off = texelLow * 0.25;
    vec3 base = (
        sampleSafe(lowCoord + vec2(-off.x, -off.y), uvMin, uvMax) +
        sampleSafe(lowCoord + vec2( off.x, -off.y), uvMin, uvMax) +
        sampleSafe(lowCoord + vec2(-off.x,  off.y), uvMin, uvMax) +
        sampleSafe(lowCoord + vec2( off.x,  off.y), uvMin, uvMax)
    ) * 0.25;

    // --- Color Adjustments ---
    float luma = lum(base);
    base = mix(vec3(luma), base, SATURATION);
    base *= BRIGHTNESS;

    // Subtle cool shadows / warm highlights
    vec3 shadowTint    = vec3(0.95, 0.97, 1.05);
    vec3 highlightTint = vec3(1.04, 1.02, 0.95);
    base *= mix(vec3(1.0), mix(shadowTint, highlightTint, smoothstep(0.15, 0.85, luma)), HUE_SHIFT_STRENGTH);
    base = clamp(base, 0.0, 1.0);

    // --- Ordered Dithering & Posterization ---
    vec3 q = base;
    if (levels > 1) {
        float stepMax = float(levels - 1);
        if (useDither == 1) {
            float d = (bayer4(gridCell) - 0.5) * DITHER_STRENGTH;
            q += d / stepMax;
        }
        q = floor(clamp(q, 0.0, 1.0) * stepMax + 0.5) / stepMax;
    }

    // --- Outline / Edge Preservation ---
    if (edgeStrength > 0.001) {
        vec3 cCol = sampleSafe(lowCoord, uvMin, uvMax);
        vec3 lCol = sampleSafe(lowCoord + vec2(-texelLow.x, 0.0), uvMin, uvMax);
        vec3 rCol = sampleSafe(lowCoord + vec2( texelLow.x, 0.0), uvMin, uvMax);
        vec3 uCol = sampleSafe(lowCoord + vec2(0.0, -texelLow.y), uvMin, uvMax);
        vec3 dCol = sampleSafe(lowCoord + vec2(0.0,  texelLow.y), uvMin, uvMax);

        float cL = lum(cCol);
        float lumaEdge = max(
            max(abs(cL - lum(lCol)), abs(cL - lum(rCol))),
            max(abs(cL - lum(uCol)), abs(cL - lum(dCol)))
        );

        // Normalized RGB distance catches equal-luminance hue boundaries
        float rgbEdge = max(
            max(length(cCol - lCol), length(cCol - rCol)),
            max(length(cCol - uCol), length(cCol - dCol))
        ) * 0.577;

        float edge = max(lumaEdge, rgbEdge * 0.65);
        float edgeFactor = smoothstep(EDGE_LOW, EDGE_HIGH, edge) * edgeStrength;

        // Smooth luminance mask avoids hard popping at dark/bright cutoffs
        float qLum = lum(q);
        float lumMask = smoothstep(0.06, 0.16, qLum) * (1.0 - smoothstep(0.78, 0.90, qLum));

        float mixAmt = clamp(edgeFactor * lumMask * EDGE_MIX_SCALE, 0.0, 1.0);
        q = mix(q, edgeColor, mixAmt);
    }

    fragColor = vec4(clamp(q, 0.0, 1.0), 1.0);
}