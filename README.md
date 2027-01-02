# PS5 App Dumper

**PS5 App Dumper**

A small utility to dump PS5 application files from the console's `pfsmnt` to a USB drive, to the console's own storage, or **over the network to a shared folder (SMB)** on a PC or NAS. This project builds into an ELF payload that runs on the PS5.

Since v1.11 the payload also serves a **web interface**. Start it once, then drive the dump from your phone or PC: pick the running title, pick the drive, change the settings and watch the progress live. The game keeps running the whole time.

---

## Important note

Dumps go to a USB drive, to the console's own storage, or over the network to a **shared folder (SMB)** on a PC or NAS - see *Network shares* below. Without the web interface (`enable_webui = 0`) only a USB drive is used.

---

## Web interface

![Web UI](docs/webui.png)

1. Plug in a USB drive, unless you dump to the console or a network share, and start the payload (see *Usage* below). A notification shows the address, for example `http://192.168.1.42:8081`.
2. Open that address in any browser on the same network — a phone or PC works well, or the console's own browser.
3. Press **Start** on a title, or launch the game on the console yourself. The game that is up appears as a card at the top of the list.
4. Once it shows up under **Running**, choose the destination and press **Start dump**. Network shares are added once under *Menu > Settings > Network shares*.

The page shows every mounted title with its name, icon and version, the size of the selected title against the free space on each drive, the live transfer rate with an ETA, and the full log output. Settings changed in the page are written straight to `config.ini`.

**Starting titles:** the list shows what is installed on the console, internal and external drives alike, with the running game on top. Press **Start** and the payload launches the title, waits for it to mount and selects it for you. A PS5 runs one game at a time, so starting a title closes the running one — the button asks first.

Not every title starts this way. A title that the console itself refuses to launch from the home screen will not start from here either, and the page says so. If the console does not expose the launch service at all, the tab still lists the titles but without Start buttons.

**Disc or package:** every title carries a **DISC** or **PKG** badge, and **DISC OUT** marks a disc game whose disc is not in the drive. With the disc out the payload goes by what it has seen before (kept in `disc_titles.txt` next to `config.ini`) and by the disc-copy bitmap an install from disc leaves behind — a guess, which the queue lets you correct.

**Queue:** press **+ Queue** on several installed titles (up to 64) to dump them in one go. The queue card on the right orders them, and **Start queue** hands the list to the console: each title is started — which closes the one before it — and once it shows up as the running title it gets the *load time* to finish loading (`queue_delay`, 30 seconds by default) before it is dumped. A title that does not come up, does not fit on the drive or fails to dump is marked and the queue moves on. **Stop queue** aborts the current dump and skips the rest; the button next to it leaves only the title at hand and lets the queue carry on with the next one - **Skip this title** while it waits for a disc, the launch or the load time, **Stop this dump** once it is dumping, which asks first because the files written so far stay behind incomplete.

Several disc games can share a queue. When the next title is a disc game and its disc is not in the drive, the queue holds — for as long as it takes, with a reminder on the console every two minutes — and carries on a few seconds after the disc is in. Every queued title has a settings button: decrypt, FSELF, backport target and the PS4 split mode can differ from title to title, and a title with settings of its own is marked **CUSTOM**. Each dump writes the settings it ran with into the log.

Click the DISC/PKG badge of a queued title to correct it before starting. The queue runs on the console, so the browser can be closed in the meantime.

Before a dump starts, single or queued, its size is compared with the free space on the drive; a dump that would not fit is refused instead of filling the drive.

**Already dumped:** a title with a finished dump anywhere the *Dumps* page looks carries a **DUMPED** badge, one with only a dump that was cut short **UNFINISHED**; hover it for the folder.

**Installing:** a title the console is still downloading shows **INSTALLING nn%** and cannot be dumped yet - a dump would have holes. Below 100 % for good is normal: the console only fetches the PlayGo chunks it wants (its languages and region), and such a title shows how many and is dumped as it is. Files of chunks that were never fetched are left out, as reading them can hang the console; for a PS4 game its update is looked at as well. When it cannot be told which files those are, 14.xx refuses the dump. Whether an install is still running is told by the install bitmap changing; the shell's PlayGo status is only trusted for which chunks are wanted, since it is not always updated after an install.

**DLC:** every title shows how many DLC it has: those installed, and with *Unlock-only DLC* on **Licensed** also those you own that only unlock something, installed or not. Hover the badge for their names. Most of them only unlock content that is in the game already - the console never mounts those, so there are no files to dump, and they keep working for a dump started on the same console. For other consoles they become small packages, see *DLC that only unlock something*. DLC with content of their own are mounted while the game uses them - some only in a certain part of it - and are dumped with it, each as a folder of its own next to the game's (`dump_dlc`, on by default). **Dump DLC** on the running game's card dumps them alone, next to a dump made before: with one it starts at once, with several (or one that is dumped already) a list on the card picks which; a picked DLC that is there already is replaced. The list has one entry for all DLC that only unlock something.

**DLC that only unlock something** get a small package to install each when the console lists them as owned (*Unlock-only DLC* on **Licensed**, the default; **None** makes no such packages), also when the game is dumped as a folder: they go to `[Game]-[CUSA01234]/DLC/<content id>.pkg` next to the dump. For that the console's licence database is read, never changed; choose **None** if it causes trouble on your firmware. An installed DLC whose package is empty gets one as well: the game never mounts those. These packages are new and not tested in a game yet. They are made on the console and then copied, so a network share works as destination of a folder dump.

**DLC keys:** a DLC can have an *entitlement key* that the game asks for, and then a package without the right one installs but unlocks nothing. Only the console has it, in the licence of whoever owns the DLC, so **save the keys before a factory reset**: start the game, wait for its title screen and press **Save DLC keys**. They go to `DLC-keys/<title id>.txt` on the destination drive. On 14.10 every dump with DLC does the same, and puts the keys into the packages it makes; on other firmwares that is off until it is proven there (*Read DLC keys*), and a dump uses the keys saved before. A DLC that is not installed and that Sony does not list as unlock-only is packed too when its key is known and its size says that it is empty; the log tells so, as only the size does. A PS5 DLC without files whose key is not known gets no package, with a warning in the log. A key of all zeros is used as the console tells it, and the log says so.

A DLC package that is not Sony's **hides the real key**, even after it was deleted, so save a game's keys before you install one. The dumper says when that is the case and does not take such a key for the real one. Most PS4 games never ask for a key; a PS4 DLC without files whose key is not known gets its package all the same, with a warning.

**Packages (fPKG):** with *PS4 output* or *PS5 output* set to **fPKG** a game is dumped straight into a package to install, instead of a folder. The package is written while the game runs, without an uncompressed copy, so it takes about the space of the installed game. The game is closed for decrypting, then the executables are added and the package is checked. What comes with it:

    [Game]-[CUSA01234]/
        [Game]-[CUSA01234].pkg
        Updates/[Game]-[CUSA01234]-[v01.01].pkg
        DLC/UP0000-CUSA01234_00-SOMEDLC000000000.pkg

A game with neither is just the `.pkg`. Good to know:

* **Updates:** a PS4 update is merged into the game's package, or one of its own with *PS4 update* on **Separate**. That one only goes over the game package from the same dump, so keep the two together. A PS5 update is always merged: the console does not keep it apart.
* **DLC** become packages too. One that cannot be packed, with an encrypted executable for example, is dumped as a folder.
* **DLC with files that are not mounted** are left out, with a warning that names them: some games mount one only in the part that uses it. Open that part, then use **Dump DLC**. Owned DLC that are not installed are named in the log.
* It needs *Decrypt executables*, always signs them as FSELF, and cannot write to a network share.
* A PS4 game that is only partly installed is refused. For a PS5 game the missing files are left out, and it may still list languages it has no files for.
* Interrupted while decrypting? Start the game and the dump again, and it goes on from there.
* The packages install on a console with kstuff loaded. **Tested on 14.10 only**, with PS4 and PS5 games. On 14.42 a PS5 game's eboot.bin stays encrypted, so there is no package of one. Keep the original until the package has proven itself.

**When the payload is not running:** the PS5 browser keeps a copy of the page (HTML5 application cache), so the home-screen shortcut opens it even then. The page says that the dumper is not running and reconnects by itself once it is. If Payload Manager (pldmgr) is running on the console and has a ps5-app-dumper ELF in its payload list (any file name starting with `ps5-app-dumper`), the page offers a button that asks it to start the dumper. Nothing depends on this: without pldmgr the button simply is not there. After updating the payload the cached page refreshes itself on the next visit.

**Keeping it in Payload Manager:** a payload sent over the network is gone after a reboot. Under *Menu > Settings* the page can store the running version in pldmgr as `ps5-app-dumper_v<version>.elf`; pldmgr reads the version it shows from that file name. The build embeds a copy of the ELF for this, which is why it is built in two stages.

**Rest mode:** the payload survives it. The console switches its network off when it goes to rest, and takes the USB drives with it; the web UI waits, listens on the same port again once the network is back and says so with a notification, and the settings return to the drive when it is mounted again. Do not send the console to rest while a dump to a USB drive is running: the drive goes away under it.

**Port:** the first port tried is `8081`, because the homebrew launcher normally holds `8080`. If it is busy the payload walks up to nine ports further and announces the one it settled on. Set `web_port` in `config.ini` to pick another.

**Home-screen shortcut:** open **Menu > Settings** and press **Install** next to *Home-screen shortcut* to put an "App Dumper" tile on the console's home screen. The tile opens the web interface in the console's browser. It is a shortcut only: it does **not** start the payload, so load the payload first as usual. The tile remembers the port the web interface was using when it was installed; if that changes, press **Reinstall**. Installing is refused while a dump or a queue is running. To remove the tile, delete it from the home screen like any other title.

**Turning it off:** set `enable_webui = 0` to go back to the old behaviour (dump the running title immediately and exit). With `auto_start = 1` the payload dumps the running title right at launch *and* serves the web interface, so the dump can be watched or stopped and the switch can be turned off again.

**Access code:** anyone on your network can open the page and look, but a phone or PC has to enter a six-digit code once before it may start, stop or delete anything. The console shows the code in the notification it sends at start; the dialog that asks for it can put it on the TV again, and a device that is already in finds it under *Menu > Settings*. The console's own browser never needs it. The code is kept in `config.ini` (`access_code`, next to the `access_token` devices hold afterwards) — delete both lines to lock every device out and get a new code, or switch *Ask other devices for a code* off under *Menu > Settings* to do without (`require_code = 0`). That switch only works in the console's own browser, so a phone that got in cannot leave the door open.

> The code keeps other people's devices from *changing* things. It does not hide anything: the title list, the log and folder names on your drives are readable by anyone who can reach the console, and the connection is plain HTTP. Use it on a network you trust, and shut the payload down from the footer link when you are done.

---

## Requirements

* PS5 Payload SDK by John Tornblom (required). Download and install the SDK and make it available at build time (example: `/opt/ps5-payload-sdk`).

  * Repository: [https://github.com/ps5-payload-dev/pacbrew-repo](https://github.com/ps5-payload-dev/pacbrew-repo)

* A PS5 able to run payloads (Jailbroken 1.00 - 13.60). From 14.00 on, decrypting the usual way crashes the console. **14.00 - 14.40** have a method of their own (experimental: worked for PS5 and PS4 games on **14.00** and **14.10**, and for one PS5 game on **14.40**; the others are **untested** and may crash): it closes the game after the copy, and says when the PS5 has to be restarted. On **14.42** it works for PS4 games and for the modules (prx, sprx) of PS5 games; the **eboot.bin of a PS5 game stays encrypted** there, as loading it crashes the console, so such a dump is INCOMPLETE. On anything newer, files are copied but **executables stay encrypted**.

  * The web interface and what came with it - starting titles, the home-screen shortcut, replacing a running copy - have been tested on firmware **5.10** and **12.00**. They go through system services that differ between firmwares, so other versions may behave differently; the dump itself does not depend on them.

* Somewhere to dump to: a USB drive formatted and mounted on the PS5, enough room on the console, or a shared folder on the network.

* To build it: `libsmb2` for the SDK, from pacbrew-repo.

* **elfldr.elf** — all delivery methods require `elfldr.elf` running on the PS5 to accept and execute incoming payloads. Download: [https://github.com/ps5-payload-dev/elfldr/releases/tag/v0.21](https://github.com/ps5-payload-dev/elfldr/releases/tag/v0.21). On 14.xx use [v0.28](https://github.com/ps5-payload-dev/elfldr/releases/tag/v0.28) or newer.

---

## Checking a copied dump
Every dump gets a list of SHA-256 checksums next to its folder, `<folder>.sha256`, worked out from the game while it is copied. Copy it along with the dump, then check the copy on a computer with Python 3:

    python3 tools/verify-dumps/verify-dumps.py FOLDER_WITH_DUMPS

It reports files that are different, missing, still encrypted or could not be copied, and changes nothing. The dumper itself calls a dump with such files **INCOMPLETE**. On 14.00 - 14.42, when all files were copied and only executables are still encrypted, starting the dump again resumes it: just those are decrypted. The eboot.bin of a PS5 game on 14.42 is the exception: it cannot be decrypted there, so a dump that lacks only that is not resumed, and the queue skips it. A dump that was cut short while copying is removed and done again; anything else is only replaced after asking, and the queue skips it. An executable the log says **cannot be checked** is decrypted, but its original had debug data that games do not include, so the SHA-256 in its header can never match; that is no sign of a fault. **Not verified** means it does not match for no known reason. Dumps made without a list only get a quick check; `--make` writes a list from the files as they are, to check later copies against.

## Building

1. Download and install the required PS5 Payload SDK. Note its path (we'll use `/opt/ps5-payload-sdk` as an example).

2. Point the project at the SDK by exporting the environment variable or editing the `Makefile`:

```bash
export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
```

3. Build from the repository root:

```bash
make
```

You should get an ELF binary such as `ps5-app-dumper.elf`.

The web console stands on **webhb**, the web-homebrew core that grew in this repository and is a project of its own now. It is not copied in here: `webhb.lock` pins a release (version, download URL, sha256), and the first `make` installs exactly that archive into `ext/webhb/` (`tools/get-webhb.sh`). With a webhb checkout next to this repository (`../webhb`) and nothing installed, the checkout is used instead; `make WEBHB_DIR=<path>` points anywhere else, `WEBHB_TARBALL=<file> tools/get-webhb.sh` installs from a local archive.

---

### Working on it without a console

`harness/` builds the web server, the dump job, the queue and the dump store for the host and runs them against a pretend console: `make -C harness run`, then open `http://127.0.0.1:8099/`. It needs no SDK. `make -C harness snapshot` records every route's answer and `make -C harness styles` the computed style of every element in every view - two ways to show that a change which was not meant to be seen cannot be seen. See `harness/README.md` for what it can and cannot show.

## Usage

A USB drive is only needed when you dump to one, and always in headless mode. With the web interface the game can be started after the payload; in headless mode (`enable_webui = 0`) the game has to be **running already** when the payload launches.

### Method 1 — Homebrew launcher + webserv

1. **Copy `ps5-app-dumper` folder** to:

   * `/data/homebrew/`
   * `/mnt/usb#/homebrew/` *(replace `#` with your USB number, e.g., `usb0`, `usb1`, etc.)*
   * `/mnt/ext#/homebrew/` *(replace `#` with your EXT number, e.g., `ext0`, `ext1`, etc.)*

2. **Included Payload Files:**

   * `ps5-app-dumper.elf`
   * `homebrew.js`

3. Open the Homebrew Launcher with webserv loaded. You will see **PS5 App Dumper** listed. Select it — the payload starts in the background and shows the address of its web interface as a notification.

**Downloads:**

* Homebrew launcher: [https://github.com/ps5-payload-dev/websrv/releases/tag/v0.24](https://github.com/ps5-payload-dev/websrv/releases/tag/v0.24)
* webserv: [https://github.com/ps5-payload-dev/websrv/releases/tag/v0.26.1](https://github.com/ps5-payload-dev/websrv/releases/tag/v0.26.1)

### Method 2 — Send payload with Netcat GUI (Modded Warfare)

1. On your PC, run the Netcat GUI (Modded Warfare) to prepare to send the payload.

2. If you dump to a USB drive, make sure it is plugged into the console.

3. Use the Netcat GUI to send the `ps5-app-dumper.elf` payload to the PS5. The payload starts its web interface and reports the address as a notification; open it in a browser to run the dump.

**Downloads:**

* Netcat Gui 1.3: [https://www.sendspace.com/file/v765gd](https://www.sendspace.com/file/v765gd)

### Method 3 — Send payload with socat

1. Put `ps5-app-dumper.elf` in the folder where you'll run `socat` from.

2. Run the following command on your PC with cmd (replace `<ip>` with the PS5 IP address):

```bash
socat -t 99999999 - TCP:<ip>:9021 < ps5-app-dumper.elf
```

3. The payload will be sent to the PS5 and its log output appears in the socat status window. Open the announced address in a browser to run the dump.

**Download (socat for Windows)**: [https://github.com/tech128/socat-1.7.3.0-windows](https://github.com/tech128/socat-1.7.3.0-windows)

---

## Configuration

`config.ini` lives in `homebrew/ps5-app-dumper/`, together with the list of known disc titles and `logs/` (a general `dumper.log` plus one log per dump) - on a USB drive, or on the console itself under `/data`. **A drive that carries a `config.ini` wins**: it travels with the stick and can be edited on a PC. Without such a drive the console's copy is used, so settings and the access code survive without anything plugged in; *Menu > Settings > Copy to console* puts the drive's settings there as well. The file is rewritten whenever a setting is changed in the web interface. Files that older versions kept in `<drive>/ps5-app-dumper/` or `<drive>/homebrew/` are moved over automatically.

**Where dumps go:** to the selected destination - a USB drive, a network share, *M.2 Storage* (`/mnt/ext1`, when an M.2 drive is installed), or *Console storage* (`/data`) when you choose it; the M.2 drive is only picked automatically when there is neither a USB drive nor a share, console storage is never picked automatically while a drive is there, and always keeps 10 GB free (unless `check_free_space = 0` is set in `config.ini`, which starts dumps that do not fit). Each kind of destination remembers a dump folder of its own (`dump_subdir` for drives and network shares, `dump_subdir_console`, both chosen with *Browse*); a new install defaults to `homebrew/ps5-app-dumper/dumps` on both, an existing `config.ini` keeps what it says. Browsing the console's folders needs the access code, browsing a stick does not. Dumps still go to `<drive>/homebrew/` unless `dump_subdir` says otherwise.

**Network shares:** *Menu > Settings > Network shares* takes up to eight SMB shares, named `/mnt/smb` and `/mnt/smb0` to `/mnt/smb6`. Enter the address as `\\192.168.1.10\Games` (a folder below the share may follow), a user (`DOMAIN\name` works too, empty for a guest) and the password; *Test* writes, reads and deletes a small file. A connected share shows up under *Destination*. Good to know:

* **Only this dumper sees the shares.** The PS5's kernel has no network file system, so other homebrew, FTP servers and games find nothing under `/mnt/smb`.
* SMB 2 and 3 only, not SMB 1.
* When the connection breaks during a dump, it is tried again for about a minute and the copy goes on where it was. After that the dump stops and counts as incomplete.
* The passwords are stored readable in `/data/homebrew/ps5-app-dumper/smb.ini` on the console. A user made just for this is the safer choice.
* A share is never picked for *Dump right at launch* while a USB drive is there, but it comes before the console's storage.

### The dumps you have

*Menu > Dumps* lists every dump the payload can find - on each drive and on the console, in the configured folders or anywhere else within a few levels of the root - with its size and state. On a network share it only looks in `homebrew` and the configured dump folder. **Move** takes one to another folder: within a drive at once, between drives, network shares and the console by copying it, comparing the size, and only then removing the original; a stop or an incomplete copy removes the copy instead and leaves the dump where it was. Nothing else runs meanwhile. Dumps on the console are only listed for devices that have entered the access code.

The list can be shown as cards with each dump's own picture, or as a plain list; tapping a dump's path copies it. **Rename** gives every game dump the plain name (`PPSA01325-app0`) or the one with the game's title behind it (`PPSA01325-app0_ASTRO's_PLAYROOM`, what `folder_titles` does for new dumps); DLC keep their names, and a dump ShadowMount runs a game from is left alone. **Delete** removes a dump for good after a dialog that names it, its folder and its size; like Move it only ever touches a folder that is a dump (our info file next to it, or `sce_sys` / `eboot.bin` inside), never while something is running, and never a folder a game is being played from.

> ShadowMount looks for games on its scan paths (`homebrew` among them, searched in depth) and redirects an installed title to a dump it finds there - the title then shows **MOUNT**, runs from the dump instead of its package, and cannot be dumped again. Moving the dump out of its reach is the way out; the payload then removes the link that points at the old place. While ShadowMount is running it links whatever it still finds anew, so the Dumps page says when it is and offers **Stop ShadowMount** (two presses). That only ends the process - start it again the way you usually do.

### Existing and unfinished dumps

Every dump leaves a small `<folder>.dump-info.json` next to its folder: the title, the settings it was made with, and whether it was finished. With that the payload never mixes two dumps in one folder:

* a dump that was **cut short** is removed before its title is dumped again, and is listed under *Unfinished dumps* in the destination panel, where it can be deleted;
* a **finished** dump is only replaced when you confirm it - the start button asks. A queue runs unattended, so it is told up front: *Existing dumps* in the queue card is **Skip** (the default) or **Replace**, the queued titles that are on the drive already carry a **DUMPED** badge, and starting a queue that replaces dumps asks for confirmation once. `auto_start` always leaves such a title alone;
* a folder **without** an info file - an older dump, or something else - counts as finished and is never deleted unasked.

| Key | Default | Meaning |
| --- | --- | --- |
| `enable_webui` | `1` | Serve the web interface instead of dumping right away |
| `auto_start` | `0` | Dump the running title right at launch; the web UI comes up as well |
| `web_port` | `8081` | First TCP port tried for the web interface |
| `dump_subdir` | `homebrew/ps5-app-dumper/dumps` | Folder below a drive or network share that receives the dump |
| `dump_subdir_console` | `homebrew/ps5-app-dumper/dumps` | The same below `/data`, when dumping to the console itself |
| `queue_delay` | `30` | Seconds a queued title gets to load before its dump starts, 5-600 |
| `dlc_keys` | `2` | Whether a dump reads the keys of the game's DLC: `2` only on 14.10, where it is proven, `1` on any firmware, `0` never. *Save DLC keys* works either way |
| `mount_dlc` | `0` | **Experimental.** Mount installed DLC with files that the game has not mounted, dump them and unmount them, one at a time. Worked for both DLC of Kingdom Hearts 1.5+2.5 on 14.10. The game crashed once around closing it afterwards (CE-108255-1), and not again in five tries to repeat that, a full dump among them. Tried with that one game only: save first, and close the game before you play on |
| `dlc_titles` | `0` | Name DLC packages by their title, `[Armor Midgar Bangle Mk. II]-[PPSA08666].pkg`, instead of their content id. Where two DLC have the same title, one has its label behind the name. Packages named either way are recognised |
| `folder_titles` | `1` | Put the game's title behind its dump folders' names, `PPSA01325-app0_ASTRO's_PLAYROOM`; spaces become `_`, characters a file system may refuse are left out. Dumps named either way are recognised |
| `enable_decrypter` | `1` | Decrypt SELF/SPRX files while dumping |
| `enable_elf2fself` | `0` | Re-sign decrypted executables as FSELF |
| `enable_backport` | `0` | Patch SDK versions down — advanced, may break the dump |
| `ps4_fpkg` | `0` | PS4 games become a package to install instead of a folder; `split` and `enable_elf2fself` do not apply then |
| `ps4_update_apart` | `0` | With `ps4_fpkg`: the update is a package of its own instead of merged |
| `ps5_fpkg` | `0` | PS5 games become a package to install, the update always merged; `enable_elf2fself` does not apply then |
| `dump_dlc` | `1` | Dump the DLC mounted with a title along with it |
| `unlock_dlc` | `1` | With packages as output and `dump_dlc`: also make packages of owned DLC that hold no files. `0` leaves the console's licence database alone |
| `ps4_backport_level` | `4` | PS4 SDK target, 1-6 |
| `ps5_backport_level` | `1` | PS5 SDK target, 1-10 |
| `enable_logging` | `1` | Write `logs/dumper.log` and one log per dump in the data folder |
| `split` | `3` | PS4 layout: 0 game and update merged into one folder, 1 game only, 2 update only, 3 both, each in a folder of its own |
| `require_code` | `1` | Other devices need the code from the TV before they may change anything; can only be switched in the console's own browser |
| `access_code`, `access_token` | made up | The six-digit code and what a device keeps after entering it. Delete both lines to lock every device out again and get a new code |

The web UI writes the file; hand edits are picked up on the next start, and a value out of range is pulled into it rather than refused.

---

## Contributing

Contributions are welcome. When opening issues or PRs, please include:

* Steps to reproduce the issue.
* Build logs and console output.
* The PS5 firmware version used during testing and any relevant SDK info.

---

## Builds for testers

A build that should not travel: copy `test-build.mk.example` to
`test-build.mk`, fill in the last day, the firmware and the console ids, and
run `make test-build`. The ELF lands in `dist/` under a name that says what it
is, and on any other console or day it ends with a toast (webhb's
`webhb/testgate.c`). A tester learns their console id from `test-probe.elf`
or from the toast of a build that let them in.

## Credits / Links

* Project reference (This Project is base off pfsmnt): [https://github.com/logic-68/pfsmnt-dumper](https://github.com/logic-68/pfsmnt-dumper)
* Project repository: [https://github.com/EchoStretch/ps5-app-dumper](https://github.com/EchoStretch/ps5-app-dumper)
* PS5 Payload SDK (John Tornblom / pacbrew-repo): [https://github.com/ps5-payload-dev/pacbrew-repo](https://github.com/ps5-payload-dev/pacbrew-repo)
* PS5-SELF-Pager ( By Idlesauce): [https://github.com/idlesauce/ps5-self-pager](https://github.com/idlesauce/ps5-self-pager)
* 14.10 decryption, copy checksums and the dump checker: zefie, written with Claude
* fPKG writer: PS5 Dump Forge, GPL-3.0-or-later (By quer3q, with changes by zefie): [https://github.com/quer3q/ps5-dump-forge](https://github.com/quer3q/ps5-dump-forge)
* ps5-entitlement-dumper, how a DLC's key is asked for, GPL-3.0 (By MangoScango): [https://github.com/MangoScango/ps5-entitlement-dumper](https://github.com/MangoScango/ps5-entitlement-dumper)
* PS5 HW Probe ( By alexmi256): [https://github.com/alexmi256/ps5-hw-probe](https://github.com/alexmi256/ps5-hw-probe)
* galberik-userland ( By mja00): [https://github.com/mja00/galberik-userland](https://github.com/mja00/galberik-userland)
* PS4-App-Dumper ( By Alazif @ Scene-Collective): [https://github.com/Scene-Collective/ps4-app-dumper](https://github.com/Scene-Collective/ps4-app-dumper)
---
