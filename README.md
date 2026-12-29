# freerdp_gfx

FreeRDP for Haiku that shows a picture from servers which only send it through the RDP graphics pipeline, such as KDE's
remote desktop server (krdp). Haiku's `freerdp` 2.11.7 connects to them but stays black: its window never hands the graphics
channel to FreeRDP's drawing code.

This is that window (from HaikuPorts' FreeRDP patch set) with the channel connected, and it follows the server's screen size.
It installs as `freerdp_gfx` beside the system's `freerdp` and uses the system's FreeRDP libraries. 64-bit Haiku only.

## Use

Start **FreeRDP GFX** from the Applications menu, or run `freerdp_gfx` with no options, for a window where you keep your
servers and choose the display, monitor and picture. A password is kept only if you tick "Remember the password"; it goes
to the system's keystore, which asks you before the program may use it.

In Terminal:

    freerdp_gfx /u:NAME /v:ADDRESS /gfx:AVC420 /f

`/f` is full screen; to close it, rest the pointer at the top middle of the screen until a yellow
bar appears. Leave `/f` out for a window, and set its size with `/size:1280x720`.

**Two monitors:** add `/monitors:0` to `/f` for the left (or top) one, or `/monitors:1` for the right (or bottom) one.

    freerdp_gfx /u:NAME /v:ADDRESS /gfx:AVC420 /f /monitors:1

**A window you can resize:** add `/smart-sizing` and leave out `/f`. The picture is stretched or shrunk to the window, keeping
its shape, and the pointer is adjusted to match. `/smart-sizing:1280x720` sets the window's first size.

    freerdp_gfx /u:NAME /v:ADDRESS /gfx:AVC420 /smart-sizing

**Password:** without `/p:`, it asks for it in Terminal. If the sign-in is refused, a message says so.

**Keys:** every key goes to the remote desktop, so Ctrl+C, V, X, A and Q work there. To close FreeRDP GFX, use the window's
close button.

The command takes `freerdp`'s options.

## Install

Install it with [Ablyss Package Manager](https://github.com/ablyssx74/Ablyss_Package_Manager), or take the `.hpkg` from the
releases.

## Build

    pkgman install freerdp_devel
    make package

## Vitruvian

The `vitruvian` branch is the same window for [Vitruvian](https://github.com/VitruvianOS/Vitruvian) (V\OS), moved to
FreeRDP 3 (the system's, from Debian). It is used the same way:

    freerdp_gfx /u:NAME /v:ADDRESS /gfx:AVC420 /smart-sizing

With an NVIDIA card (the driver from vos-nvidia, which brings `libnvcuvid`; the package only suggests it, so installing
FreeRDP never starts a driver install), the video is decoded by the card and its
colours and scaling are done by a shader, so the processor is left almost idle (about a tenth of what the software
decoding takes). Without NVIDIA it works as before; `HAIKU_GFX_NO_GPU=1` turns the card's part off, and
`HAIKU_GFX_GPU_DEBUG=1` says what it does. [test/gputest.cpp](test/gputest.cpp) feeds a video file to that part without a server.

The clipboard carries plain text both ways. Install it with Ablyss Package Manager, or take the `.deb` from the releases;
it installs only on the `vos` version named there.

To build:

    sudo apt install g++ make pkg-config freerdp3-dev libwinpr3-dev
    make -f Makefile.vitruvian deb

## The change

[patches/graphics-pipeline.diff](patches/graphics-pipeline.diff) is the change against the HaikuPorts source.

## Credits and license

The Haiku window is by Gerasim Troeglazov (3dEyes) and the Haiku porters, part of the FreeRDP port. Apache License 2.0, as
FreeRDP. See [LICENSE](LICENSE).
