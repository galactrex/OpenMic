# OpenMic: microphone EQ, noise gate and compressor for Windows

**A broadcast voice chain for your real mic, running inside Windows' own audio engine.** Every app that records through Windows' shared audio hears the processed voice: calls, streams, recordings, games. No virtual cable, no second device to pick, nothing to route.

[![Download](https://img.shields.io/github/v/release/galactrex/OpenMic?label=download&color=A9C9FF&labelColor=0A1226)](https://github.com/galactrex/OpenMic/releases)
[![Windows 10 and 11](https://img.shields.io/badge/Windows-10%20%7C%2011-A9C9FF?labelColor=0A1226)](#faq)
[![License: GPL-3.0](https://img.shields.io/badge/license-GPL--3.0-A9C9FF?labelColor=0A1226)](LICENSE)

Website: [galactrex.com/products/openmic](https://galactrex.com/products/openmic/)

![OpenMic window: a live voiceprint of the mic with a six-band EQ curve over it, and the rumble cut, gate, de-esser, compressor, limiter and output stages below](assets/openmic.png)

## Why OpenMic

Most mic tools route your voice through a virtual cable, and then every app has to be pointed at that cable. OpenMic goes the other way. It installs an audio processing object (APO) on the mic itself, so Windows runs the chain before any app sees the sound. Pick your normal mic everywhere and it already sounds right.

One 1.5 MB exe carries the app, the filter, the installer and the uninstaller. No service and no driver.

## The chain

| Stage | What it does |
|---|---|
| **Rumble cut** | Removes desk thumps, traffic rumble and low hum below the voice. |
| **Noise gate** | Pulls the room down between words, so keyboard and background fade out. |
| **EQ** | Six bands you drag over a live voiceprint of your own voice. |
| **De-esser** | Tames harsh "s" and "t" sounds. |
| **Compressor** | Evens out loud and quiet, so you sit steady in the mix. |
| **True-peak limiter** | The last stage. Nothing leaves louder than −1 dBFS. |

Eight voices to start from: **Everyday**, **Broadcast**, **Podcast warm**, **Singer air**, **Rap**, **Gaming clear**, **Late night** and **Flat**. Tweak one, save it as your own. **A/B** switches between your chain and the raw mic in one click.

## Auto

Not sure what any of those do? Press **Auto** and read one sentence out loud. OpenMic listens to your voice and your room, then sets the gate, EQ, de-esser, compressor and loudness on top of the voice you picked. Play before and after, then keep it, undo it, or save it as your own.

People in a call hear your mic without OpenMic while you read. The recording stays in memory and is dropped afterwards.

## Install

1. Download [`OpenMic.exe`](https://github.com/galactrex/OpenMic/releases/latest/download/OpenMic.exe).
2. Run it and pick your mic from the Mic menu. It installs once for this PC, and Windows asks for permission.
3. Calls on that mic drop for about 2 seconds while Windows Audio restarts.

OpenMic is not code-signed yet, so SmartScreen may warn you first. Choose **More info**, then **Run anyway**. The SHA-256 of each download is on its release page.

## Updates

While OpenMic is open, it asks GitHub once a day whether there is a new version. If there is, a small **Update** button appears in the title bar. Click it, let Windows ask for permission, and OpenMic closes and opens again on the new version.

Calls drop for about 2 seconds only when the audio filter itself changed, and OpenMic tells you before it starts. An update has to carry our signature or OpenMic won't run it. To switch the daily check off, turn off **Look for updates** in the menu.

On 1.0.0 or 1.0.1? Download this version by hand once. Your mics and voices stay as they are.

## Uninstall without leftovers

Use Apps & Features, or Uninstall in the app's menu. Every mic goes back to its exact settings from before, OpenMic's files, registry keys and shortcuts are removed, and the PC is checked against a snapshot taken before the install. The result tells you what it found. On our test PC it found nothing.

## FAQ

**Will Discord, OBS, Zoom or Teams hear it?**
If the app records the mic through Windows' normal shared audio, yes, with no setting to change. Apps that take the mic in exclusive mode or through ASIO (common in DAWs) skip Windows' shared audio, and with it OpenMic.

**Do I need a virtual audio cable, like VB-Cable or Voicemeeter?**
No. OpenMic processes the real mic, so there is nothing to route and no extra device to select.

**How is it different from Equalizer APO?**
Both run inside the Windows audio engine. OpenMic is built for one job, the mic: a full voice chain with live readings, a picture of your voice to EQ against, one-click A/B, and an uninstaller that checks its own work.

**Does it add latency?**
About 2.4 ms at 48 kHz, set by the limiter's lookahead.

**Does it work with my mic?**
It is tested on Windows 11 with a Focusrite interface. Since 1.0.1 it also goes on Windows 10 mics that come without filter settings; Windows 10 reports are the most wanted right now. USB mics and interfaces without their own sound filters are the most likely to work. Some onboard mics run vendor filters in a form OpenMic can't share yet; they show "Not supported yet" and are left untouched.

**Is it free?**
Yes. Free and open source under GPL-3.0.

**Does it collect anything?**
No. Your voice never leaves your PC, Auto included, and there is no account and no tracking. The one thing OpenMic does online is ask GitHub for a new version, and download it when you click Update. GitHub sees your IP address, as with any download. You can switch the check off in the menu.

## Tell us about your mic

Every mic setup is a little different, and yours helps. [Open an issue](https://github.com/galactrex/OpenMic/issues) with:

- your mic or interface, and your Windows version;
- what the Mic menu says about it ("Not supported yet" counts);
- what you heard, and which voice was on;
- the uninstall result, word for word, if you removed it.

## Build from source

Needs Visual Studio 2022 Build Tools (C++ x64), CMake 3.25 or later, and Ninja.

```powershell
tools\build.ps1 -Config Release
```

The result is `build\release\OpenMic.exe`, with the filter DLL inside it.

## Code signing policy

Releases are not signed for Windows yet. We are applying for free code signing provided by [SignPath.io](https://signpath.io), with a certificate by [SignPath Foundation](https://signpath.org).

- **Who writes, reviews and approves releases:** [Galactrex](https://github.com/galactrex)
- **Privacy:** Your voice never leaves your PC. While it is open, OpenMic asks GitHub about once a day whether there is a new version, and downloads it only when you click Update. It sends no ID and nothing about you, though GitHub sees your IP address, as with any download. You can turn the check off with **Look for updates** in the menu.

## License

GPL-3.0 with additional terms under section 7: copies and modified versions show "Based on OpenMic by Galactrex", and forks use their own name. See [`LICENSE`](LICENSE) and [`NOTICE.md`](NOTICE.md). The Commissioner font is under the SIL Open Font License.

© 2026 Galactrex, owner of the OpenMic name and logo.
