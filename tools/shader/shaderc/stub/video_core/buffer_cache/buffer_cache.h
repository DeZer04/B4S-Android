// tools/shader/shaderc: shader_info_collection_pass.cpp includes the renderer's buffer cache but uses
// nothing from it; the real header pulls in Vulkan and the GPU memory tracker.
#pragma once
