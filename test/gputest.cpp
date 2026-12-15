// Feeds an H.264 file, as the commands of the graphics pipeline, to the card's path and reports what it costs.
//   gputest file.h264 [seconds] [fps]      (the file: one access unit starts at each NAL of type 9, "aud=1")
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <sys/resource.h>
#include <vector>
#include <Application.h>
#include <Window.h>
#include <Screen.h>
#include <Bitmap.h>
#include <BitmapStream.h>
#include <File.h>
#include <TranslatorRoster.h>
#include "haiku_gpu.h"
#include "haiku_view.h"
#undef DispatchMessage

static double now() { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static double cpu() { struct rusage r; getrusage(RUSAGE_SELF, &r); return r.ru_utime.tv_sec + r.ru_utime.tv_usec / 1e6 + r.ru_stime.tv_sec + r.ru_stime.tv_usec / 1e6; }

static std::vector<std::vector<uint8_t>> split(const std::vector<uint8_t>& all)
{
	std::vector<size_t> starts;
	for (size_t i = 0; i + 4 < all.size(); i++) {
		if (all[i] == 0 && all[i + 1] == 0 && all[i + 2] == 1 && (all[i + 3] & 0x1f) == 9)
			starts.push_back(i > 0 && all[i - 1] == 0 ? i - 1 : i);
	}
	std::vector<std::vector<uint8_t>> units;
	for (size_t k = 0; k < starts.size(); k++) {
		size_t end = k + 1 < starts.size() ? starts[k + 1] : all.size();
		units.emplace_back(all.begin() + starts[k], all.begin() + end);
	}
	return units;
}

struct Args { std::vector<std::vector<uint8_t>>* units; double seconds; double fps; RdpgfxClientContext* gfx; int width, height; };

static UINT origSurface(RdpgfxClientContext*, const RDPGFX_SURFACE_COMMAND*) { fprintf(stderr, "ORIGINAL (CPU) PATH TAKEN\n"); return 0; }
static UINT origEnd(RdpgfxClientContext*, const RDPGFX_END_FRAME_PDU*) { return 0; }

static int32 feeder(void* p)
{
	Args* a = (Args*)p;
	sleep(2);
	double t0 = now(), c0 = cpu();
	size_t n = 0;
	bool shot = false;
	while (now() - t0 < a->seconds) {
		if (!shot && now() - t0 > 3.0 && getenv("GPUTEST_SHOT") != NULL) {
			shot = true;
			BScreen screen(B_MAIN_SCREEN_ID);
			BRect area(2000, 100, 2000 + 959, 100 + 539);
			BBitmap* bm = NULL;
			if (screen.GetBitmap(&bm, false, &area) == B_OK && bm) {
				BBitmapStream stream(bm);
				BFile file(getenv("GPUTEST_SHOT"), B_CREATE_FILE | B_WRITE_ONLY | B_ERASE_FILE);
				BTranslatorRoster::Default()->Translate(&stream, NULL, NULL, &file, B_PNG_FORMAT);
				BBitmap* back = NULL; stream.DetachBitmap(&back); delete back;
				fprintf(stderr, "shot saved\n");
			}
		}
		const std::vector<uint8_t>& unit = (*a->units)[n % a->units->size()];
		// stream = metablock (1 rectangle: the whole picture, quant 0) + the access unit
		std::vector<uint8_t> data;
		uint32_t count = 1;
		for (int i = 0; i < 4; i++) data.push_back((count >> (8 * i)) & 0xff);
		uint16_t rect[4] = {0, 0, (uint16_t)a->width, (uint16_t)a->height};
		for (int i = 0; i < 4; i++) { data.push_back(rect[i] & 0xff); data.push_back(rect[i] >> 8); }
		data.push_back(0); data.push_back(0);
		data.insert(data.end(), unit.begin(), unit.end());
		RDPGFX_SURFACE_COMMAND cmd; memset(&cmd, 0, sizeof(cmd));
		cmd.codecId = RDPGFX_CODECID_AVC420; cmd.right = a->width; cmd.bottom = a->height;
		cmd.data = data.data(); cmd.length = (UINT32)data.size();
		a->gfx->SurfaceCommand(a->gfx, &cmd);
		RDPGFX_END_FRAME_PDU end; end.frameId = (UINT32)n;
		a->gfx->EndFrame(a->gfx, &end);
		n++;
		double due = t0 + n / a->fps;
		double wait = due - now();
		if (wait > 0) usleep((useconds_t)(wait * 1e6));
	}
	double el = now() - t0;
	printf("%zu frames in %.1f s = %.1f fps; this program's cpu %.2f s = %.0f%% of a core; active: %d\n", n, el, n / el, cpu() - c0, (cpu() - c0) / el * 100, (int)haiku_gpu_active());
	fflush(stdout);
	haiku_gpu_detach();
	be_app->PostMessage(B_QUIT_REQUESTED);
	return 0;
}

int main(int argc, char** argv)
{
	FILE* f = fopen(argv[1], "rb");
	std::vector<uint8_t> all; uint8_t buf[65536]; size_t r;
	while ((r = fread(buf, 1, sizeof(buf), f)) > 0) all.insert(all.end(), buf, buf + r);
	fclose(f);
	auto units = split(all);
	printf("%zu access units\n", units.size()); fflush(stdout);
	BApplication app("application/x-vnd.port-gputest");
	int W = 1920, H = 1080;
	BWindow* w = new BWindow(BRect(2000, 100, 2000 + 959, 100 + 539), "gpu test", B_TITLED_WINDOW, 0);
	RDPView* view = new RDPView(w->Bounds(), W, H);
	w->AddChild(view);
	w->Show();
	static RdpgfxClientContext gfx; memset(&gfx, 0, sizeof(gfx));
	gfx.SurfaceCommand = origSurface; gfx.EndFrame = origEnd;
	haiku_gpu_attach(&gfx, view);
	static Args args = {&units, argc > 2 ? atof(argv[2]) : 8.0, argc > 3 ? atof(argv[3]) : 60.0, &gfx, W, H};
	resume_thread(spawn_thread(feeder, "feeder", B_NORMAL_PRIORITY, &args));
	app.Run();
	return 0;
}
