# TantraOS as a Linux computer

Developer mode puts Debian 13 on the phone, with `apt`, `sudo` and Debian's own service manager. Terminal opens in it, and servers you install there keep running like on any Linux machine.

## Turn it on

Settings > Developer mode. If the phone has a screen lock PIN, it asks for it. Debian comes with TantraOS, so this needs no download: it is unpacked in under a minute and uses about 200 MB. Then open Terminal:

```
user@tantraos:~$ sudo apt update
user@tantraos:~$ sudo apt install ftp
```

- `sudo` asks for no password: the phone's lock screen protects it.
- `~/Phone` is the phone's documents folder (Documents, Pictures, Downloads). It is encrypted, so it can only be read after the first unlock.
- It is Debian, so packages come with `apt`. `yum` and `dnf` are for other distributions.
- Phone apps are separate: they are `.tapp` packages with their own icon on the home screen. What `apt` installs is used from Terminal or over the network.

Without developer mode, Terminal is a plain shell of the phone's own system, which is read-only.

## Run a server

Install it with `apt`; it starts by itself, also after a restart, before the phone is unlocked. The phone's firewall lets nothing in until you say so: Settings > Developer mode > Open to the network lists the servers that are running, each with a switch. The same page shows the phone's address.

To keep servers reachable while the screen is off, turn on **Keep running**. The phone then does not sleep, which uses more battery; plug it in for a long run.

### FTP

```
sudo apt install vsftpd
sudo passwd user          # the password for logging in over FTP
```

Then switch on **vsftpd** (port 21) in Settings. FTP sends files over a second connection, so give it a fixed port range and open that too:

```
printf 'pasv_min_port=40000\npasv_max_port=40010\nwrite_enable=YES\n' | sudo tee -a /etc/vsftpd.conf
sudo systemctl restart vsftpd
```

In Settings, tap **+** and enter `40000-40010`. FTP is not encrypted, passwords included. With SSH on, `sftp user@ADDRESS` does the same job safely and needs no extra ports.

### Web

```
sudo apt install nginx
```

Switch on **nginx** (port 80) and open `http://ADDRESS/` on another device. Files are in `/var/www/html`.

### SSH

1. In Terminal, choose a password: `sudo passwd user`.
2. In Settings > Developer mode, turn on **SSH**. The row shows the command to use on the computer: `ssh user@ADDRESS`.

Whoever knows this password controls Debian and can read the phone's documents, and anyone on the same network can try to guess it, so choose a long one. The same password is used for FTP, which sends it unencrypted.

A key is safer. On the computer, `ssh-copy-id user@ADDRESS` adds its key, or paste the key with **Add an SSH key** in Settings. To then refuse passwords, change `PasswordAuthentication` to `no` in `/etc/ssh/sshd_config.d/tantraos.conf` and run `sudo systemctl restart ssh`.

If the phone cannot be reached with its screen off, turn on **Keep running** or plug it in.

## Turn it off

Turning developer mode off deletes Debian, everything installed in it and the files in its home folder, and closes its ports. The phone's documents stay. System updates do not touch Debian; keep it current with `sudo apt upgrade`.

## Limits

- Debian shares the phone's kernel and network. It cannot load kernel modules or set the clock.
- Desktop programs do not open windows yet, and USB devices are not passed through yet (PLAN.md, M10.4 and M10.5).
- Programs in Debian can read `~/Phone`. Root in Debian is kept away from the phone's system and storage devices, but it is not a strong wall like a virtual machine: install only what you trust, as on any computer.

## How it works

`tantraos-devd` (`userspace/devd/`) unpacks `/usr/share/tantraos/debian.tar.xz`, part of the verified system image, into `/data/dev/debian` and runs it as a systemd-nspawn container (`tantraos-debian.service`). Terminal's `tantraos-dev-shell` asks it for a login shell. Open ports go into two nftables sets, `dev_tcp` and `dev_udp`. The base system is made on the PC with `make debian-base` (`tools/build-debian-base.sh`), from packages checked against Debian's signature.
