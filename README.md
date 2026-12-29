# Hijri calendar for the Windows 11 taskbar

Windows 11 can show an additional calendar in the taskbar's calendar, but only
offers Chinese ones. This adds **Hijri (Umm al-Qura)** to that list.

- Shows the Hijri day under each date, and today's full Hijri date at the top.
- Highlights occasions such as Ramadan and Eid.
- Follows your Windows display language, including Arabic.

| | Before | After |
|:---:|:---:|:---:|
| **English** | <img src="images/before.png" width="288" alt="The Windows calendar without Hijri dates"> | <img src="images/after.png" width="288" alt="The Windows calendar with Hijri dates under each day and at the top"> |
| **Arabic** | <img src="images/before-arabic.png" width="288" alt="The Windows calendar in Arabic without Hijri dates"> | <img src="images/after-arabic.png" width="288" alt="The Windows calendar in Arabic with Hijri dates under each day and at the top"> |

## Install

1. Download and run the MSI for your PC from the
   **[latest release](https://github.com/Eng-Fouad/windows11-hijri-calendar-as-additional/releases/latest)**:
   `x64` for Intel and AMD processors, `arm64` for ARM processors such as
   Snapdragon.
2. Choose **Just me** (no administrator needed) or **Everyone on this PC**.
3. Open **Settings > Time & language > Date & time**, and set **Show additional
   calendars in the taskbar** to **Hijri (Umm al-Qura)**.

   <img src="images/settings.png" width="705" alt="The additional calendar list in Settings, with Hijri (Umm al-Qura) selected">

It starts by itself when you sign in. To remove it, uninstall **Hijri Calendar**
like any other app.

## How it works

Windows has no official way to add a calendar, so a small background program
loads a DLL into the taskbar calendar and the Settings app. No Windows files are
changed. The dates come from the Umm al-Qura calendar built into Windows.

The program finds the right places in Windows using Microsoft's public symbol
files. It downloads them from Microsoft the first time it runs, and again when
an update changes the calendar. A big enough Windows update can stop Hijri dates
from showing until this project is updated.

The log is at `%LOCALAPPDATA%\HijriCalendar\HijriCalendar.log`.

## Build

You need the Windows SDK and an LLVM-MinGW compiler.

```powershell
.\build.ps1
```

To sign the files, use a certificate from your Windows certificate store:

```powershell
.\build.ps1 -CertThumbprint "<thumbprint>" -Manufacturer "<your name>"
```

The MSIs are created in the `out` folder.
