// SPDX-License-Identifier: GPL-2.0-or-later
// B4S, 2026-12-06: the full-screen triangle for Snapdragon GSR 1's fragment shader (host_passes/gsr_pass.cpp),
// fs_tri.vert's with the texture coordinate as the vec4 GSR declares (in_TEXCOORD0: .xy over the viewport).

#version 450

layout(location = 0) out vec4 in_TEXCOORD0;

void main() {
    vec2 pos = vec2(
        float((gl_VertexIndex & 1u) << 2u),
        float((gl_VertexIndex & 2u) << 1u)
    );
    gl_Position = vec4(pos - vec2(1.0, 1.0), 0.0, 1.0);
    in_TEXCOORD0 = vec4(pos * 0.5, 0.0, 0.0);
}
