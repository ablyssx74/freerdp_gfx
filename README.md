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

64-bit:

    pkgman install freerdp_devel
    make package

32-bit:

    pkgman install freerdp_x86_devel
    setarch x86 make package

## The change

[patches/graphics-pipeline.diff](patches/graphics-pipeline.diff) is the change against the HaikuPorts source.

## Credits and license

The Haiku window is by Gerasim Troeglazov (3dEyes) and the Haiku porters, part of the FreeRDP port. Apache License 2.0, as
FreeRDP. See [LICENSE](LICENSE).
