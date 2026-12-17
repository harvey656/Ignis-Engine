// dr_wav / dr_flac / dr_mp3 implementations, in a file of their own so build options can differ from the engine's code (see
// cmake/IgnisAudioDeps.cmake: sanitizer builds do not trap on these decoders' integer arithmetic, which wraps on corrupt input).
#define DR_WAV_IMPLEMENTATION
#define DR_WAV_NO_STDIO_WIDE
#include "dr_wav.h"
#define DR_FLAC_IMPLEMENTATION
#include "dr_flac.h"
#define DR_MP3_IMPLEMENTATION
#include "dr_mp3.h"
