// The video of the graphics pipeline, decoded by NVIDIA's video decoder and drawn by a shader. See haiku_gpu.h.

#include "haiku_gpu.h"
#include "haiku_window.h"
#include "haiku_view.h"

#include <GLView.h>
#include <GL/gl.h>
#include <GL/glext.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libavutil/opt.h>
}

#undef DispatchMessage

static bool gDebug = false;
#define GPU_LOG(...) do { if (gDebug) { fprintf(stderr, "freerdp_gfx gpu: " __VA_ARGS__); fputc('\n', stderr); } } while (0)


// =========================================================================
// The decoder: ffmpeg's h264_cuvid, NVIDIA's video engine. One access unit in, one NV12 picture out.
// =========================================================================
class NvDecoder {
public:
	~NvDecoder()
	{
		av_frame_free(&fFrame);
		avcodec_free_context(&fContext);
	}

	bool Open()
	{
		const AVCodec* codec = avcodec_find_decoder_by_name("h264_cuvid");
		if (codec == NULL)
			return false;
		fContext = avcodec_alloc_context3(codec);
		if (fContext == NULL)
			return false;
		// a picture out for every one in, not after a few more
		fContext->flags |= AV_CODEC_FLAG_LOW_DELAY;
		fContext->thread_count = 1;
		if (avcodec_open2(fContext, codec, NULL) < 0) {
			avcodec_free_context(&fContext);
			return false;
		}
		fFrame = av_frame_alloc();
		return fFrame != NULL;
	}

	// The newest picture the data gives (NV12, in memory), or NULL.
	const AVFrame* Decode(const uint8* data, uint32 length)
	{
		// The decoder takes a picture for finished only when it sees the next one begin, which on a screen where nothing
		// else moves is the next key pressed: the picture is followed by the start of one (a delimiter, and a start code).
		static const uint8 kEndOfPicture[] = {0, 0, 0, 1, 0x09, 0x10, 0, 0, 0, 1};
		fBuffer.assign(data, data + length);
		fBuffer.insert(fBuffer.end(), kEndOfPicture, kEndOfPicture + sizeof(kEndOfPicture));
		length += sizeof(kEndOfPicture);
		fBuffer.resize(length + AV_INPUT_BUFFER_PADDING_SIZE, 0);

		AVPacket* packet = av_packet_alloc();
		if (packet == NULL)
			return NULL;
		packet->data = fBuffer.data();
		packet->size = (int)length;
		int status = avcodec_send_packet(fContext, packet);
		av_packet_free(&packet);
		if (status < 0) {
			GPU_LOG("send_packet failed %d", status);
			return NULL;
		}
		const AVFrame* newest = NULL;
		while (true) {
			av_frame_unref(fFrame);
			status = avcodec_receive_frame(fContext, fFrame);
			if (status < 0)
				break;
			newest = fFrame;
			break;	// (one picture per access unit: the frame stays valid until the next call)
		}
		if (newest != NULL && newest->format != AV_PIX_FMT_NV12) {
			GPU_LOG("picture is format %d, not NV12", newest->format);
			return NULL;
		}
		return newest;
	}

private:
	AVCodecContext* fContext = NULL;
	AVFrame* fFrame = NULL;
	std::vector<uint8> fBuffer;
};


// =========================================================================
// The view: the video in two textures (luma, and the colour pairs), turned into RGB and scaled by a shader.
// =========================================================================
class RDPGlView : public BGLView {
public:
	RDPGlView(BRect frame, RDPView* owner, bool scaled)
		:
		BGLView(frame, "video", B_FOLLOW_ALL, B_WILL_DRAW | B_FRAME_EVENTS, BGL_RGB | BGL_DOUBLE),
		fOwner(owner),
		fScaled(scaled),
		fViewWidth((int)frame.Width() + 1),
		fViewHeight((int)frame.Height() + 1)
	{
	}

	virtual void FrameResized(float width, float height)
	{
		BGLView::FrameResized(width, height);
		// (the size is kept here: a view can only be asked for it with its window locked, and the video comes from another thread)
		fViewWidth = (int)width + 1;
		fViewHeight = (int)height + 1;
		Redraw();
	}

	virtual void MouseDown(BPoint where) { fOwner->MouseDown(where); }
	virtual void MouseUp(BPoint where) { fOwner->MouseUp(where); }
	virtual void MouseMoved(BPoint where, uint32 transit, const BMessage* message)
	{
		fOwner->MouseMoved(where, transit, message);
	}

	// Sets up the shader and the textures; false if this is not NVIDIA's OpenGL (nothing is changed then).
	bool Prepare()
	{
		LockGL();
		bool ok = _Setup();
		UnlockGL();
		return ok;
	}

	// Puts a decoded picture (or the changed rectangles of it) into the textures.
	void Upload(const AVFrame* frame, const RECTANGLE_16* rects, uint32 count)
	{
		LockGL();
		_Upload(frame, rects, count);
		UnlockGL();
	}

	// Shows what the textures hold.
	void Present()
	{
		LockGL();
		_Draw();
		SwapBuffers();
		UnlockGL();
		fDirty = false;
	}

	void Redraw()
	{
		if (fWidth <= 0)
			return;
		Present();
	}

	void MarkDirty() { fDirty = true; }
	bool Dirty() const { return fDirty; }

private:
	typedef GLuint (*CreateShader)(GLenum);
	typedef void (*ShaderSource)(GLuint, GLsizei, const char* const*, const GLint*);
	typedef void (*CompileShader)(GLuint);
	typedef void (*GetShaderiv)(GLuint, GLenum, GLint*);
	typedef GLuint (*CreateProgram)(void);
	typedef void (*AttachShader)(GLuint, GLuint);
	typedef void (*LinkProgram)(GLuint);
	typedef void (*UseProgram)(GLuint);
	typedef GLint (*GetUniformLocation)(GLuint, const char*);
	typedef void (*Uniform1i)(GLint, GLint);
	typedef void (*ActiveTexture)(GLenum);
	typedef void (*GetShaderInfoLog)(GLuint, GLsizei, GLsizei*, char*);

	bool _Setup()
	{
		if (fReady)
			return true;
		const char* vendor = (const char*)glGetString(GL_VENDOR);
		const char* renderer = (const char*)glGetString(GL_RENDERER);
		GPU_LOG("GL vendor '%s', renderer '%s'", vendor != NULL ? vendor : "?", renderer != NULL ? renderer : "?");
		if (vendor == NULL || strstr(vendor, "NVIDIA") == NULL)
			return false;

		fCreateShader = (CreateShader)GetGLProcAddress("glCreateShader");
		fShaderSource = (ShaderSource)GetGLProcAddress("glShaderSource");
		fCompileShader = (CompileShader)GetGLProcAddress("glCompileShader");
		fGetShaderiv = (GetShaderiv)GetGLProcAddress("glGetShaderiv");
		fCreateProgram = (CreateProgram)GetGLProcAddress("glCreateProgram");
		fAttachShader = (AttachShader)GetGLProcAddress("glAttachShader");
		fLinkProgram = (LinkProgram)GetGLProcAddress("glLinkProgram");
		fUseProgram = (UseProgram)GetGLProcAddress("glUseProgram");
		fGetUniformLocation = (GetUniformLocation)GetGLProcAddress("glGetUniformLocation");
		fUniform1i = (Uniform1i)GetGLProcAddress("glUniform1i");
		fActiveTexture = (ActiveTexture)GetGLProcAddress("glActiveTexture");
		fGetShaderInfoLog = (GetShaderInfoLog)GetGLProcAddress("glGetShaderInfoLog");
		if (!fCreateShader || !fShaderSource || !fCompileShader || !fGetShaderiv || !fCreateProgram || !fAttachShader
			|| !fLinkProgram || !fUseProgram || !fGetUniformLocation || !fUniform1i || !fActiveTexture)
			return false;

		// BT.709 over the full range, as FreeRDP's own conversion of the same video does
		static const char* const vertexSource =
			"#version 120\n"
			"void main() { gl_Position = gl_Vertex; gl_TexCoord[0] = gl_MultiTexCoord0; }\n";
		static const char* const fragmentSource =
			"#version 120\n"
			"uniform sampler2D luma;\n"
			"uniform sampler2D chroma;\n"
			"void main() {\n"
			"  float y = texture2D(luma, gl_TexCoord[0].xy).r;\n"
			"  vec2 c = texture2D(chroma, gl_TexCoord[0].xy).rg - vec2(0.5, 0.5);\n"
			"  gl_FragColor = vec4(y + 1.5748 * c.y, y - 0.1873 * c.x - 0.4681 * c.y, y + 1.8556 * c.x, 1.0);\n"
			"}\n";

		GLuint vertex = fCreateShader(GL_VERTEX_SHADER);
		fShaderSource(vertex, 1, &vertexSource, NULL);
		fCompileShader(vertex);
		GLuint fragment = fCreateShader(GL_FRAGMENT_SHADER);
		fShaderSource(fragment, 1, &fragmentSource, NULL);
		fCompileShader(fragment);
		GLint compiled = 0;
		fGetShaderiv(fragment, GL_COMPILE_STATUS, &compiled);
		if (!compiled) {
			char log[512] = "";
			if (fGetShaderInfoLog != NULL)
				fGetShaderInfoLog(fragment, sizeof(log), NULL, log);
			GPU_LOG("shader did not compile: %s", log);
			return false;
		}
		fProgram = fCreateProgram();
		fAttachShader(fProgram, vertex);
		fAttachShader(fProgram, fragment);
		fLinkProgram(fProgram);

		glGenTextures(2, fTextures);
		for (int i = 0; i < 2; i++) {
			glBindTexture(GL_TEXTURE_2D, fTextures[i]);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		}
		fReady = true;
		return true;
	}

	void _Upload(const AVFrame* frame, const RECTANGLE_16* rects, uint32 count)
	{
		const int width = frame->width, height = frame->height;
		glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
		if (width != fWidth || height != fHeight) {
			fWidth = width;
			fHeight = height;
			glBindTexture(GL_TEXTURE_2D, fTextures[0]);
			glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, width, height, 0, GL_RED, GL_UNSIGNED_BYTE, NULL);
			glBindTexture(GL_TEXTURE_2D, fTextures[1]);
			glTexImage2D(GL_TEXTURE_2D, 0, GL_RG8, width / 2, height / 2, 0, GL_RG, GL_UNSIGNED_BYTE, NULL);
			count = 0;	// the whole picture
		}

		RECTANGLE_16 whole = {0, 0, (UINT16)width, (UINT16)height};
		if (count == 0) {
			rects = &whole;
			count = 1;
		}
		for (uint32 i = 0; i < count; i++) {
			// whole pairs of pixels (the colour is one for four)
			int left = rects[i].left & ~1, top = rects[i].top & ~1;
			int right = (rects[i].right + 1) & ~1, bottom = (rects[i].bottom + 1) & ~1;
			if (right > width) right = width;
			if (bottom > height) bottom = height;
			if (right <= left || bottom <= top)
				continue;
			glPixelStorei(GL_UNPACK_ROW_LENGTH, frame->linesize[0]);
			glBindTexture(GL_TEXTURE_2D, fTextures[0]);
			glTexSubImage2D(GL_TEXTURE_2D, 0, left, top, right - left, bottom - top, GL_RED, GL_UNSIGNED_BYTE,
				frame->data[0] + top * frame->linesize[0] + left);
			glPixelStorei(GL_UNPACK_ROW_LENGTH, frame->linesize[1] / 2);
			glBindTexture(GL_TEXTURE_2D, fTextures[1]);
			glTexSubImage2D(GL_TEXTURE_2D, 0, left / 2, top / 2, (right - left) / 2, (bottom - top) / 2, GL_RG,
				GL_UNSIGNED_BYTE, frame->data[1] + (top / 2) * frame->linesize[1] + left);
		}
		glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
		fDirty = true;
	}

	void _Draw()
	{
		if (!fReady || fWidth <= 0)
			return;
		const int viewWidth = fViewWidth, viewHeight = fViewHeight;
		glViewport(0, 0, viewWidth, viewHeight);
		glClearColor(0, 0, 0, 1);
		glClear(GL_COLOR_BUFFER_BIT);

		// where the picture goes: all of the view, or as large as fits with its shape kept
		int left = 0, top = 0, width = fWidth, height = fHeight;
		if (fScaled) {
			float scale = fminf((float)viewWidth / fWidth, (float)viewHeight / fHeight);
			width = (int)floorf(fWidth * scale);
			height = (int)floorf(fHeight * scale);
			left = (viewWidth - width) / 2;
			top = (viewHeight - height) / 2;
		}
		glViewport(left, viewHeight - top - height, width, height);

		fUseProgram(fProgram);
		fActiveTexture(GL_TEXTURE0);
		glBindTexture(GL_TEXTURE_2D, fTextures[0]);
		fUniform1i(fGetUniformLocation(fProgram, "luma"), 0);
		fActiveTexture(GL_TEXTURE1);
		glBindTexture(GL_TEXTURE_2D, fTextures[1]);
		fUniform1i(fGetUniformLocation(fProgram, "chroma"), 1);
		fActiveTexture(GL_TEXTURE0);
		glDisable(GL_DEPTH_TEST);
		glDisable(GL_BLEND);
		glBegin(GL_QUADS);
		glTexCoord2f(0, 0); glVertex2f(-1, 1);
		glTexCoord2f(1, 0); glVertex2f(1, 1);
		glTexCoord2f(1, 1); glVertex2f(1, -1);
		glTexCoord2f(0, 1); glVertex2f(-1, -1);
		glEnd();
		fUseProgram(0);
	}

	RDPView* fOwner;
	bool fScaled;
	volatile int fViewWidth, fViewHeight;
	bool fReady = false;
	volatile bool fDirty = false;
	int fWidth = 0, fHeight = 0;
	GLuint fTextures[2] = {0, 0};
	GLuint fProgram = 0;
	CreateShader fCreateShader = NULL;
	ShaderSource fShaderSource = NULL;
	CompileShader fCompileShader = NULL;
	GetShaderiv fGetShaderiv = NULL;
	CreateProgram fCreateProgram = NULL;
	AttachShader fAttachShader = NULL;
	LinkProgram fLinkProgram = NULL;
	UseProgram fUseProgram = NULL;
	GetUniformLocation fGetUniformLocation = NULL;
	Uniform1i fUniform1i = NULL;
	ActiveTexture fActiveTexture = NULL;
	GetShaderInfoLog fGetShaderInfoLog = NULL;
};


// =========================================================================
// The hooks on the graphics pipeline
// =========================================================================
enum GpuMode { kUndecided, kGpu, kOff };

static struct {
	GpuMode mode = kUndecided;
	RdpgfxClientContext* gfx = NULL;
	RDPView* view = NULL;
	RDPGlView* glView = NULL;
	NvDecoder* decoder = NULL;
	pcRdpgfxSurfaceCommand surfaceCommand = NULL;
	pcRdpgfxEndFrame endFrame = NULL;
	bool loggedOther = false;
	uint32 failures = 0;
} gGpu;

bool
haiku_gpu_active(void)
{
	return gGpu.mode == kGpu;
}

// The first video command decides: the card's decoder and an OpenGL view on it, or the way it always was.
static void
gpu_decide(void)
{
	gGpu.mode = kOff;
	if (getenv("HAIKU_GFX_NO_GPU") != NULL)
		return;
	RDPView* view = gGpu.view;
	if (view == NULL || view->Window() == NULL)
		return;

	NvDecoder* decoder = new NvDecoder();
	if (!decoder->Open()) {
		GPU_LOG("no h264_cuvid decoder");
		delete decoder;
		return;
	}

	bool ok = false;
	BWindow* window = view->Window();
	if (window->Lock()) {
		BRect frame = view->Bounds();
		RDPGlView* glView = new RDPGlView(frame, view, view->Scaled());
		view->AddChild(glView);
		window->Unlock();
		if (glView->Prepare()) {
			gGpu.glView = glView;
			ok = true;
		} else if (window->Lock()) {
			glView->RemoveSelf();
			delete glView;
			window->Unlock();
		}
	}
	if (!ok) {
		delete decoder;
		return;
	}
	gGpu.decoder = decoder;
	gGpu.mode = kGpu;
	fprintf(stderr, "freerdp_gfx: the video is decoded and drawn by the graphics card\n");
}

static UINT
gpu_surface_command(RdpgfxClientContext* context, const RDPGFX_SURFACE_COMMAND* cmd)
{
	if (cmd->codecId == RDPGFX_CODECID_AVC420 && gGpu.mode == kUndecided)
		gpu_decide();

	if (gGpu.mode != kGpu)
		return gGpu.surfaceCommand(context, cmd);

	if (cmd->codecId != RDPGFX_CODECID_AVC420) {
		// (not met with the servers tried: the card's picture would have to be mixed with this)
		if (!gGpu.loggedOther) {
			gGpu.loggedOther = true;
			fprintf(stderr, "freerdp_gfx: a picture of codec 0x%x is drawn by the processor; it will not show\n",
				(unsigned)cmd->codecId);
		}
		return gGpu.surfaceCommand(context, cmd);
	}

	// FreeRDP has read the head of the stream (the changed rectangles) into `extra`; if not, it is read here
	const uint8* data = cmd->data;
	uint32 length = cmd->length;
	std::vector<RECTANGLE_16> rects;
	const RDPGFX_AVC420_BITMAP_STREAM* stream = (const RDPGFX_AVC420_BITMAP_STREAM*)cmd->extra;
	if (stream != NULL && stream->data != NULL && stream->length > 0) {
		data = stream->data;
		length = stream->length;
		for (UINT32 i = 0; i < stream->meta.numRegionRects; i++)
			rects.push_back(stream->meta.regionRects[i]);
	} else if (data != NULL && length >= 4) {
		uint32 count = data[0] | (data[1] << 8) | (data[2] << 16) | ((uint32)data[3] << 24);
		uint32 head = 4 + count * 8 + count * 2;
		if (count > 0 && count < 1024 && head < length) {
			for (uint32 i = 0; i < count; i++) {
				const uint8* r = data + 4 + i * 8;
				RECTANGLE_16 rect = {(UINT16)(r[0] | (r[1] << 8)), (UINT16)(r[2] | (r[3] << 8)),
					(UINT16)(r[4] | (r[5] << 8)), (UINT16)(r[6] | (r[7] << 8))};
				rects.push_back(rect);
			}
			data += head;
			length -= head;
		}
	}
	if (data == NULL || length == 0)
		return CHANNEL_RC_OK;

	const AVFrame* frame = gGpu.decoder->Decode(data, length);
	if (frame == NULL) {
		if ((++gGpu.failures % 60) == 1)
			GPU_LOG("no picture from the decoder (%u times)", gGpu.failures);
		return CHANNEL_RC_OK;
	}
	// the picture covers the surface from its corner; the rectangles are in the surface's own pixels
	gGpu.glView->Upload(frame, rects.empty() ? NULL : rects.data(), (uint32)rects.size());
	return CHANNEL_RC_OK;
}

static UINT
gpu_end_frame(RdpgfxClientContext* context, const RDPGFX_END_FRAME_PDU* endFrame)
{
	if (gGpu.mode == kGpu && gGpu.glView != NULL && gGpu.glView->Dirty())
		gGpu.glView->Present();
	return gGpu.endFrame != NULL ? gGpu.endFrame(context, endFrame) : CHANNEL_RC_OK;
}

void
haiku_gpu_attach(RdpgfxClientContext* gfx, RDPView* view)
{
	gDebug = getenv("HAIKU_GFX_GPU_DEBUG") != NULL;
	gGpu.gfx = gfx;
	gGpu.view = view;
	gGpu.mode = kUndecided;
	gGpu.surfaceCommand = gfx->SurfaceCommand;
	gGpu.endFrame = gfx->EndFrame;
	gfx->SurfaceCommand = gpu_surface_command;
	gfx->EndFrame = gpu_end_frame;
}

void
haiku_gpu_detach(void)
{
	if (gGpu.gfx != NULL) {
		gGpu.gfx->SurfaceCommand = gGpu.surfaceCommand;
		gGpu.gfx->EndFrame = gGpu.endFrame;
	}
	gGpu.mode = kOff;
	gGpu.glView = NULL;
	delete gGpu.decoder;
	gGpu.decoder = NULL;
	gGpu.gfx = NULL;
	gGpu.view = NULL;
}
