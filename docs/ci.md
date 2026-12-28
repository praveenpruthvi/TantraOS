# Continuous integration

Every push to `master`, every pull request and every `v*` tag runs `.github/workflows/build.yml`:

1. `make docker-build`: the build container
2. `make build`: the full image (incremental on the runner)
3. `make test`: boots the image headless in QEMU and runs the boot and UI checks (`tools/test-image.py`)
4. Test results (serial log, screenshots, `summary.txt`) are uploaded as a workflow artifact
5. On a `v*` tag: the disk image (zstd-compressed), kernel and `SHA256SUMS` are attached to a GitHub release

## Running the tests locally

```
make build
make test                 # all checks, 64 GiB disk
docker run --rm -i -u $(id -u):$(id -g) -v $PWD:/work -w /work tantraos-builder \
    python3 tools/test-image.py --size 128 --only boot
```

`--only boot|ui|update|dev|web` runs one part. Each part has its own VM and folders (results in `out/test-results-PART/`), so two parts can run at the same time.

Results land in `out/test-results/`. Exit code 0 means every check passed.

| Suite | Checks |
|---|---|
| image | kernel Image under 15 MB, rootfs under 768 MB, every kernel fragment option present in the built kernel |
| boot | login prompt reached, system state `running`, no failed units, `/data` is F2FS and fills the disk, zram on, PSI available, idle memory within budget (`tantraos-mem-budget`), A/B slot confirmed, shell active; then a reboot: same machine-id, previous boot's logs readable, journal on `/data`, boot time (kernel from the kernel log, userspace from systemd) |
| ui | home screen drawn, tapping an app without a command shows the toast, Terminal opens fullscreen, typing `exit` returns home, swipe up from the bottom edge goes home (app keeps running), a short edge drag stays in the app, Super+H goes home |
| dev | developer mode (needs the internet): Debian starts, Terminal opens in it, `apt install ftp vsftpd`, ports closed until opened (tried from the PC), SSH with a key and with a password, everything back after a restart, all gone after turning it off, the PIN asked |

The UI checks compare screen regions (brightness of the wallpaper strip and the toast area), so they need updating when the home screen layout changes. Tap positions are at the top of `tools/test-image.py`.

## Self-hosted runner setup (one time)

The workflow needs a self-hosted runner with the labels `self-hosted, linux, x64, tantraos`. GitHub-hosted runners don't have the ~30 GB of free disk a Buildroot build needs.

Requirements on the runner machine: Docker (the runner user must be in the `docker` group), git, about 40 GB free, and network access.

1. On GitHub: repository **Settings → Actions → Runners → New self-hosted runner**, choose Linux x64, and follow the download and `./config.sh` steps shown there. When asked for labels, add `tantraos`.
2. Install it as a service so it survives reboots: `sudo ./svc.sh install && sudo ./svc.sh start`.
3. Push a commit, or run the workflow by hand from the **Actions** tab, and check the **build** job.

The runner keeps its workspace between runs (`dl/` and `out/` are reused), so after the first full build most pushes take minutes. Use **Run workflow → clean build** when the Buildroot config or toolchain changes in a way an incremental build can't handle.

### Security note

A self-hosted runner executes code from the repository on that machine. Keep the repository's Actions setting **"Require approval for all outside collaborators"** on, so pull requests from forks don't run on your machine without your approval.
