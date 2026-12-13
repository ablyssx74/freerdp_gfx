# Builds freerdp_gfx: Haiku's FreeRDP window with the graphics pipeline connected. Needs freerdp_devel (the headers);
# it links with the system's FreeRDP libraries.
#   make            build/freerdp_gfx
#   make package    build/freerdp_gfx-<version>-1-x86_64.hpkg
VERSION := $(shell tr -d 'v\n' < VERSION)
HEADERS ?= /boot/system/develop/headers
LIBDIR ?= /boot/system/lib
SRCS := $(wildcard client/Haiku/*.cpp)

build/freerdp_gfx: $(SRCS) $(wildcard client/Haiku/*.h) client/Haiku/haiku_resources.rdef
	mkdir -p build
	$(CXX) -O2 -Wall -Iclient/Haiku -I$(HEADERS)/freerdp2 -I$(HEADERS)/winpr2 $(SRCS) -o $@ \
		$(LIBDIR)/libfreerdp-client2.so.2 $(LIBDIR)/libfreerdp2.so.2 $(LIBDIR)/libwinpr2.so.2 -lbe -lnetwork -ltranslation -lmedia
	rc -o build/freerdp_gfx.rsrc client/Haiku/haiku_resources.rdef
	xres -o $@ build/freerdp_gfx.rsrc
	mimeset -f $@

package: build/freerdp_gfx
	rm -rf build/pkg
	mkdir -p build/pkg/bin build/pkg/data/licenses
	cp build/freerdp_gfx build/pkg/bin/
	cp LICENSE build/pkg/data/licenses/freerdp_gfx-Apache-2.0
	sed 's/@VERSION@/$(VERSION)/g' PackageInfo.in > build/pkg/.PackageInfo
	package create -C build/pkg build/freerdp_gfx-$(VERSION)-1-x86_64.hpkg

clean:
	rm -rf build

.PHONY: package clean
