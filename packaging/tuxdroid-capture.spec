Name:           tuxdroid-capture
Version:        0.1.0~dev
Release:        0
Summary:        Native Linux Android camera, screen, and microphone virtual capture utility
License:        GPL-3.0-or-later
URL:            https://github.com/wellivea1/TuxDroidCapture
Source0:        %{name}-%{version}.tar.xz

BuildRequires:  gcc
BuildRequires:  python3-devel
BuildRequires:  meson >= 1.0
BuildRequires:  ninja
BuildRequires:  pkgconfig
BuildRequires:  pkgconfig(gtk4) >= 4.16
BuildRequires:  pkgconfig(glib-2.0) >= 2.74
BuildRequires:  pkgconfig(gio-2.0) >= 2.74
BuildRequires:  pkgconfig(cairo)
BuildRequires:  pkgconfig(pangocairo)
BuildRequires:  pkgconfig(libpipewire-0.3) >= 1.0
BuildRequires:  pkgconfig(libavcodec)
BuildRequires:  pkgconfig(libavutil)
BuildRequires:  pkgconfig(libswresample)
BuildRequires:  pkgconfig(vulkan)
BuildRequires:  pkgconfig(egl)
BuildRequires:  pkgconfig(glesv2)
BuildRequires:  pkgconfig(avahi-client)
BuildRequires:  pkgconfig(avahi-glib)
BuildRequires:  shaderc

Requires:       android-tools
Requires:       pipewire
Requires:       pipewire-tools
Requires:       python3-gobject-cairo
Requires:       python3-pycairo
Requires:       typelib-1_0-Gtk-4_0

%description
TuxDroid Capture streams Android phone camera, screen, and microphone capture
over USB or wireless ADB into native Linux PipeWire virtual Video/Source and
Audio/Source nodes, with optional v4l2loopback compatibility output.

%prep
%autosetup

%build
%meson -Dtests=false
%meson_build

%install
%meson_install

%files
%license LICENSE THIRD_PARTY_NOTICES.md
%{_bindir}/tuxdroid-capture
%{_bindir}/tdcctl
%{_datadir}/tuxdroid-capture/
%{_datadir}/applications/io.github.wellivea1.TuxDroidCapture.desktop
%{_datadir}/metainfo/io.github.wellivea1.TuxDroidCapture.metainfo.xml
%{_datadir}/icons/hicolor/scalable/apps/io.github.wellivea1.TuxDroidCapture.svg
%{_datadir}/icons/hicolor/symbolic/apps/io.github.wellivea1.TuxDroidCapture-symbolic.svg

%changelog
* Mon Dec 21 2026 Anthony <wellivea1@users.noreply.github.com> - 0.1.0~dev-0
- Initial TuxDroid Capture openSUSE RPM packaging scaffold.
