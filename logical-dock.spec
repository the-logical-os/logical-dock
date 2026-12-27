Name:           logical-dock
Version:        2.2.2
# ALWAYS change this index after rebuilding
Release:        3%{?dist}
Summary:        Standalone dock panel with folder stacks and search widget for Logical OS

License:        GPL-3.0-or-later

# Source tarball packed from the standalone Project/logical-dock directory:
#   tar --exclude=build --exclude=redhat-linux-build --exclude=.git -czf ~/rpmbuild/SOURCES/logical-dock-2.0.0.tar.gz --transform 's,^logical-dock,logical-dock-2.0.0,' -C ~/Project logical-dock
Source0:        %{name}-%{version}.tar.gz

BuildRequires:  cmake >= 3.20
BuildRequires:  gcc-c++
BuildRequires:  ninja-build
BuildRequires:  pkgconfig
BuildRequires:  wayland-devel
BuildRequires:  pkgconfig(cairo)
BuildRequires:  pkgconfig(gio-2.0)
BuildRequires:  pkgconfig(librsvg-2.0)
BuildRequires:  pkgconfig(pangocairo)
BuildRequires:  pkgconfig(wayland-client)
BuildRequires:  pkgconfig(wayland-cursor)
BuildRequires:  pkgconfig(xkbcommon)
BuildRequires:  systemd-rpm-macros
BuildRequires:  cmake(nlohmann_json)
BuildRequires:  pkgconfig(wayland-protocols)
BuildRequires:  stb_image-devel

Requires:       glib2
Requires:       python3
Requires:       python3-dbus
Requires:       python3-gobject
Requires:       wl-clipboard
Requires:       xdg-utils
Requires:       font(materialsymbolsrounded)
Requires:       font(googlesansflex)

Recommends:     breeze-icon-theme
Recommends:     kf6-breeze-icons
Recommends:     (zenity or kdialog)
Recommends:     hyprland
Recommends:     quickshell
Enhances:       hyprland

# Keep helper script bytecompilation outside Python sitelib from producing unpackaged files
%global _python_bytecompile_extra 0

%description
Standalone pure C++20 and Cairo bottom dock panel for Hyprland and Wayland
compositors (no Qt dependencies). Features Material You 3 theming, multi-mode
search widget, vertical resize, auto-hide, macOS-like pinned XDG folder stacks
with grid/list popups, 2D drag-and-drop reordering and drag-off removal, context
menus, live window previews, and D-Bus/title progress indicators.

%prep
%autosetup

%build
%cmake
%cmake_build

%install
%cmake_install

# Ensure helper progress monitor script is executable
if [ -f %{buildroot}%{_datadir}/%{name}/scripts/dock-progress-service.py ]; then
    chmod 0755 %{buildroot}%{_datadir}/%{name}/scripts/dock-progress-service.py
fi

install -Dm644 data/logical-dock.service %{buildroot}%{_userunitdir}/logical-dock.service
mkdir -p %{buildroot}%{_userunitdir}/logical-shell-session.target.wants
ln -s ../logical-dock.service %{buildroot}%{_userunitdir}/logical-shell-session.target.wants/logical-dock.service

%files
%doc README.md
%{_bindir}/%{name}
%dir %{_datadir}/%{name}
%dir %{_datadir}/%{name}/scripts
%{_datadir}/%{name}/scripts/dock-progress-service.py
%{_sysconfdir}/logical-settings.d/50-logical-dock.json
%{_userunitdir}/logical-dock.service
%{_userunitdir}/logical-shell-session.target.wants/logical-dock.service

%changelog
* Sun Dec 06 2026 fb24m <hello@fb24m.ru> - 2.0.0-4
- Fix window preview popup disappearing when hovered over
- Fix window capture memory leak, shrink dock surface to content width, eliminate unclipped cairo_push_group temp allocations, and trim glibc heap

* Sun Dec 06 2026 fb24m <hello@fb24m.ru> - 2.0.0-3
- Fix drag-and-drop reorder snap/jump animations, suppress hover popups during DnD, match Pango/Cairo font metrics with Qt

* Sun Dec 06 2026 fb24m <hello@fb24m.ru> - 2.0.0-1
- Rewrite logical-dock as standalone pure C++20/Cairo Wayland client without Qt
