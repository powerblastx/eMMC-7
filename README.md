eMMC 7 - a eMMC storage driver for Windows 7
===========================================================================
Install and boot Windows 7 x64 from the built-in eMMC storage of machines
that Windows 7 never supported. Windows 7 has no eMMC driver at all: Setup
shows no disks, and an image applied to the eMMC cannot boot (0x7B).
emmc7 is a from-scratch Storport driver for standard SD Host Controller
(SDHCI) eMMC controllers.

NOTE: Use at your own risk and keep a backup of important items, a bug can lose data.

Hardware Ids Included
===========================================================================
<img width="672" height="304" alt="image" src="https://github.com/user-attachments/assets/3c0c0f46-64bd-4b0d-a7d8-67fa7869371d" />

Check yours: Device Manager in Windows 8/10 > the SD / eMMC host controller > Details > Hardware Ids (PCI\VEN_8086&DEV_xxxx).
Not supported yet:
- eMMC controllers that Windows lists under ACPI instead of PCI (many Bay Trail / Cherry Trail tablets: ACPI\80860F14; AMD: ACPI\AMDI0040).

Requirements
===========================================================================
- Windows 7 x64
- Test signing: the driver is signed with a test certificate emmc7-test.cer). Windows 64-bit only loads it with test signing on, or
  after F8 > "Disable Driver Signature Enforcement" on every boot. The installer turns test signing on when it finds the boot configuration.
- A way to boot Windows 7 on your machine (for most Celerons/Pentiums: ReBIOS for a legacy boot layer on uefi class 3).
- A Windows 8/10/11 PE/Enviorment

Method 1 - Installer Script
===========================================================================
From Windows 8/10/11 PE/Enviorment Inside Command Prompt:
Make sure Windows 7 is on the eMMC (e.g. DISM /Apply-Image) or with an existing install:
  1. Go to this folder and run, with the letter PE gave the Windows 7 partition:
         `eMMC7-Installer.cmd C`
     It checks that it is Windows 7 x64. If not, it warns that this could break the system and asks you to press Enter to continue (or type N to cancel).
  2. Reboot and boot Windows 7 from the eMMC.

Other commands:
   `eMMC7-Installer.cmd D status`   show what is installed (changes nothing)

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

Status:  `eMMC7-Installer.cmd C status`


Uninstall
===========================================================================
From Windows PE, with the letter of the Windows partition:
  ` eMMC7-Uninstaller.cmd D`
It removes the emmc7 service, boot-disk table entry, driver package and emmc7.sys, puts Windows 7's sdbus.inf back.

Troubleshooting
===========================================================================
If Windows replaced emmc7 with its SD driver, From Windows PE run eMMC7-Installer.cmd D again - it repairs it.

Information
===========================================================================
emmc7.sys in this folder: 8-bit bus, 52 MHz High Speed, interrupt-driven (about 40-50 MB/s). If the eMMC will not start in that mode it falls back automatically to 4-bit 52 MHz, 4-bit 25 MHz, then 1-bit. 
extras\ holds test builds - copy one over Windows\System32\drivers\emmc7.sys:
   readwrite-slow    4-bit, 25 MHz (if the normal build gives disk errors)
   readwrite-polled  no interrupts (if the system hangs during disk activity)
   readonly          refuses all writes (safe first test of a new machine)

Issues and Limits
===========================================================================
- Experimental. Long-term data integrity has not been stress-tested yet.
- No HS200 / HS400 yet (max ~50 MB/s), eMMC write cache not used.
- Crash dumps and hibernation use a polled path that is untested. Avoid hibernation and sleep for now.
- Only the user data area of the eMMC (no boot partitions / RPMB).
- Hard power-offs while Windows is writing can damage files, as on any disk, and slow eMMC makes this more likely. Give it time before forcing off.

Windows Vista support will be added soon aswell as speed and stability improvements.
This driver was made with the assistance of Claude AI, I have only tested it on a Gemini Lake Controller. 
Thanks! PBX Software.
(emmc mmc windows 7 win 7)
<img width="1280" height="544" alt="image" src="https://github.com/user-attachments/assets/122bbf6f-7e59-45a5-bd82-79d2649d2e8b" />
