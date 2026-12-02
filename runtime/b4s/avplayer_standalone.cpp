// The renderer's MediaCodec AvPlayer for the fake-GPU binary (b4s_headless): the title screen's
// background is a movie, and without its frames the game never leaves the title. Standalone: a
// NID table (b4s_avplayer_resolve) instead of the renderer's symbol registry.
#define B4S_AVPLAYER_STANDALONE 1
#include "../gpu/compat/avplayer_android.cpp"
