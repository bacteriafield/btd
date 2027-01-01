Name:           btd
Version:        1.0.2
Release:        1%{?dist}
Summary:        Better Than DNF, an RPM package manager that answers from the cache
License:        MIT
URL:            https://github.com/bacteriafield/btd
# The GitHub archive of tag v<version>; it unpacks to btd-<version>/.
Source:         %{url}/archive/v%{version}/%{name}-%{version}.tar.gz

BuildRequires:  cmake
BuildRequires:  gcc
# Only for the module that calls libdnf5, whose API is C++.
BuildRequires:  gcc-c++
# msgfmt compiles the translations in po/ into .mo catalogs.
BuildRequires:  gettext
BuildRequires:  ninja-build
BuildRequires:  pkgconfig(json-c)
BuildRequires:  pkgconfig(libdnf5)
BuildRequires:  pkgconfig(libsolv)

# The commands and options btd does not handle itself go to dnf5.
Requires:       dnf5
# Some of those commands: builddep, copr, config-manager...
Requires:       dnf5-plugins

%description
btd does what dnf5 does, on the same system and with the same results, but
answers queries much faster by reading dnf5's own cache directly.

Search results are numbered and picked like 1 3 2-4. Installs take what
dnf5 takes: package names, versions, capabilities such as pkgconfig(gtk4),
programs, groups and files.

The cache btd reads is dnf5's: the libsolv files under /var/cache/libdnf5,
the rpmdb and libdnf5's system state. btd uses them only when they are
exactly what dnf5 would use, and prints exactly what dnf5 prints, with
labels from dnf5's own translations.

Installs, upgrades, removals and undoing them are libdnf5 transactions,
elevated with sudo, run0, doas or pkexec, and recorded in dnf5's history.
Any other dnf5 command or option is passed through as is.

%prep
%autosetup

%build
# BTD_VERSION is what btd --version prints.
%cmake -G Ninja -DBTD_VERSION=%{version} -DBUILD_TESTING=OFF
%cmake_build

%install
%cmake_install
%find_lang %{name}

%files -f %{name}.lang
%license LICENSE
%doc README.md
%{_bindir}/btd
%{_libdir}/btd/

%changelog
* Mon Oct 26 2026 bacteriafield <evan.limeira@gmail.com> - 0.0.1-1
- First package
