# SYMBiFACE II addon for Retro Virtual Machine 2.x

This addon emulates the SYMBiFACE II, the expansion board by Dr. Zed and Prodatron, in Retro Virtual Machine (RVM) 2.x. It works on the **CPC 464, 664 and 6128**, on **Windows and Linux**. Plus models and the GX4000 are not supported.

It works together with the [M4 Board addon](https://github.com/vaspervnp/RVM_M4_ADDON), the [1MB RAM expansion addon](https://github.com/vaspervnp/RVM_1MB_ADDON) and RVM's AMX mouse on the same machine.

## What it emulates

| Part | Ports | What it does |
|---|---|---|
| IDE | `&FD06`-`&FD0F` | Master and slave hard disks. Each is an image file on this PC. |
| Real time clock | `&FD14`, `&FD15` | A Dallas DS12885. It shows this PC's time, and the CPC can set it. Its 114 bytes of battery-backed RAM are kept. |
| PS/2 mouse | `&FD10` | Movement, three buttons and the wheel. |

Not emulated: the board's own 512K RAM and its 512K flash ROM. For extra RAM, use the 1MB RAM expansion addon.

### IDE

The IDE interface is an ATA task file:

| Port | Read | Write |
|---|---|---|
| `&FD08` | Data | Data |
| `&FD09` | Error | Features |
| `&FD0A` | Sector count | Sector count |
| `&FD0B`-`&FD0D` | LBA bits 0-23 (or sector, cylinder) | The same |
| `&FD0E` | Drive/head (bit 4 = slave, bit 6 = LBA) | The same |
| `&FD0F` | Status | Command |
| `&FD06` | Alternate status | Device control (bit 2 = reset) |

How the data and the images work:
- **Data.** The data register moves 16-bit words over the CPC's 8-bit bus: the low byte, then the high byte.
- **Commands.** The drives answer IDENTIFY, READ and WRITE SECTORS, READ and WRITE MULTIPLE, VERIFY, SEEK, INITIALIZE DEVICE PARAMETERS, SET FEATURES and the power commands. They take LBA and CHS addresses.
- **Image files.** An image is a raw disk image (`.img`). An `.hdf` file with an RS-IDE header also works, unless it stores half sectors. A read-only file makes a read-only drive.
- **New images.** The options panel creates images with an MBR and one FAT16 partition, from 128MB to 2GB. SymbOS can use them straight away.

### Real time clock

The clock shows this PC's local time. When the CPC sets the time, the addon keeps the difference to this PC's clock, so the time the CPC set keeps running. Binary and BCD, and 12 and 24 hour modes, all work. The clock's RAM and the time difference are saved with the machine.

### PS/2 mouse

Reading `&FD10` gives the mouse's movement, one byte at a time, until it returns 0:

| Byte | Meaning |
|---|---|
| `01xxxxxx` | X movement, signed (positive = right) |
| `10xxxxxx` | Y movement, signed (positive = up) |
| `110xxxxx` | Buttons: bit 0 left, bit 1 right, bit 2 middle |
| `111xxxxx` | Wheel, signed (positive = down) |
| `00000000` | No more data |

**Capture the mouse.** RVM passes the mouse to the CPC only while the mouse is captured: press **Alt+M** in the emulator window, and Alt+M again to release it.

**With an AMX mouse.** RVM sends mouse events to one mouse device. This addon also gets the events when the machine has RVM's AMX mouse, so programs for either mouse work.

## How the addon works

RVM 2.x has no official plugin API. It is built on LuaJIT, though, and loads each device listed in a machine file with `require(class)`. The addon has these parts:

| File | What it is |
|---|---|
| `lua/rvm/machine/amstradcpc/devices/misc/symbiface2.lua` | The RVM device: options panel, mouse events, saving, the add-device menu entry. |
| `.../misc/symbiface2/sf2.dll` (Windows) or `sf2.so` (Linux) | The emulation, built from `src/sf2.c`. |
| `lua/rvm/machine/amstradcpc/symbiface2/*.lua` | Wrapper machine classes, explained below. |

The native library chains RVM's own C hooks, the same way RVM's built-in devices and the other addons do. Each hook calls the previous one, so the devices work in either order. It hooks three things:
- **Z80 `IN` and `OUT`.** It answers the board's ports. Other ports go on to the next handler.
- **Reset.** A reset resets the IDE drives and the mouse.

**Mouse.** The Lua device wraps the machine's mouse methods, so it gets mouse events next to the AMX mouse.

**Wrapper classes.** RVM loads an addon at startup only if a machine in its list needs it. So a machine with the board is saved as `rvm.machine.amstradcpc.symbiface2.cpc6128` (or `cpc464`, `cpc664`, and the language versions). That module loads the addon, and the 1MB RAM expansion and M4 Board addons if they are installed, then returns RVM's stock class.

A machine file has only one class. This one also takes the place of the M4's and the 1MB expansion's wrapper classes when a machine has those devices too, and loads all of them.

**Saving.** The machine file keeps the image paths, the mouse switch, the clock's RAM and the clock's difference to this PC's time. The images themselves are written as the CPC writes, sector by sector.

## Install on Windows

**With the setup.** Close RVM and run `SF2-RVM-Setup-1.0.0.exe`. It finds RVM the same way the M4 setup does. It checks a running RVM, shortcuts, the folders in RVM's settings, common folders, and then local drives.

The task "Add an Amstrad CPC 6128 with a SYMBiFACE II" is checked by default:
- It creates `SYMBiFACE II\Amstrad CPC 6128 SYMBiFACE II.rvm` next to RVM and adds it to RVM's machine list.
- That makes **Expansions → SYMBiFACE II** show in the add-device menu of every CPC.
- It is skipped if RVM already lists a machine with the board.

**Uninstalling.** Use Windows' "Installed apps" (the entry is "SYMBiFACE II for Retro Virtual Machine"). Uninstall:
- Removes the machine that setup created. Its folder stays if it holds anything else, such as disk images.
- Takes the board out of every other machine, keeping a copy as `<name>.rvm.sf2bak`.
- Gives each changed machine the 1MB expansion's wrapper class if it still has the expansion, else the M4's if it still has an M4 Board, else its stock class.

Disk images are never deleted.

**Scripted installs:** `/VERYSILENT /CURRENTUSER /DIR="<RVM folder>"`. `/TASKS=""` skips the machine, and `/NORVMCHECK` skips the "close RVM" check.

**Building the setup:** `setup\build-setup.ps1` builds the DLL and runs Inno Setup (6 or 7). The result goes to `setup\Output\`.

**Without the setup.** `build.ps1` builds the DLL with MSVC and copies the addon into `G:\Amstrad\lua\...`. `-RvmDir` picks another RVM folder, and `-NoInstall` only builds.

## Install on Linux

Close RVM, unpack `symbiface2-rvm-linux-1.0.0.tar.gz`, and run the installer from its folder:

```
tar xzf symbiface2-rvm-linux-1.0.0.tar.gz
cd symbiface2-rvm-linux-1.0.0
./install.sh
```

The installer:
- **Finds RVM** the same way the M4 installer does.
- **Installs the addon** into `/usr/local/share/lua/5.1`, which Linux RVM searches. It asks for your `sudo` password for that.
- **Adds a machine.** It creates `~/SYMBiFACE II/Amstrad CPC 6128 SYMBiFACE II.rvm` and adds it to RVM's machine list. It's skipped if RVM already lists a machine with the board, and `--no-machine` skips it.

Options: `--machine-dir <folder>` and `--lua-dir <folder>`, as for the M4 installer.

**Uninstalling:**

```
/usr/local/share/lua/5.1/rvm/machine/amstradcpc/devices/misc/symbiface2/install.sh --uninstall
```

**Building it:** `linux/build-linux.sh` (needs gcc). It writes `dist/symbiface2-rvm-linux-<version>.tar.gz`.

## Add it to a machine

In RVM, open a CPC 464/664/6128 and open its devices. Then choose **Add Device → Expansions → SYMBiFACE II**.

Or add it to the machine file by hand:

```
devices : {
  {
    class : 'rvm.machine.amstradcpc.devices.misc.symbiface2',
    master : 'C:\\CPC\\symbos.img',
    slave : '',
    mouse : true
  }
}
```

- `master` and `slave` are image files. Leave them out for no drive.
- `mouse` turns the PS/2 mouse on or off. The default is on.

## Options panel

The hard disk icon on the right of the emulator toolbar opens the options:
- **IDE master and IDE slave.** "Open image..." inserts an image, "New image..." creates a FAT16 image of the chosen size and inserts it, and "Eject" removes it.
- **PS/2 mouse.** It turns the mouse on or off.

## Test

`test/harness.c` loads the library into a fake RVM machine and checks:
- The I/O and reset hook chains.
- The IDE drives: IDENTIFY, LBA and CHS reads and writes, multi-sector transfers, errors, software reset, master and slave.
- A new FAT16 image.
- The clock: the time, setting it, binary and 12 hour modes, and its RAM.
- The mouse: movement, buttons, the wheel, and long moves split into several reads.

Windows (builds the DLL and runs the harness):

```
.\build.ps1 -NoInstall -Test
```

Linux:

```
gcc -shared -fPIC -fvisibility=hidden -o sf2.so src/sf2.c
gcc -o harness test/harness.c -ldl
./harness ./sf2.so /tmp
```

In RVM (Linux, together with the M4 Board, the 1MB expansion and the AMX mouse) it was tested with a BASIC program loaded from the M4's SD card:
- It reads the clock and the drive status.
- It reads the MBR of a new image from the IDE master.
- It reads the mouse's movement, buttons and wheel while the AMX mouse also gets the events.

The options panel and the session after RVM restarts were also checked. SymbOS itself has not been tested with the addon yet.
