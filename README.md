# Print HUD

![Print HUD halfway through a print, during a filament change](docs/screenshot.png)

A desktop monitor for Bambu Lab 3D printers, built for [Omarchy](https://omarchy.org).

The window shows the object your printer is making, turning slowly in 3D. The
part already printed is drawn solid in your theme's accent color, the layer
under the nozzle glows, and the part still to come is drawn as a faint
wireframe. Around it, a HUD shows:

- **What the printer is doing**: heating the bed, auto bed leveling, changing
  filament, printing, paused, finished, and about thirty other stages
- **The job's name**
- **Nozzle and bed temperatures**, each against its target
- **Progress**: percent done, a progress bar, the current layer, and the time left
- **The connection**: online, and the printer's address

It talks to the printer directly over your home network. Nothing goes through
Bambu's cloud, and you don't need Bambu Studio, Bambu Handy, or LAN-only mode.

Like Omarchy's own apps, it follows your theme (light or dark, and its accent
color) and your language. It changes live when you switch either one, and
everything resizes with the window, from a narrow tile to full screen.

![Before the first layer: the whole model as a wireframe while the nozzle heats](docs/preparing.png)

## Contents

- [Requirements](#requirements)
- [Install on Omarchy](#install-on-omarchy)
- [Connect your printer](#connect-your-printer)
- [Using it](#using-it)
- [How it works](#how-it-works)
- [Troubleshooting](#troubleshooting)
- [Update or uninstall](#update-or-uninstall)
- [Privacy and security](#privacy-and-security)
- [Development](#development)

## Requirements

- **Omarchy**, or any Arch-based Linux running Wayland. It is built and tested
  on both x86_64 and ARM (aarch64, including Asahi on Apple Silicon Macs).
- **A Bambu Lab printer on the same network as your computer.** It is tested
  on the A1. The P1P, P1S, A1 mini, X1C, and X1E share the same local
  interface and should work. The H2D reports some temperatures differently and
  may not show every reading.
- **The printer's IP address, access code, and serial number**, all shown on
  its screen (see below).

## Install on Omarchy

On Omarchy, or any Arch-based Linux running Wayland:

```sh
curl -fsSL https://raw.githubusercontent.com/NostraJames/printhud/main/install.sh | bash
```

It's a short script, and you should read any script before piping it to bash:

```sh
curl -fsSL https://raw.githubusercontent.com/NostraJames/printhud/main/install.sh | less
```

What it does:

1. Installs the build tools and Qt packages you're missing with
   `sudo pacman -S --needed`, after showing you the list. That's the only
   thing it uses `sudo` for, and it refuses to run as root.
2. Downloads the latest tagged release from this repository, builds it (a
   minute or two), and installs it into `~/.local`: the `printhud` program,
   its launcher entry, and its icon. Nothing outside your home folder changes.

Then open **Print HUD** from the app launcher.

Print HUD needs a working GPU driver for Qt Quick 3D. Run it from a terminal
(`printhud`) and look for errors mentioning RHI, Vulkan, or OpenGL.

To slice and send prints too, see [Plate](https://github.com/NostraJames/plate),
which shares Print HUD's printer settings.

### Build it yourself

```sh
sudo pacman -S --needed base-devel cmake git qt6-base qt6-declarative qt6-quick3d \
    qt6-shadertools qt6-svg qt6-wayland curl libarchive
git clone https://github.com/NostraJames/printhud.git
cd printhud
bin/build
cmake --install build --prefix ~/.local
```

## Connect your printer

The first time you open Print HUD, it asks for three things. All of them are
on the printer's touchscreen.

| Field | Where to find it on the printer |
| --- | --- |
| **IP address** | Settings → WLAN / Network (e.g. `192.168.1.40`) |
| **Access code** | Settings → WLAN / Network, next to the IP address (8 characters) |
| **Serial number** | Settings → Device (e.g. `01P00A123456789`) |

The menus differ a little between models. On the X1 series, both the IP
address and the access code are under **Settings → Network**.

Press **Connect**. Within a second or two the status at the top right should
say **● ONLINE** with the printer's address, and the temperatures should fill
in.

A few things to know:

- **The access code changes** whenever you refresh it on the printer, and
  sometimes when LAN-only mode is switched on or off. If Print HUD suddenly
  says the printer refused the access code, read it off the printer again and
  press <kbd>S</kbd> to update it.
- **Give the printer a fixed address.** If your router hands it a new IP,
  Print HUD can't find it. Reserve one in the router's DHCP settings.
- **Your settings are stored** in `~/.config/printhud/printer.json`, readable
  only by your user. The access code is the printer's password, so keep that
  file to yourself.

## Using it

Leave it open on a second monitor or a workspace, and glance over now and
then. It reconnects by itself if the printer reboots, goes to sleep, or drops
off Wi-Fi.

### Keys and mouse

| Key | What it does |
| --- | --- |
| <kbd>Space</kbd> | Pause or resume the turning |
| Drag | Turn the model by hand, and tilt it up or down |
| Scroll, <kbd>+</kbd> <kbd>−</kbd> | Zoom in or out |
| <kbd>0</kbd> | Reset the zoom and tilt |
| <kbd>P</kbd> | Pause or resume the print on the printer |
| <kbd>X</kbd> | Abort the print (asks first) |
| <kbd>C</kbd> | Show or hide the printer's camera |
| <kbd>L</kbd> | Turn the chamber light on or off |
| <kbd>W</kbd> | Turn the watchdog on or off |
| <kbd>U</kbd> | Copy the link for looking at the camera from your phone |
| <kbd>D</kbd> | Dismiss an alert |
| <kbd>T</kbd> | Raise a test alert, to see one |
| <kbd>S</kbd> | Printer settings |
| <kbd>?</kbd> | Show or hide the shortcuts |
| <kbd>Q</kbd> | Quit |

### What you see

- **Solid accent color:** layers already printed. The outer wall is bright and
  the infill inside is dimmer, so you can see into the top of the print.
- **White line:** the layer being printed now.
- **Faint rings:** the outer wall of what is still to come, drawn every few
  millimetres up the model.
- **Grid:** the floor under the object.

The fill follows the printer's own layer counter. A filament change, a pause,
or a long first layer shows up on screen as it happens.

### Showing a file from your computer

If the printer's file can't be fetched (see [Troubleshooting](#troubleshooting)),
pass a sliced file on the command line and Print HUD shows it in place of the
printer's:

```sh
printhud ~/Downloads/benchy.gcode.3mf
```

It takes a `.gcode.3mf` (from Bambu Studio or Orca Slicer: **File → Export →
Export plate sliced file**) or a plain `.gcode`.

## How it works

Print HUD uses the two services every Bambu Lab printer runs on your local
network, logging in to both with the access code.

**Live status: MQTT on port 8883 (TLS).** The printer runs a small MQTT
broker. Print HUD subscribes to `device/<serial>/report` and, once on
connecting, asks the printer for its full state. After that, the printer sends
changes as they happen: temperatures, `gcode_state` (`PREPARE`, `RUNNING`,
`PAUSE`, `FINISH`, `FAILED`), `stg_cur` (the stage within the job),
`layer_num`, `mc_percent`, `mc_remaining_time`, and so on. Print HUD only
listens. It never sends a command that changes anything on the printer.

**The model: FTPS on port 990.** When a job starts, Print HUD looks for the
job's file on the printer's card: in the top folder, `cache/`, and `model/`.
It downloads the file with `curl`, unpacks the plate's G-code from the
`.gcode.3mf` with `bsdtar`, and reads the toolpaths, including the arcs Bambu
Studio writes. If the printer is still downloading the job itself, Print HUD
waits until it finishes. A fetch that fails is retried a few times. Downloaded
files are kept in `~/.cache/printhud/models/`.

**Drawing.** Each extruded move becomes a line in a Qt Quick 3D scene. On
large prints, short moves along curves are merged, so even a print with
millions of moves keeps turning smoothly. A small shader decides each line's
color from its height against the current layer.

**What it doesn't do.** It can't start, pause, or cancel prints. It doesn't
show the camera feed or the AMS. It doesn't slice.

## Troubleshooting

**"The printer refused the access code"**
The code is wrong or has changed. Read it off the printer's screen again
(Settings → WLAN / Network) and enter it with <kbd>S</kbd>. Watch for
look-alike characters.

**"Can't reach 192.168.x.x"**
The printer is off, asleep, or at a different address, or your computer is on
another network (guest Wi-Fi, a VPN). Check the IP on the printer's screen.
Running `ping <address>` from your computer is a quick test.

**Online, but nothing shows**
Check the serial number. The printer accepts the login with any serial, but
sends its reports only to the right one.

**"The file being printed isn't on the printer's card"**
Prints started from Bambu Handy, MakerWorld, or the cloud are sometimes
streamed without a copy on the card, and some printers have no card in. The
HUD still works, just without the model. Prints sent from Bambu Studio or
Orca Slicer on your network land on the card and show up. You can also open
the file yourself: `printhud file.gcode.3mf`.

**"Fetching the model needs curl and bsdtar"**
Install them: `sudo pacman -S curl libarchive`.

**The model is blank or black**
Print HUD needs a working GPU driver for Qt Quick 3D. Run it from a terminal
(`printhud`) and look for errors mentioning RHI, Vulkan, or OpenGL.

## Update or uninstall

To update, run the install line again. It builds the latest release.

To uninstall (your settings stay unless you add `--purge`):

```sh
curl -fsSL https://raw.githubusercontent.com/NostraJames/printhud/main/install.sh | bash -s -- --uninstall
```

### The watchdog (experimental)

While a print runs, Print HUD watches for signs it has gone wrong. An amber
bar means "keep an eye on this"; a red bar, and a desktop notification with the
last camera picture, means "go and look". The bar has **Pause** or **Resume**,
**Abort print** (it asks before stopping the job for good) and **Dismiss**.

A small chip at the bottom right always shows **Watchdog on** (green dot) or
**off** (red dot and outline) and, with its own dot, **Light on** (yellow) or
**off** (grey). The picture check needs the light on. Each
watchdog key (<kbd>P</kbd>, <kbd>X</kbd>, <kbd>C</kbd>, <kbd>L</kbd>,
<kbd>W</kbd>, <kbd>D</kbd>) shows a short message, such as "Pause sent" or
"Not possible right now" when there is nothing to pause. <kbd>T</kbd> fires a
test alert so you can see the bar and the notification.

### Looking from your phone (remote view)

If this computer is on [Tailscale](https://tailscale.com), Print HUD also
serves a small **view-only** web page with the camera picture, progress,
temperatures and the watchdog's state, in your Omarchy theme's colours. Open it
on any device signed in to the same tailnet. The link is in every alert
notification, and <kbd>U</kbd> copies it.

- It listens **only on the Tailscale address** (never the LAN or the internet),
  on port 8765 (`PRINTHUD_REMOTE_PORT` changes it), and every request needs the
  random token in the link, kept in `~/.config/printhud/remote.json` (readable
  by you only; delete the file to get a new link).
- It can only look: no pause, abort or light. The camera streams only while
  someone has the page open or a print is being watched.
- It works while Print HUD runs and the computer is awake. With `ufw`, allow it:
  `sudo ufw allow in on tailscale0 to any port 8765 proto tcp`.
- `PRINTHUD_NO_REMOTE=1` turns it off.

What it checks, all on your computer:

- the printer says the print failed, or reports an error code or a warning;
- no progress (layer or percent) for 15 minutes (amber) or 30 (red);
- the nozzle stuck well below its target temperature for a minute;
- **the camera picture changing far more than a growing print explains**,
  which is what spaghetti or a part knocked off the plate looks like. This is a
  simple comparison, not a trained model, so it can miss things and can be
  wrong; it needs the chamber light **on** (with it off the picture is black
  and the camera panel says so, press <kbd>L</kbd>). Treat it as a second pair
  of eyes, not a guarantee.

**Auto-pause:** a red alert for an error code, a cold nozzle or a big picture
change pauses the print by itself (resume with <kbd>P</kbd>). Stalls, warnings
and "failed" only alert. Set `PRINTHUD_NO_AUTOPAUSE=1` to turn it off.

The camera panel (<kbd>C</kbd>) shows the printer's own camera and the current
picture-change number, which helps you judge how far to trust it. Press
<kbd>T</kbd> to see what an alert looks like. Pause, resume, abort and the
light only ever act on the connected printer's current job, never in `--demo`.

## Privacy and security

- **Local only.** Print HUD talks to your printer on your own network (its
  reports over MQTT, its camera on port 6000) and to nothing else: no cloud, no accounts, no analytics.
- **Your access code** is the printer's password. Print HUD keeps it in
  `~/.config/printhud/printer.json`, readable only by you, and hands it to
  `curl` through a pipe, never on the command line where other programs could
  see it.
- **The printer's certificate** is signed by Bambu Lab's own authority for a
  name that isn't the printer's address, so it can't be checked the usual way.
  Print HUD encrypts the connection but doesn't verify that certificate.
  It only ever connects to the address you typed, on your own network.
- **The installer** is in this repository as [`install.sh`](install.sh). It only
  uses `sudo` for pacman and installs a tagged release, not unreleased code.

Found a security problem? Please open a
[private security advisory](https://github.com/NostraJames/printhud/security/advisories/new)
rather than a public issue.

## Development

```sh
bin/build    # configure and build into build/
bin/test     # build, then run the tests offscreen
```

| Path | What's in it |
| --- | --- |
| `src/main.cpp` | Startup, command line, hands the backend to QML |
| `src/backend.{h,cpp}` | The printer's state, settings, reconnecting, and the demo |
| `src/mqttclient.{h,cpp}` | The little of MQTT 3.1.1 the printer's broker needs, over TLS |
| `src/modelfetcher.{h,cpp}` | Finding and downloading the job's file, unpacking its G-code |
| `src/toolpath.{h,cpp}` | The G-code reader, and the demo print's G-code |
| `src/linegeometry.{h,cpp}` | Toolpaths and the floor grid as Qt Quick 3D line geometry |
| `src/shaders/` | The shader that fills the model up to the current layer |
| `src/Main.qml` | The window: 3D view, HUD, settings, shortcuts |
| `src/theme.*`, `src/translator.*` | Following Omarchy's theme and language |
| `src/i18n/` | Translations; `en.json` lists every string |
| `tests/` | Backend, parser, MQTT, catalogs, and the real window driven by keys |

The tests run under Qt's offscreen platform, where Qt Quick 3D can't draw, so
the 3D view itself is checked by eye. `PRINTHUD_DEMO_SECONDS=55 printhud --demo`
starts the demo halfway through a print.

Translations are welcome: copy `src/i18n/en.json` to `src/i18n/<code>.json`
(the code Omarchy uses for the language, like `de` or `pt-BR`), translate the
values, and add the file to `src/resources.qrc`.

Print HUD is a community project. It is not made by or affiliated with Bambu Lab.

## License

[MIT](LICENSE)
