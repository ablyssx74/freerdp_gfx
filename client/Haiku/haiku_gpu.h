// The picture of the graphics pipeline decoded and drawn by the graphics card (NVIDIA), instead of by the processor.
//
// FreeRDP decodes the H.264 video of the graphics pipeline in software, turns it into RGB in software and the window draws it
// scaled. Here, when the machine has NVIDIA's video decoder (libnvcuvid, through ffmpeg's h264_cuvid) and an OpenGL view that
// runs on NVIDIA, the video is decoded by the card, and its colours and its scaling are done by a shader. Nothing else changes:
// every other kind of picture (and every machine without NVIDIA) goes the way it always went.

#ifndef FREERDP_CLIENT_HAIKU_GPU_H
#define FREERDP_CLIENT_HAIKU_GPU_H

#include <freerdp/client/rdpgfx.h>

class RDPView;

// Takes over the video commands of the graphics pipeline (called once its channel is connected and FreeRDP's own drawing
// has been set up on it). `view` is the window's picture view.
void haiku_gpu_attach(RdpgfxClientContext* gfx, RDPView* view);

// The connection is closing: the decoder goes (call before the window is closed).
void haiku_gpu_detach(void);

// true once the video is drawn by the card: the processor's copy of the picture (and the drawing of it) is not needed.
bool haiku_gpu_active(void);

#endif
