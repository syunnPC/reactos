# ReactOS MinWin

[syunnPC/reactos](https://github.com/syunnPC/reactos) is an experimental fork of
[ReactOS](https://github.com/reactos/reactos) that brings native NT, Win32,
POSIX, and Linux applications together on the ReactOS kernel.

The same kernel can start a native command shell, host a Win32 desktop, and
load Linux ELF executables. A Wayland application can appear in its own window
alongside Win32 applications and exchange clipboard data with them. The Linux
system call layer runs on NT, so this path needs no separate Linux kernel.

**This is alpha software.** Use a virtual machine or a dedicated test system.
Storage drivers and registry persistence can write to attached disks. Keep
important data off the test machine.

## Three ways to run MinWin

The [MinWin images](boot/minwin/) share a RAM disk boot path. Each image
starts a different interactive environment.

| Image | What starts | What you can explore |
| --- | --- | --- |
| **MinWin** | `ntinit` supervises the native shell, `ntsh`. | Inspect processes, object directories, registry keys, and Plug and Play devices without starting Win32. The native compositor can draw directly to the boot framebuffer. |
| **MinWin (Win32)** | `mwsess` hosts the shell in a graphical terminal and manages `mwsurf`. | Run native graphical clients and Wayland windows alongside Win32 programs without loading Explorer. |
| **Desktop** | Winlogon starts an interactive user session with Explorer. | Use the taskbar, Control Panel, user profiles, networking, desktop composition, and Remote Desktop services. |

All three profiles target **i386, AMD64, IA-64, and AArch64**.
Driver coverage, executable compatibility, and desktop features vary by
architecture. Linux applications and their shared libraries come from a
separately supplied Linux filesystem.

The [native shell](base/system/ntsh/) can show the device tree with
`pnp /tree`, list assigned interrupts and memory ranges with `pnp /resources`,
and filter devices by driver or problem status. Its [console](sdk/lib/ntcon/)
supports serial I/O, Unicode output, and keyboard layouts including Japanese JIS.

## How applications run

### ELF and Linux system calls

The [kernel ELF loader](ntoskrnl/mm/elf.c) creates image sections and maps
private load segments on demand. [NTDLL](dll/ntdll/ldr/ldrelf.c) prepares
the initial stack, auxiliary vector, and thread-local storage. Win32 callers
can also launch ELF images through `CreateProcess`.

The [Linux ABI layer](subsystems/linux/) implements a subset of Linux system
calls for processes and threads, signals, memory mappings, futexes, pipes,
pseudo-terminals, and sockets. It provides `epoll`, `eventfd`, `timerfd`,
`inotify`, and shared memory,
along with views of `/proc`, `/sys`, and `/dev`. Unix domain sockets support
descriptor passing, and IPv4 sockets use the ReactOS TCP/IP stack.

The [POSIX subsystem](subsystems/posix/) has its own session server and runtime
for programs linked against `psxrt`. It implements POSIX paths, symbolic links,
file descriptors, process creation, pthreads, signals, and terminal control.

### Native graphics and Wayland

[NT Surface](sdk/lib/ntsurface/) lets clients share pixel buffers with a
session manager and receive input, resize, and buffer release events.
[ntcomp](base/system/ntcomp/) composites those buffers on the framebuffer.
In a Win32 session, [mwsurf](boot/minwin/win32/surface.c) presents them in
desktop windows. A client such as [ntview](base/applications/ntview/) can
reconnect after the surface manager restarts and keep its image.

The Linux layer exposes DRM/KMS display devices, shared buffers, virtual
terminals, and evdev input. The two Weston launchers use these interfaces
in different ways.

- [lxdesktop](boot/minwin/win32/lxdesktop.sh) runs a complete Weston desktop
  using the hosted DRM backend and the Pixman renderer.
- [lxapp](boot/minwin/win32/lxapp.sh) runs individual applications through
  the [Weston shell module](subsystems/linux/weston/). The clipboard bridge
  transfers text, HTML, PNG images, and file lists between Wayland and Win32.

The launchers look for a Linux filesystem on mounted volumes or at
`LX_ROOTFS`. They expect a shell, BusyBox, Weston, and the client programs.
The current scripts use x86-64 Linux library paths. The presence of a launcher
alone does not establish compatibility with a particular application.

### Cross-architecture execution

The image loader can dispatch foreign PE and ELF binaries to
[nttcg](subsystems/emu/), an in-process translator that uses code adapted
from QEMU. It implements a subset of scalar instructions for i386, AMD64,
IA-64, and AArch64. The fork also includes [WoW64](dll/win32/wow64/) runtime
components for 32-bit Windows processes on 64-bit hosts. Instruction coverage
and guest API support limit which binaries can run.

## Desktop and sessions

- **Logon and elevation.** [Winlogon](base/system/winlogon/) and the desktop
  services manage interactive logon, per-user profiles, and user switching.
  Split access tokens, integrity levels, and [consent prompts](base/applications/consent/)
  on the secure desktop support elevation.
- **Window composition.** The [Desktop Window Manager](base/system/dwm/)
  composites redirected windows in software. Classic is the default theme.
  Display Properties can switch to Aero Glass with translucent frames and
  shadows. The graphics stack also includes ClearType text rendering.
- **Application graphics.** Optional [DirectComposition and WinRT components](dll/win32/dcomp/)
  implement visual trees, drawing surfaces, and dispatcher queues. These APIs
  cover part of the graphics stack used by WPF and WinUI applications.
- **Networking and remote sessions.** The desktop includes an Intel E1000
  driver, DHCP, DNS caching, and HTTPS support. [Terminal Services](base/services/termsrv/)
  manages separate graphical sessions and handles RDP display updates,
  keyboard and mouse input, and clipboard redirection.
- **Persistent state.** The desktop can retain registry hives, accounts, user
  profiles, and Linux home directories across RAM disk boots. With
  `/PERSIST` enabled, the [configuration manager](ntoskrnl/config/cmsysini.c)
  looks for a writable volume marked with a `ReactOS.persist` file at its
  root or the volume label `REACTOS_DATA`.

## Kernel, boot, and hardware

The [NT kernel](ntoskrnl/) supports nested job objects, multiple interactive
sessions, and [ALPC](ntoskrnl/lpc/) ports with handle transfer, shared views,
and completion lists. Multiprocessor changes cover processor startup,
interprocessor interrupts, and coordinated TLB invalidation.

| Architecture | Platform-specific work |
| --- | --- |
| [i386 and AMD64](hal/halx86/) | Local APIC timers, scheduling across SMT siblings, and PCI interrupt routing |
| [IA-64](hal/halia64/) | Processor startup through SAL firmware calls, SAPIC interrupt routing, and [PE image generation](sdk/tools/ia64pe/) |
| [AArch64](hal/halarm64/) | Hardware discovery through ACPI or a device tree, secondary processor startup through PSCI, and GICv2/GICv3 interrupts |

[FreeLoader](boot/freeldr/) provides UEFI boot paths and RAM disk loading.
The boot display can use the firmware logo and framebuffer. Driver work
includes [Intel Gen6 display modesetting](win32ss/drivers/miniport/intelg6/),
[NVMe storage](drivers/storage/port/nvme/), [exFAT](drivers/filesystems/exfat/),
and changes to PCI resource assignment and DMA mapping.

## Project and licenses

This fork builds on the work of the [ReactOS project](https://reactos.org/)
and its [contributors](CREDITS). See [COPYING](COPYING), [COPYING.LIB](COPYING.LIB),
and [NOTICE](NOTICE) for license terms and third-party attributions. Individual
components retain their own license notices.
