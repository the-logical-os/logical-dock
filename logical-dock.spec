Name:          	logical-dock
Version:        1.2.0
Release:        1%{?dist}
Summary:        Standalone dock panel with folder stacks and search widget for Logical OS

License:        GPL-3.0-or-later
BuildArch:      noarch

# Source tarball packed from the standalone quickshell/logical-dock directory:
#   tar -cJf ~/rpmbuild/SOURCES/logical-dock-1.1.0.tar.xz --transform 's,^logical-dock,logical-dock-1.1.0,' -C ~/.config/quickshell logical-dock
Source0:        %{name}-%{version}.tar.gz

Requires:       (quickshell or quickshell-git)
Requires:       qt6-qt5compat
Requires:       qt6-qtdeclarative
Requires:       qt6-qtwayland
Requires:       python3
Requires:       python3-dbus
Requires:       python3-gobject
Requires:       glib2
Requires:       wl-clipboard
Requires:       file
Requires:       font(materialsymbolsrounded)

Recommends:     breeze-icon-theme
Recommends:     kf6-breeze-icons
Recommends:     (zenity or kdialog)
Recommends:     hyprland

# Pure QML/Python runtime configuration under /etc/xdg; skip bytecode generation outside Python sitelib
# and ignore helper scripts in RPM auto-dependency scanning (some scripts use `env -S` shebangs)
%global _python_bytecompile_extra 0
%global __requires_exclude_from ^%{_sysconfdir}/xdg/quickshell/.*$
%global __provides_exclude_from ^%{_sysconfdir}/xdg/quickshell/.*$

%description
Standalone bottom dock panel for Quickshell and Hyprland featuring macOS-like
pinned XDG folder stacks with drag-and-drop, 2D icon reordering and drag-off
removal, window live previews, D-Bus/title progress indicators, and an
integrated multi-mode search widget.

%prep
%autosetup -n %{name}-%{version}

%build
# No compilation required (QML + Python scripts)

%install
install -d -m 0755 %{buildroot}%{_sysconfdir}/xdg/quickshell/logical-dock
cp -a . %{buildroot}%{_sysconfdir}/xdg/quickshell/logical-dock/

# Ensure helper scripts are executable and clean up any stray caches/spec files
find %{buildroot}%{_sysconfdir}/xdg/quickshell/logical-dock -type d -name "__pycache__" -exec rm -rf {} +
rm -f %{buildroot}%{_sysconfdir}/xdg/quickshell/logical-dock/*.spec
if [ -d %{buildroot}%{_sysconfdir}/xdg/quickshell/logical-dock/scripts ]; then
    find %{buildroot}%{_sysconfdir}/xdg/quickshell/logical-dock/scripts -type f \( -name "*.py" -o -name "*.sh" \) -exec chmod 0755 {} +
fi

# Optional drop-in tab for standalone quickshell-settings
install -d -m 0755 %{buildroot}%{_sysconfdir}/xdg/quickshell/settings/plugins
if [ -d settings-plugins ]; then
    cp -a settings-plugins/* %{buildroot}%{_sysconfdir}/xdg/quickshell/settings/plugins/
    rm -rf %{buildroot}%{_sysconfdir}/xdg/quickshell/logical-dock/settings-plugins
fi

install -d -m 0755 %{buildroot}%{_bindir}
cat > %{buildroot}%{_bindir}/logical-dock <<'EOF'
#!/bin/sh
exec qs -c logical-dock "$@"
EOF
chmod 0755 %{buildroot}%{_bindir}/logical-dock

%files
%{_bindir}/logical-dock
%dir %{_sysconfdir}/xdg/quickshell
%{_sysconfdir}/xdg/quickshell/logical-dock
%dir %{_sysconfdir}/xdg/quickshell/settings
%{_sysconfdir}/xdg/quickshell/settings/plugins

%changelog
* Thu Nov 26 2026 fb24m <hello@fb24m.ru> - 1.0.0-1
- Initial standalone package for Quickshell dock panel
