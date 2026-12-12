# Assetto Corsa (experimental)

[Back to the README](../../README.md)

> **Experimental.** Sim-QVFR for the original Assetto Corsa is new: it has run well on the developer's PC, with
> Custom Shaders Patch and Content Manager, and needs players' runs on other PCs and headsets. Tell us how it goes,
> with a report from the launcher (**Game › Get help › Report an issue…**).

## Must-knows

- **You keep starting races from Content Manager.** The launcher doesn't start Assetto Corsa: you enable Sim-QVFR
  for it once (below), and from then on every race Content Manager starts runs with it.
- **Custom Shaders Patch (CSP) is required,** with its **single-pass stereo off** (Content Manager › Settings ›
  Custom Shaders Patch › VR tweaks). Without CSP, or with single-pass stereo on, Sim-QVFR stays off and the game runs
  as usual.
- **OpenComposite is required:** Assetto Corsa's VR speaks SteamVR's OpenVR, and Sim-QVFR works through OpenXR. You
  download OpenComposite and put one file in the game's folder yourself (below). SteamVR's OpenVR directly isn't
  supported.
- **Online play** is at your own risk: see [Online play and anti-cheat](online-play.md).

## One-time setup

### 1. OpenComposite for Assetto Corsa

OpenComposite is a separate free project ([GitLab](https://gitlab.com/znixian/OpenOVR), GNU GPL v3). Sim-QVFR doesn't
include it, and isn't made by its authors. This changes one file in Assetto Corsa's folder; your other SteamVR games
aren't affected.

1. **Close Assetto Corsa and Content Manager.**
2. **Download OpenComposite's 64-bit DLL:**
   <https://znix.xyz/OpenComposite/download.php?arch=x64&branch=openxr>
   If it arrives as a ZIP, unzip it: you need the `openvr_api.dll` inside.
3. **Open the game's folder:** in Steam, right-click Assetto Corsa, then **Manage › Browse local files**.
4. **Go to** `system\x64`.
5. **Keep a backup:** rename the `openvr_api.dll` that's there to `openvr_api.dll.original`.
6. **Copy the downloaded `openvr_api.dll` into that folder.**

The launcher's Assetto Corsa card (**Game** tab) says whether OpenComposite is in place. To undo it, delete
OpenComposite's file and rename `openvr_api.dll.original` back, or let Steam verify the game's files.

### 2. Custom Shaders Patch

Install CSP from Content Manager (**Settings › Custom Shaders Patch**) if you haven't. In its **VR tweaks**, leave
**single-pass stereo** off. The launcher's card checks both.

### 3. Enable Sim-QVFR for Assetto Corsa

1. In the launcher, pick **Assetto Corsa** in the game list on the left, then **Set up AC** (top right), or open the
   **Game** tab.
2. Click **Enable for Assetto Corsa** on the card **Start AC from Content Manager**.

That's all. Start a race from Content Manager as you always do.

What this does: Sim-QVFR registers its OpenXR add-on once for your Windows user (one entry in Windows' list of OpenXR
add-ons, pointing at the launcher's own folder). Assetto Corsa started by Content Manager then loads it by itself,
without the launcher running. **Disable** on the same card takes it out again; uninstalling Sim-QVFR takes it out too.
Updates and **Go back** keep it working (the folder stays the same).

## Every day

- **Start races from Content Manager.** The launcher doesn't need to be open.
- **Settings:** change them in the launcher between races; they apply at the next race start. In the headset menu,
  the focus size and focus density change at once; the **periphery's resolution applies at the next race**, and a
  **tighter view crop shows at once** while the game keeps rendering the race's starting view until the next race
  (the headset menu says so).
- **The headset menu, overlay and hotkeys** work as in the other games, and so do **Sharpening**, **Color** and the
  **helmet** (they change while you drive).
- **Logs:** each race writes its own session log in `games\ac\logs`; the newest 30 are kept, as for the other games.
  **Detailed logs** (Game tab, Diagnostics) stay on for every race until you switch them off: races started from
  Content Manager don't count them down.

## When the headset says "Sim-QVFR is off"

The game then runs as it would without Sim-QVFR, and the notice says why. For Assetto Corsa:

- **Custom Shaders Patch isn't installed:** install it from Content Manager.
- **CSP's single-pass stereo is on:** turn it off in Content Manager (Settings › Custom Shaders Patch › VR tweaks).
- **The eyes couldn't be widened:** Sim-QVFR draws the sharp area beside each eye in the same pass, which needs a
  little more graphics memory. If the graphics card didn't have it, Sim-QVFR stays off for that race; lower the
  periphery's resolution, or close other programs using graphics memory, and start the next race.
- **Nothing could be put together** in the race's first seconds: Sim-QVFR gives up for that race and says so. A
  report from the launcher helps us find out why.

## Known limits

- **The periphery's resolution applies at the next race,** not while you drive: Sim-QVFR sets it when the race
  starts. **The view crop** shows at once where you crop more than at the race's start (the edges go dark, the focus
  area stays inside); the game renders the smaller view, and any side you crop less, from the next race. With the
  helmet on, the crop applies at the next race.
- **Post-processing:** Sim-QVFR gives the sharp area the game's own look by running the game's post-processing on it.
  With post-processing off, YEBIS depth of field, or some CSP filters it doesn't know yet, it uses an approximate
  colour match instead: the sharp area may then look slightly different from around it.
- **SteamVR's OpenVR directly isn't supported:** OpenComposite is required (above).
- **Single-pass stereo** (CSP) isn't supported yet.

## Content Manager run as administrator

If Content Manager runs as administrator (for example "Run this program as an administrator" in its properties, or on
a PC with User Account Control turned off, where an administrator's programs all run that way), Assetto Corsa starts as
administrator too, and Windows' OpenXR then ignores add-ons registered for your user only. Sim-QVFR is then registered
machine-wide as well:

- **Sim-QVFR's launcher running as administrator** (as it does on a PC with User Account Control off): **Enable for
  Assetto Corsa** registers it for your user and machine-wide in the same click, with no extra question. The card shows
  both, and **Disable** takes out both.
- **The launcher running normally:** when it finds Content Manager or Assetto Corsa set to run as administrator (or
  running that way), the card shows **Programs run as administrator › Enable…**, which registers Sim-QVFR machine-wide
  too; Windows asks for administrator rights once. **Disable** takes out both (Windows asks again for the machine-wide
  one).

Otherwise the card doesn't show this part. Uninstalling Sim-QVFR takes out both registrations.

## Other OpenXR programs

Windows loads a registered OpenXR add-on into every OpenXR program, as it does for any other. Sim-QVFR does nothing in
any program but Assetto Corsa (`acs.exe`): no files, no logs, no changes; every call passes straight through. To keep it
out of one program altogether, set the environment variable `DISABLE_XR_APILAYER_SIM_qvfr=1` for it. Games you start
from the launcher run with the launcher's own copy, as before.

## What Sim-QVFR does in Assetto Corsa

Sim-QVFR draws each eye's periphery at a lower resolution and the area you look at (or the centre, without eye
tracking) sharper, in the same pass as the eye: with NVIDIA's multi-view rendering on an RTX 20 series or newer,
else Sim-QVFR's own. Nothing of the game's code or files is changed (only the OpenComposite file you put in place
yourself).
