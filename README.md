<img width="525" height="134" alt="eMMCSevenLogo" src="https://github.com/user-attachments/assets/19f57c3a-185e-45d1-9e00-c88f6d79cf2e" />

An eMMC storage driver for Windows 7, Vista, and XP
===========================================================================
Install and boot Legacy Windows from the built-in eMMC storage of machines
that Legacy Windows never supported. Windows 7 and older has no eMMC driver at all: Setup
shows no disks, and an image applied to the eMMC cannot boot (0x7B).
emmc7 is a from-scratch Storport driver for standard SD Host Controller
(SDHCI) eMMC controllers.

NOTE: Use at your own risk and keep a backup of important items, issues can lose data.

Hardware Ids Included
===========================================================================
<img width="549" height="556" alt="image" src="https://github.com/user-attachments/assets/04aea75f-2a97-45b1-8fd8-c12fe7a08763" />


Check yours: Device Manager in Windows 8/10 > the SD / eMMC host controller > Details > Hardware Ids (PCI\VEN_8086&DEV_xxxx).
Not supported yet:
- eMMC controllers that Windows lists under ACPI instead of PCI (many Bay Trail / Cherry Trail tablets: ACPI\80860F14; AMD: ACPI\AMDI0040).

Requirements
===========================================================================
- Windows 7, Vista, or XP
- Test signing: the driver is signed with a test certificate emmc7-test.cer). Windows 64-bit only loads it with test signing on, or
  after F8 > "Disable Driver Signature Enforcement" on every boot. The installer turns test signing on when it finds the boot configuration.
- A way to boot Windows on your machine
- A Windows PE/Enviorment

Method 1 - Installer Script
===========================================================================
From Windows PE/Enviorment Inside Command Prompt:
Make sure Windows is on the eMMC (e.g. DISM /Apply-Image) or with an existing install:
  1. Go to this folder and run, with the letter PE gave the Windows partition:
         `Update-eMMC7.cmd C`
  2. Reboot and boot Windows from the eMMC.

Other commands:
   `Update-emmc7.cmd C status`   show what is installed (changes nothing)

What the installer does:
   - copies emmc7.sys to Windows\System32\drivers
   - adds the driver package (DISM /Add-Driver) so Plug and Play keeps emmc7 on the eMMC controller after the first boot
   - registers emmc7 as a boot-start driver and points the eMMC controller at it in the boot-disk table (all control sets)
   - removes old eMMC controller entries so Windows re-detects it cleanly
   - disables Windows 7's own SD host driver (sdbus.inf renamed to sdbus.inf.disabled). Windows prefers it because it is Microsoft-signed, but it cannot handle eMMC: if it takes over, Windows 7 fails to boot with STOP 0x7B after "Setup is installing devices".
   - turns test signing on in D:\Boot\BCD (if present)


Method 2 - DISM (Replace C: (Drive) and D: (Wim Source) with actual drive letter)
===========================================================================
Add the driver to an offline Windows 7 or to install.wim / boot.wim.

Already Installed Windows 7:
   `dism /Image:C:\ /Add-Driver /Driver:<this folder>\emmc7.inf /ForceUnsigned
   ren C:\Windows\inf\sdbus.inf sdbus.inf.disabled
   ren C:\Windows\inf\sdbus.PNF sdbus.PNF.disabled
   bcdedit /store C:\Boot\BCD /set {default} testsigning on`

Install media (so the Setup can see the eMMC) - for boot.wim index 1 and 2, and
your install.wim edition:
   `mkdir c:\mnt
   dism /Mount-Wim /WimFile:D:\sources\boot.wim /Index:2 /MountDir:C:\mnt
   dism /Image:C:\mnt /Add-Driver /Driver:<this folder>\emmc7.inf /ForceUnsigned
   ren C:\mnt\Windows\inf\sdbus.inf sdbus.inf.disabled
   dism /Unmount-Wim /MountDir:C:\mnt /Commit
   bcdedit /store D:\boot\bcd /set {default} testsigning on`
(ignore an error for sdbus.PNF if that file does not exist)

Status:  `Update-eMMC7.cmd C status`


Uninstall
===========================================================================
From Windows PE, with the letter of the Windows partition:
  ` Update-eMMC7.cmd C restore`
It removes the emmc7 service, boot-disk table entry, driver package and emmc7.sys, puts Windows 7's sdbus.inf back.

Troubleshooting
===========================================================================
If Windows replaced emmc7 with its SD driver, From Windows PE run Update-emmc7.cmd C again - it repairs it.

Information
===========================================================================
emmc7.sys in this folder:   
  1. **HS200** - 8-bit, 200 MHz, with tuning (about 200 MB/s on the bus)
  2. **DDR52** - 8-bit, 52 MHz on both clock edges (about 104 MB/s)
  3. **HS52** - the v0.2 mode, then the slower fallbacks as before
   readwrite-slow    4-bit, 25 MHz (if the normal build gives disk errors)
   readwrite-polled  no interrupts (if the system hangs during disk activity)
   readonly          refuses all writes (safe first test of a new machine)

Issues and Limits
===========================================================================
- Experimental. Long-term data integrity has not been stress-tested yet.
- Crash dumps and hibernation use a polled path that is untested. Use hibernation and sleep with caution.
- Only the user data area of the eMMC (no boot partitions / RPMB).
- Hard power-offs while Windows is writing can damage files, as on any disk.


This driver was made with the Assistance of Claude AI, not guaranteed to work on all configurations.

Thanks! PBX Software.


<img width="320" height="136" alt="image" src="https://github.com/user-attachments/assets/122bbf6f-7e59-45a5-bd82-79d2649d2e8b" />


(emmc mmc windows 7 win 7 vista xp)
