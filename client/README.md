# Awase client

The app volunteers run: a native Be API app for Renku OS, in the Awase
ink-and-seal look. It builds for a **RenkuOSPorts coordinator**, the
portal at [Druware/RenkuOSPorts-Portal](https://github.com/Druware/RenkuOSPorts-Portal),
or shows a **simulated demo pool** of the two-build design, in which
nothing is built or uploaded.

Releases, on the [releases page](https://github.com/idumych/awase/releases):

- **Awase 0.6.0, Renku OS:** an x86_64 package and an arm64 one. It adds
  building with HaikuPorter when no build command is given, using all cores
  on a kernel with an OOM killer, waiting for disk space, and a list of this
  machine's builds that wait for a match.
- **Linux and VitruvianOS** are still on 0.5.0: an AppImage for x86_64 and
  aarch64, built with [Hokku](https://github.com/idumych/hokku), a fork of
  Cosmoe, and an amd64 `.deb` for VitruvianOS 0.7, a BeOS-like OS based on
  Linux. They're on the [0.5.0 release](https://github.com/idumych/awase/releases/tag/v0.5.0).

The arm64 builds are lite: without an accelerator for x86 code they have no
x86 build VM (below).

## Screenshots

![Awase on Renku OS: the demo pool with seals, glowing threads and builds in flight](docs/screenshots/renku-demo-pool.png)

The demo pool on Renku OS (x86_64).

![The Virtual machines window on Renku: the machine's checks and the x86 architecture, before setup](docs/screenshots/renku-vm-setup.png)

Pool › Virtual machines… checks the machine first: a 64-bit x86 processor, NVMM, memory, disk space and QEMU, which it installs if it's missing.

![Setting up the x86 VM: QEMU installed, NVMM checked, Renku's image downloading](docs/screenshots/renku-vm-download.png)

Setup in progress: QEMU installed from Renku's ports, NVMM tested, Renku's x86 image downloading.

![The x86 VM is ready: all six steps done, zlib built as the test](docs/screenshots/renku-vm-ready.png)

The x86 build VM ready, after a test build of zlib (Renku OS x86_64 with NVMM, in QEMU).

![Awase on Linux under Wayland: a seal landing on readline](docs/screenshots/linux-demo-pool.png)

The AppImage on Linux (aarch64, Wayland), as a seal lands on readline.

![Mini mode on Renku, and the Deskbar replicant's ring filling as a build goes](docs/screenshots/renku-mini-deskbar.png)

Mini mode on Renku OS (x86_64), and the Deskbar replicant (enlarged) as a build goes.

## Building for a coordinator

Choose Pool › Coordinator… and enter the coordinator's address, this
machine's build client ID and secret (made on the coordinator's Clients
page; the secret is shown once), and, optionally, a build command. On
Renku and Haiku, with the build command left empty, Awase builds with
HaikuPorter itself, as the portal's own client does: it clones the ports
repository the coordinator names into `<work folder>/haikuporter`, keeps
its own `haikuports.conf` there, installs git and HaikuPorter with pkgman
if they're missing, and builds each port with its dependencies. HaikuPorter
installs each build's dependencies (`haiku_devel` first) into the system,
so keep a few GB free on the boot volume. A build that is killed, or a
machine that stops mid-build, leaves HaikuPorter's chroot in the port's
work folder with its file systems still mounted, and the next build of
that port would wait forever for its packages; Awase unmounts and removes
such folders before and after every build. Renku has no out-of-memory
killer: out of memory, page faults fail and the build's programs crash, so
Awase runs no more jobs than there are 1.5 GB of memory for, and a program
of the build that crashes ends instead of waiting at the debugger's alert
(which would leave the build hanging until someone answered it).

Big ports need room: swift's build fills about 15 GB before it packages.
Awase claims no job while the work folder has less than 25 GB free (it
says so, and carries on once there is space), and a build that still fills
the disk gives its job back instead of failing it. Retries after a failed
attempt keep the sources and the build tree, so they carry on where the
build stopped. That needs
a build client for this machine's platform (an x86_64 client on x86_64
Renku); Awase says so if it isn't. On Linux a build command is needed.
Awase then does what the portal's own client does, with the same
build-command contract:

- claims the next queued job for its client's platform (the coordinator
  orders them by build priority, then age);
- runs `<build command> <port> <version> <outdir>` with
  `RENKUPORTS_PLATFORM`, `RENKUPORTS_JOB_ID` and `RENKUPORTS_RECIPE_PATH`
  set, `RENKUPORTS_PORTS_URL` and `RENKUPORTS_PORTS_REF` when the
  coordinator names the ports repository it builds from (as the portal's
  container clients get them), and `AWASE_CORES`, the cores you lend;
- uploads every `.hpkg` the command left in `<outdir>`, each with its
  SHA-256, then completes the build with the log, or fails the job with a
  reason. Packages of other ports (dependencies the build made on the way)
  are recorded by the coordinator but not published;
- on connecting, gives back a job the coordinator still has this client
  on: one a crash or power cut kept Awase from giving back ("client
  stopped"), instead of leaving it stuck until its lease runs out;
- on quit, stops a running build and gives the job back ("client
  stopped"), so it goes back to the queue at once without counting as a
  failure. A local problem (the work folder can't be made, the build
  command won't start) gives the job back too, and Awase waits before
  claiming again. A coordinator older than the release route gets a
  failure with "infrastructure: <reason>" instead.

View › Mini mode (Alt+M on Renku, Ctrl+M on Linux) shrinks the window to
what's building, three figures, and Full view and Pause buttons, for
keeping an eye on it in a corner of the screen. Awase starts in whichever
mode it was in when you quit, and remembers where each window was.

On Renku, View › Show in Deskbar adds a small ring to Deskbar's tray that
fills as the build goes (gold while paused, grey when Awase isn't running).
Its tooltip says what's building; a click shows Awase or starts it, and a
right-click pauses, resumes or removes it. Deskbar keeps it after a restart.

Pause and "When idle" stop the build's whole process group and resume
it. So does the temperature limit ("Pause above"): while the CPU is over
it, the build is stopped, and it carries on once the CPU is 5 °C under the
limit again. The reading is taken every 5 seconds and shown under the
slider, or "no sensor" when the machine has none Awase can read: on Renku
that's the acpi_thermal, pch_thermal and amd_thermal drivers'
`/dev/power` devices (the hottest counts); on Linux, a CPU thermal zone
or the k10temp, coretemp or zenpower sensor. Without a sensor the limit
does nothing. The window shows the build's step (from HaikuPorter's messages,
roughly), its last log line, the time so far, and the coordinator's
published packages for the platform, with the ports this machine built
ringed.

The coordinator now does the two-build check itself: every job is built
twice and published only when both builds have the same contents, with a
different client preferred for the second build. A completed build is
therefore "built, to be checked against another build", not published
yet. A published package that two builds matched gets the 合 seal; one
published without (imported, older than the check, or approved by an
admin despite a difference) gets an empty frame.

`scripts/awase-mock-build.sh` is a stand-in build command that makes a
small fake package, for trying the whole path without building anything.
The x86 VM (below) builds with the same HaikuPorter script.

The settings, including the client's secret, are kept in
`~/config/settings/Awase`, readable only by you.

## Building for x86 too, in a virtual machine

On a 64-bit x86 machine with hardware virtualization (NVMM on Renku and
Haiku, KVM on Linux and VitruvianOS), Awase can also build the pool's x86
jobs, in a Renku x86_gcc2h VM run by QEMU. Choose Pool › Virtual machines… or the "Build x86 too" button. It
checks the machine first: 64-bit x86, NVMM, memory, free disk (the VM
takes 20 GB; BFS has no sparse files) and QEMU. Without NVMM it says why
(usually VT-x or AMD-V switched off in the firmware, a VM without nested
virtualization, or on Linux the kvm module not loaded or you not in the
kvm group) and sets nothing up: emulated, the VM would be far too slow to
build for the pool. On an x86 machine either runs only x86 code, so x86 is
the only architecture offered; the arm64 builds are lite ones, without the
VM.

The VM needs its own build client on the coordinator, made for the x86
platform: its ID and secret go in the window. Setting up then takes six
steps, each with its progress:

1. **Install QEMU**, if it isn't there: from HaikuPorts with pkgman on
   Haiku; on Linux with apt, dnf, pacman or zypper (`qemu-system-x86`),
   as root through `sudo` if it needs no password, otherwise `pkexec`,
   which asks for yours.
2. **Check the accelerator**: a VM is started for a moment with
   `-accel nvmm` or `-accel kvm`.
3. **Download** tonight's Renku x86_gcc2h image and the nightly's
   x86_gcc2 repository (for `haiku_devel` at exactly the image's version,
   which HaikuPorter needs and Renku's online repository may not have
   yet), from Renku's GitHub nightly.
4. **Check the image**: both SHA-256s against Renku's.
5. **Install Renku on a 20 GB disk**, unattended, as Haiku's Installer
   does: Awase copies the image and adds a one-time launch job to the copy
   (on Haiku by mounting it; on Linux, which can't write BFS, with Haiku's
   `bfs_shell`, which comes with the AppImage and the .deb, built by
   `tools/build-bfs-shell.sh`). Booted, it formats the VM's disk, copies the system
   packages and settings (and `haiku_devel`), adds Awase's own SSH key,
   makes the disk bootable and powers off. The installed VM then boots,
   and Awase installs HaikuPorter in it over SSH.
6. **Test build**: zlib, with HaikuPorter, in the VM.

"Build in the VM" then boots it and runs a second coordinator client for
the x86 build client, whose build command builds the port in the VM with
HaikuPorter (from the ports repository the coordinator names) and copies
the packages back. The VM uses 4 cores and 3 GB of memory. It's paused
whenever building pauses (Pause, "When idle", the temperature limit), and
powered off on quit, its build given back. The window shows both machines:
"Now building" gets a ring each, the pool a "your VM" marker with its own
comet, and the activity both machines' events.

The VM and its files are in `~/config/non-packaged/data/Awase/vm` on
Renku, `~/config/data/Awase/vm` on VitruvianOS (it has no non-packaged
folder) and `~/.local/share/cosmoe/Awase/vm` for the AppImage.

## awase-tui: the terminal client for Linux servers

![awase-tui running the demo pool, switching between its kiln, ember and tide themes](docs/awase-tui.gif)

The same client for machines without a desktop, such as a VPS or a build
box reached over SSH: the same core (coordinator protocol, build runner,
live loop) in a tiled terminal layout, after the "Tiled" mockup.

- A top bar: what's building, the cores lent, the CPU temperature when the
  machine reports one, the coordinator and the time.
- The repository's published packages (合 when two builds matched, the
  ports this machine built in orange), the
  build with its steps and live log, the CPU use of every core, this
  machine's totals and build-time history, and the coordinator's events.
- One column on narrow terminals (80×24 works).
- Builds pause while the CPU is over `--max-temp` (85 °C by default) and
  carry on once it's 5 °C cooler, as in the app.
- Keys: `p` pause (the build's process group is stopped, not killed),
  `+`/`-` cores, `t` theme (kiln, ember, tide), `q` quit (asks first if a
  build is running, then gives its job back).
- `--plain` prints one timestamped line per event instead, for systemd and
  log files. `--demo` shows the simulated pool.

Ready-made static binaries for Linux, one for each platform the portal
builds for (x86, x86_64, arm64, riscv64), are on the
[releases page](https://github.com/idumych/awase/releases). They need no
libraries and run on any distribution:

```
tar xzf awase-tui-0.2.0-linux-x86_64.tar.gz
cd awase-tui-0.2.0-linux-x86_64
./awase-tui --demo
```

Or build it yourself:

```
make tui                       # needs libcurl and ncursesw
./awase-tui --server https://ports.example.org --client-id <id> \
    --secret-file ~/.config/awase/secret --build-command <command>
```

Settings can live in `~/.config/awase/awase.conf` (see
`tui/awase.conf.example`). The secret comes from a file only you can read
(awase-tui refuses one that others can) or from `$AWASE_SECRET`.
`tui/awase-tui.service` runs `--plain` as a systemd user service, at low
CPU and I/O priority.

## The demo pool

The ports in dependency order, builds travelling from each simulated
volunteer's machine to the package, and the 合 seal landing when two
builds match; a mismatch flashes gold and the package is built again.
Hover a package or a machine for its details. Every volunteer and figure
in it is made up, and the window says so.

## Layout

```
core/        portable C++, no Haiku headers:
             Pool, DemoPool    the pool's rules and the demo
             Portal            the coordinator's build-client API (libcurl)
             Builder           runs a build command, pauses it
             Thermal           the CPU's temperature (Renku, Linux)
             LivePool          claim, build, upload, report or give back,
                               on a thread
             VmHost, VmSetup,  the x86 build VM: the machine's checks, the
             VmRunner,         six-step setup, running it in QEMU with
             VmService         NVMM, and building in it as a second client
             Download          HTTPS downloads with progress
             Json, Sha256
app/         the Be API app: the window, its hand-drawn views, the
             Coordinator window and the Virtual machines window
tui/         awase-tui, the terminal client for Linux (ncurses), with a
             systemd unit and an example config
scripts/     awase-mock-build.sh
tests/       core_test (the rules), live_test (against portal_stub.py,
             a stand-in for the portal's build-client API), vm_test (the
             VM setup against a fake release, QEMU and ssh)
tools/       make-sysroot.sh (cross-building), make-icon.py (the icon),
             release-tui.sh and alpine-sysroot.py (the Linux release)
```

## Building

On Renku OS: `make`. It needs libcurl's headers (`curl_devel`).

On Linux, cross-building for Renku x86_64 from a Renku build tree that
has built an image (it supplies the haiku and haiku_devel packages and
the host tools; the script fetches curl_devel):

```
sh tools/make-sysroot.sh ~/path/to/Source/generated.x86_64
. .sysroot-x86_64/env.sh
make HAIKU_CROSS=1
```

The Linux release, `sh tools/release-tui.sh 0.2.0`, cross-compiles a
static awase-tui for x86, x86_64, arm64 and riscv64 on any Linux host with
clang, lld and python3. It unpacks Alpine's musl, OpenSSL, zlib and
ncurses packages as sysroots (as plain archives; nothing from them is run)
and builds libcurl itself with HTTP and HTTPS only, then writes
`dist/tui-<version>/awase-tui-<version>-linux-<arch>.tar.gz` and `SHA256SUMS`. The
binaries find CA certificates and terminfo where the common distributions
keep them (`SSL_CERT_FILE` and `TERMINFO_DIRS` override).

`make test` builds and runs the tests with the host compiler (it needs
libcurl and python3): the pool's rules, then the coordinator client
against `tests/portal_stub.py`, which follows the portal's
`BuildClientApi.cs` as of commit 4d4d2be: claiming builds, uploads staged
with their SHA-256 checked (a 409 for a different package of the same
name, other ports' packages as extras), the two-build check (one client
after its window, or two clients), failing, `/api/client/me`, the paged
package list, pausing a build, and stopping mid-build (the job given
back).

## Tested

- On the host: `make test`.
- In QEMU (x86_64, KVM) on a nightly image of RenkuOS/Source `main`: the
  demo pool, hovering, the sliders, When idle/Always, Pause/Resume,
  settings kept on quit, the icon in Tracker. From inside Renku against
  the stand-in server on the host: connecting through the Coordinator
  window, then four queued jobs, three built with the mock command,
  uploaded and published, and one failed and reported with its log.
- awase-tui on Linux (in alacritty at 150×42 and 80×24): the demo, all
  three themes, and against the stand-in coordinator: builds published, a
  failed build reported, the build's log followed live, a closed terminal
  and SIGTERM in `--plain` both reporting the running build as stopped,
  and a secret file readable by others refused.
- After the portal's two-build check (commit 56dde86): `make test`, and
  awase-tui `--plain` against the stand-in: two jobs each built twice and
  published, a dependency recorded as an extra, and a build stopped with
  the client going back to the queue. The Renku app was cross-built, not
  run again in QEMU.
- The temperature limit: `make test` with a stand-in sensor (pausing over
  the limit, staying paused until 5 °C under it, a raised limit taking
  effect), and the Linux reading on a laptop (its `TCPU_PCI` zone). The
  Renku reading was cross-built only: QEMU has no thermal sensor, and it
  hasn't run on Renku hardware yet.
- The 0.2.0 Linux release: each of the four static binaries (arm64 and
  riscv64 under qemu-user) built a job against the stand-in in `--plain`,
  twice, to Succeeded; the full-screen demo drew in a pseudo-terminal;
  HTTPS reached a real site and refused a self-signed certificate. Not
  yet run on real arm64, riscv64 or 32-bit x86 hardware.
- Not tested yet: the real portal server (it needs SQL Server and blob
  storage; the stand-in follows its code), a real HaikuPorter build, real
  hardware, the Linux build through Hokku.
