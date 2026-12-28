<div align="center">

![ps5-discord-ng — No-PSN Discord voice chat and native Go Live streaming up to 4K60 on PS5](assets/readme-banner.png)

# ps5-discord-ng

**Discord Game Base voice chat, native Go Live streaming (720p–1080p60, plus experimental 1440p30/60 & 4K30/60), experimental native playback of other people's streams on PS5 (bundled software H.264 + Opus PiP; VideoDec2 is an explicit opt-in), web-initiated guild/DM/group voice calls, plus a browser viewer.**

No PSN account, no PC, no capture card, no region checks, and no 13.60 age-assurance gate.
Everything runs in memory from a single ELF payload — a reboot returns your console to stock.

[![PS5](https://img.shields.io/badge/Platform-PlayStation%205-174B91?style=for-the-badge)](#before-installing)
[![Firmware](https://img.shields.io/badge/Firmware-11.00%20%E2%80%93%2014.42-168E78?style=for-the-badge)](#before-installing)
[![DAVE E2EE](https://img.shields.io/badge/Voice%20%26%20Stream-DAVE%20E2EE-5865F2?style=for-the-badge)](#go-live-streaming)
[![MIT License](https://img.shields.io/badge/License-MIT-556477?style=for-the-badge)](LICENSE)
[![Discord](https://img.shields.io/badge/Discord-Join%20Server-5865F2?style=for-the-badge&logo=discord&logoColor=white)](https://discord.gg/VEAsPEMkYg)
[![Ko-fi](https://img.shields.io/badge/Support-Ko--fi-FF5E5B?style=for-the-badge&logo=ko-fi&logoColor=white)](https://ko-fi.com/geodox)

[**Before Installing**](#before-installing) · [**Installation**](#installation) · [**Voice Overlay**](#voice-overlay) · [**Go Live**](#go-live-streaming) · [**FAQ**](#faq)

</div>

---

## Before Installing

> [!IMPORTANT]
> **Offline-activate and fake-sign-in your PS5 user first** (for example with [ps5-account-activator](https://github.com/Epinorr/ps5-account-activator)) if that user has never signed into PSN. Otherwise the PS5 hides the **Game Base** panel completely.

- **Supported firmware:** every PS5 firmware from **11.00** to **14.42**, except **14.20**, which is planned. On any other firmware, `ps5-discord-ng.elf` exits cleanly without changing anything. The Voice Overlay is not available on 11.00, because that firmware doesn't include the system overlay it builds on.
- **Requirements:** A homebrew-enabled PS5 with a payload loader (`elfldr`, autoloader, etc.).
- **Compatibility:** Works alongside [ps5-wh-widgets](https://github.com/geodox/ps5-wh-widgets) in any load order.

---

## Installation

### Payload Manager (recommended)

[PS5 Payload Manager](https://github.com/itsPLK/ps5-payload-manager) installs `ps5-discord-ng` from our catalog and lets you update in one click.

1. Open Payload Manager and go to **Settings** (gear icon) → **Manage Sources**.
2. Select **Add Source**, paste this URL, and press **Add**:

   ```text
   https://raw.githubusercontent.com/geodox/geodox-payloads/main/repo.json
   ```

3. Find **ps5-discord-ng** in the **geodox** source, then install and run it.
4. When a new release is out, install and run it from Payload Manager — it stops the old copy automatically.

### Manual install

Download the latest `ps5-discord-ng.elf` from [GitHub Releases](https://github.com/geodox/ps5-discord-ng/releases) and send or autoload it with your payload loader (`elfldr` on port `9021` recommended). Repeat this to update.

### First-time sign-in

1. On first run, the PS5 shows a notification:

   ```text
   Discord NG: Open http://<ps5-ip>:8099 to sign in
   ```

2. Open that URL on your phone or computer, then scan the **Discord QR code** (or tap **Open in Discord App** on your phone) and confirm login.
3. Your credentials are saved encrypted on the console at `/data/discord-ng/vault.bin`.
4. After loading the ELF, open **Game Base → Discord** and join a voice channel. Automatic and manual ShellUI-only reloads are disabled in the web UI because they can leave the Voice Overlay/PiP prelude unpatched; if **Go Live** / **Watch** does not appear after an update, do a full PS5 reboot and reopen the Voice Chat panel. The opt-in `/data/discord-ng/auto_reload_ui` marker still exists for compatibility but is not recommended.

> [!NOTE]
> After signing in or rebooting, wait until `http://<ps5-ip>:8099/` shows your Discord account as connected (not **Connecting to Discord…**) before joining voice. The payload and the PS5's own Discord client coordinate their gateway IDENTIFY: if the native client asks first, the payload waits for it to become READY; if the payload already sent IDENTIFY, the native token is held only briefly (up to 5 s, using `sceKernelUsleep` when it resolves, with a paused fallback). If the native **Voice Chat** panel does not show **Go Live** / **Watch**, do a full PS5 reboot and reopen the Voice Chat panel. The log should show `DYNAMICALLY PATCHED NPXS40036`.

> [!IMPORTANT]
> **Updating the payload:** replacing `ps5-discord-ng.elf` does not replace the copy already running in memory. After installing a new build, a **full console reboot** is the reliable way to apply it. Re-running the ELF through the exploit loader is not always enough: hooks/caves left in the still-running SceShellUI/SceDiscordDaemon can leave Go Live unable to start until the next reboot. A ShellUI-only reload can also leave the Voice Overlay/PiP prelude unpatched, so the Reload PS5 UI buttons were removed in 29h; the web panel now directs you to a full reboot.

> **29k build:** this branch is merged with the current upstream `main` (`beba7ba`, upstream 26.12.26b). The upstream 1440p30/4K30 presets, WebSocket/parse fixes, PlayStation presence label and dependency/license documentation are included, together with this fork's stream-viewing, audit-hardening, native notification, sound and UI work. 27s adds Edge264 input-buffer padding, the worker-thread teardown fix and an ASan integration test; 27t adds a host ASan fuzz test for the H.264 RTP depacketizer; 27u adds a host end-to-end DAVE MLS/media self-test; 27v fixes the Edge264 64-byte allocation alignment, hardens the native notification schema, lowers native PiP load, and adds crash-recovery safe mode that restores Go Live after a ShellUI restart; 27w sets explicit AudioOut volume/alignment and playback hold for Discord cues and adds a web sound-test button; 27x logs the actual PS5 AudioOut route/volume; 27y fixes the 27x native-PiP regression by selecting the bundled Edge264 decoder by default (VideoDec2 becomes an explicit opt-in via `/data/discord-ng/enable_native_hw`), clears the stale native-watch guard, and adds timeouts to the web viewer's start/info requests so a stuck native session cannot leave it on "Connecting…" forever; 27z persists the self Go Live stream key across payload restarts and deletes a stale Discord stream before a new start, which fixes `connect timeout` after restarting the payload while live; 28a removes the PiP LIVE header/name polling that correlated with repeated ShellUI crashes on every PiP session, and adds `/data/discord-ng/disable_native_notifications` as a notification isolation marker; 28b makes the native JPEG and windowed PiP window follow the stream's aspect ratio; 28c makes Full Screen actually work (it was falling back to Large until the system UI had been seen), keeps the Discord voice overlay above the stream, raises PiP frame freshness to 6 s to stop brief stream lags from hiding the window, and adds native-notification **Watch in PiP** plus full-screen Watch actions; 28d changes Full Screen back to fit-with-black-bars (no cropped edges) and adds a persistent 100–200% full-screen zoom setting in the Voice Overlay menu and the web panel; 28e moves stream viewing controls into their own **Stream Viewing** menu with shorter labels, adds a PS-button monitor and changes notification Watch/PiP actions to the native Discord action-card app; 28f/28g fix the PS5 pad user lookup (0x10000000 user IDs) and add UI-status probes; live validation of the PS-menu and notification auto-start paths is pending a console reboot; 28h adds a system PS-button event probe after pad access proved unavailable from the payload process; 28j uses the Control Center app's `AppState` as the PS-menu signal (`system_ui` becomes true while Control Center is open) and finds the RN deep-link module `VshNMApplicationLinkingPSModule` for the native Watch actions; 28k added native pan/zoom buttons, which enlarged the AC prelude past 20 KB and caused a black screen after an automatic ShellUI restart; **28l–28n** revert that prelude growth, move pan/zoom to the **web panel** (X/Y sliders and Reset view), make automatic ShellUI reload opt-in only, and add a native `psgm:play?id=NPXS40297` overlay launch probe; 28o adds diagnostic `/api/notify/testlaunch` and `/api/overlay/launch` endpoints for testing direct `psgm:play` launches; **28p–29c** remove those test endpoints, restore the working HTTP Watch notification fallback (the native ActionCardLink launch failed on firmware), add a native self-viewer diagnostic (Discord sends empty `viewer_ids` for the tested call stream), make the native PiP/full JPEG interval configurable via `/data/discord-ng/pip_fps` (default 5 fps), and remove the Zoom control from the **Stream viewing** menu (zoom/pan remain in the web panel). **29d–29g** dump and inspect the decrypted action-cards HBC, identify `ActionCardDiscordInfo` and pass the stream's `discordChannelId`/`voiceChatChannelId` to it, remove the temporary HBC dump, auto-start video-only browser playback, and add native FPS logging. **29h** removes the unsafe Reload PS5 UI buttons from the web panel after a ShellUI-only reload was shown to leave `NPXS40297` (Voice Overlay/PiP) unpatched until a full reboot. **29i** replaces the web pan sliders with a gray-screen preview and a draggable green viewport frame; pan is clamped to the real image bounds for the selected zoom in the web, server and native prelude. **29j** removes the unused Stream volume and Mute stream controls from the web panel and the native Stream viewing menu because tested streams carried no audio track; the browser viewer keeps its own local audio controls. **29k** fixes PS-button handling when a stream was started directly from a notification without opening the Discord action-card app: the payload now also treats `sceShellCoreUtilIsImposeScreenOverlaid` as a system-UI signal, so Full Screen hides above Control Center even without the AppState prelude.

> [!WARNING]
> **Use the QR code to sign in.** Pasting a token copied from a browser can get your Discord account disabled for "suspicious activity", because Discord sees the same session active in two places at once. The collapsible **Manual token** option is only a fallback if QR sign-in keeps failing, and asks you to confirm that risk before saving.

**Re-authenticating later:** Create an empty `/data/discord-ng/reauth` file (or delete `/data/discord-ng/vault.bin`) and re-run `ps5-discord-ng.elf`.

---

## Features

### Game Base Discord

Unlocks Sony's native Discord Game Base voice chat without PSN sign-in, region restrictions, or the 13.60 age-assurance gate, with DAVE end-to-end encryption for modern Discord voice servers.

<div align="center">
<img src="assets/discord-gamebase.jpg" alt="PS5 Game Base Discord" width="760">
</div>

### Web voice calls (servers, DMs, group DMs)

From `http://<ps5-ip>:8099/` you can control Discord voice without opening the console UI:

- **Voice channel** joins a server's guild voice channel.
- **Direct & group calls** lists your existing DM and group-DM chats. Select one and press **Join / Start** to join an ongoing call or start a new call (which rings the other person or group).
- **Leave** ends the current call, and **Refresh chats** reloads the DM/group list after you create a new chat on Discord.

New group DMs themselves are created in Discord; the web card starts and joins their voice call. The web call controls work through the native PS5 Discord daemon.

> [!NOTE]
> The web panel has no LAN password by design, so any device on your local network can control it. Open it by the console IP (`http://<ps5-ip>:8099/`); the server rejects arbitrary `Host` names (DNS rebinding) and cross-origin state changes. The sign-in/setup page uses the same Host/CSRF rules. Scripts that call a state-changing `/api/*` endpoint must be `POST` and include `X-DNG-CSRF: 1`. Do not expose port 8099 to the internet or to untrusted networks.

### Native stream notifications and Discord sounds

- **Stream notifications:** When someone starts Go Live in your current voice channel or call, the PS5 shows a native Discord-style system notification with **Watch stream**, **Watch in PiP** and **Open Discord** actions. The 28e–29b attempt to launch the native action-card app from a notification did not work on the tested firmware (`psgm:play` reported app not found; `ActionCardLink` did not open the card), so 29c restored the working `/api/notify/watch` HTTP trampoline: it starts the native viewer and then tries to close the browser. The browser may stay open on firmware that blocks `window.close()`. The notification is only for streams in the call you are already in, matching Discord's call context.
- **Interface sounds:** Joining/leaving a call and starting/stopping Go Live now play the original Discord join, leave, stream-start and stream-end cues at 48 kHz. A peer joining or leaving the current voice channel or DM/group call also plays the matching sound. The sounds can be disabled in **Voice Overlay → Interface Sounds** on the PS5 or **Voice overlay → Interface sounds** in the web panel. The original Discord assets and their provenance are documented in [`stream/sounds/README.md`](stream/sounds/README.md); they are Discord, Inc. assets and not MIT-licensed.
- **Stream viewer:** The native PS5 PiP shows the stream image and its window follows the stream's aspect ratio (28b); Full Screen now truly activates (28c), keeps the Discord voice overlay above it, and fits the whole frame with black bars at 100% (28d). A persistent **Full Screen Zoom** setting (100–200%) is available in the web panel; in 29c the Zoom controls were removed from the **Stream viewing** menu so that the watch menu stays focused on stream selection and window layout. Since 29i the web panel shows a gray PS5 screen preview with a green frame for the visible area: drag the frame with the mouse or a finger to pan the zoomed picture; the X/Y readout updates, and **Reset view** returns to fit. 100% is fit/uncropped, higher values zoom in and crop the edges. The experimental in-PiP LIVE header was removed in 28a after it correlated with ShellUI crashes about 16 seconds into every PiP session. The web viewer/control panel still use the Discord icon and a LIVE badge, and the top voice overlay keeps its LIVE status. The browser fallback still has the full set of playback and PiP controls.

> The **Open Discord** notification action uses the PS5 `psgm:play?id=NPXS40036` action-card deep link; behavior depends on the firmware's handling of system RNPS app IDs. In 28e **Watch stream** and **Watch in PiP** use the same native action-card deep link with a one-shot token; the injected prelude starts the native viewer, so the browser is not opened. Notifications from older builds that still contain the local `/api/notify/watch` URL keep working through the browser trampoline. If the action-card app does not expose the launch URL on a firmware, that firmware falls back to opening the action-card app without auto-starting.

### Voice Overlay

Shows your active voice channel on screen over games and the Home screen: who is in the channel, who is speaking, who is muted, a **LIVE** badge while you stream, and popups for new chat messages. Turn it on or off, show or hide yourself, toggle chat popups, and pick a screen corner at `http://<ps5-ip>:8099/`.

<div align="center">
<img src="assets/voice-overlay.jpg" alt="Discord voice overlay on the PS5 Home screen, with a LIVE badge, voice members and a chat popup" width="760">
</div>

### Go Live Streaming

Stream your PS5 gameplay to any Discord voice channel **while staying in Game Base voice chat at the same time**, right from a native **Go Live** button in the PS5 **Discord Voice Chat** panel.

<div align="center">
<table><tr>
<td width="50%"><img src="assets/voice-panel-go-live.png" alt="Discord Voice Chat panel — Go Live button" width="100%"></td>
<td width="50%"><img src="assets/voice-panel-live.png" alt="Discord Voice Chat panel — Live on Discord" width="100%"></td>
</tr><tr>
<td align="center"><sub>Go Live button in the Voice Chat panel</sub></td>
<td align="center"><sub>Active stream with live indicator</sub></td>
</tr></table>
</div>

- **Hardware-encoded video & audio:** Captures H.264 video and 48 kHz stereo Opus audio directly on the PS5. Quality presets: **720p30**, **720p30 (2.5 Mbps)** for weak Wi-Fi, **720p60**, **1080p30**, **1080p60** (up to 10 Mbps), plus experimental **1440p30** (12 Mbps), **1440p60** (15 Mbps), **4K30** (15 Mbps) and **4K60** (20 Mbps). The selected quality is saved in `/data/discord-ng/quality.cfg` and survives reboots and payload restarts; saved choices from the pre-merge preset order are migrated automatically.
> **Warning:** **1440p** streaming has a **high** ban risk and **4K** streaming has a **very high** ban risk: Discord does not officially support these stream parameters and use can result in a **Discord account ban**. Use at your own risk. 1440p/4K capture also cannot run while Sony Remote Play is connected.
- **DAVE E2EE:** Full end-to-end encryption for voice and Go Live streams.
- **Auto-pause between games:** Pauses the stream when a game closes and resumes automatically when you launch another game.
- **Stream Home Screen (optional):** Enable **Stream Home Screen** from the Voice Chat panel or web UI to show PS5 menus when no game is running, and the Control Center or Home menu when opened over a game. Off by default; there is no audio on Home while no game is running.
- **Auto-reconnect & Rest Mode:** Reconnects automatically (up to 5 attempts) if the connection drops. Rest Mode ends the stream and hides the game from your Discord status until you wake the console.
- **Console & web controls:** Toggle **Go Live / Stop Go Live**, check live status and viewer count, and change **Stream Quality** in the Voice Chat panel or from any browser at `http://<ps5-ip>:8099/`.

### Watching Streams (Web Viewer + PS5 PiP)

Watch friends' Discord Go Live streams either **natively on the PS5** or **in a phone/PC browser** on the same network while the PS5 stays in Game Base voice chat. In both cases the PS5 joins the stream's RTC server as a decode-only participant and decrypts transport and DAVE E2EE.

**Fully on the PS5 (experimental)**

- **Start watching:** Open the native Discord **Voice Chat** panel (Game Base) and open the **Go Live** button (its tooltip is now **Go Live & Streams**, and it shows an active dot when a stream is live or being watched). The top of that menu lists friends live in your current voice channel as **Watch Name** with a live icon, with **Stop watching** when a watch is active. The Watch entry for the stream already being watched is hidden; other live streams in the call remain selectable. If the payload was launched while a DM/group call stream was already running, the Go Live menu asks Discord for the existing call state (OP 13) and should show the stream within a second or two. If the streamer stops, the watch closes itself after 5 seconds without video and clears the PiP/Stop watching entry. No phone or PC is needed to start the watch.
- **Video:** the PS5 decodes H.264 natively and feeds the picture to the ShellUI overlay over the game or Home screen. It uses the bundled Edge264 CPU decoder by default; `libSceVideodec2` is an explicit opt-in (`/data/discord-ng/enable_native_hw`) because its compute-queue setup hung on a live 13.60 console and left the video thread stuck (27x). **Stream Window Size** has **Full Screen** as well as Small/Medium/Large PiP; the software decoder path sends a 1280×720 image for Full Screen. The 27j high-rate image attempt and 27i 4-thread setting were rolled back as a precaution after the console freeze; 27p keeps the conservative 2-thread path, the 10 fps image cap, automatic watch stop, call-stream discovery, and the double-buffered PiP (with a load-timeout fallback if the overlay's Image never reports `onLoad`). A full-motion full-screen player also runs in the browser below.
- **Audio:** for a watch started from the PS5 menu, Opus is decoded with `libopus` and played through PS5 audio output (`libSceAudioOut`), so the sound comes from the console/TV. A watch started from the browser still decodes the PiP natively but leaves audio in the browser, avoiding double audio.
- **Controls:** voice overlay settings are in the **Voice Overlay** menu; stream viewing settings have their own **Stream Viewing** menu with **Window**, **Size**, **Corner** and **Stop watching**. The web panel under **Voice overlay** has the full set, including **Full screen zoom** and the draggable green viewport frame for pan. Full Screen Zoom runs from 100% (fit, black bars) to 200% (zoomed, cropped edges). The unused Stream volume / Mute stream controls were removed in 29j; the browser viewer keeps its own audio controls.
- **Stop:** **Go Live → Stop watching**, the **Stop watching** button in the web panel's **Watch streams** card, the **Stop** button in the browser viewer, or `POST /api/watch/stop`.
- **Limits:** the system overlay is still an image path (JPEG frames, not a native video surface), even in Full Screen mode. 27p uses a 10 fps image cap (with double buffering) and 2 Edge264 CPU threads as a precaution after the 27i freeze; 24–60 fps is not currently available. The 27n log showed only about 6 frames/second arriving at the receiver with almost no sequence gaps, so the source/SFU is currently the limiting factor; 27i showed the same pattern at ~1.5 fps. A 1080p VideoDec2 decoder needs roughly 110 MiB for its GPU workspace alone; it is disabled by default after a live 27x compute-queue hang, and `/data/discord-ng/enable_native_hw` opts back in. Native setup is logged as `[native]` lines in `discord-ng.log` (including `direct memory pool`, `software H.264 decoder selected` and Edge264 errors); video RTP statistics are logged as `[watch] rtp stats: ...`. If native decode is unavailable, use the browser viewer and its **Show on PS5** relay. A true native video surface is a separate app-level project; the current ShellUI overlay does not expose one. **Threat model:** with Stream PiP **On**, the native H.264 path decodes the streamer's bitstream inside the payload process. If you do not trust the streamer, turn **Stream PiP Off** and watch in the browser: the browser decodes in its own sandbox, and the payload then does not feed H.264 to the native decoder. A host ASan test now guards input padding and clean teardown, but mutation testing of the vendored Edge264 commit still finds malformed-stream faults/hangs; full process isolation is not implemented.

**In a phone/PC browser**

- **Where to watch:** Open `http://<ps5-ip>:8099/` and look at **Watch streams**. Friends live in your current voice channel appear there with a **Watch** button. The viewer opens at `/watch?key=<stream key>`.
- **Browser support:** Use a browser with Media Source Extensions, H.264 decoding and Opus in MP4 (Chrome or Edge recommended). If Opus-in-MP4 is unavailable, the viewer plays video only.
- **If playback stalls after Tap to play:** the viewer hides the browser's native progress bar/controls. It no longer seeks on every updateend; after 3 seconds without progress it skips to the newest buffered video edge instead of waiting for an old gap to fill, and drops a stalled audio track if the target position is not buffered. The server reports whether the stream actually carries audio; when it does not, the viewer goes video-only automatically. **Watch without sound** is still available as a manual video-only reload.
- **Full-screen playback:** The full-motion full-screen player runs in the browser. The native PS5 overlay supports PiP and a Full Screen size up to 10 fps. The native overlay asks PS5 `sceSystemServiceGetStatus` whether the **system UI is overlaid** (Control Center / Game Base); 28j adds the Control Center app's React Native `AppState` as a second signal. While either says the menu is open, Full Screen hides itself, so the PS button opens the menu above the stream and **Stream Window Size / Stop watching** stay reachable; Full Screen keeps a `PS button: Game Base / Stop` hint. In 28b windowed PiP sizes follow the stream's aspect ratio without black bars; Full Screen (28d) fits the whole frame with black bars and keeps the Discord voice overlay above it. Use **Full Screen Zoom** (100–200%) and drag the green viewport frame in the web panel; **Reset view** restores fit (29c removed the Zoom dropdown from the Stream viewing menu; the native overlay itself has no controller input for live zoom/pan). If the system UI status cannot be read, the overlay falls back to **Large PiP** rather than risk covering the menu. Log lines `[ui] system UI overlaid=1` / `=0` confirm the detection; `ac appstate active` sets the app-level menu signal. If the native decoder is available, the browser-started watch automatically gets the native PS5 overlay as well.
- **Browser PiP:** Press **PiP** in the viewer to put the player in the browser's floating picture-in-picture window. The OS lets you drag it to any corner.
- **Fallback relay:** if the native decoder is not available, the viewer's **Show on PS5** button sends small JPEG frames from the browser to the PS5 PiP. The button is disabled automatically while the native PS5 PiP is active. The browser tab must stay open for the relay.
- **UDP discovery retry:** if starting a watch fails with `UDP IP discovery failed`, press **Try again** after a short pause. The payload retries IP discovery for several seconds and then with a fresh UDP socket; persistent failures usually point to UDP/NAT filtering or a Discord SFU that is not answering.
- **Stream volume:** the browser viewer has its own volume slider and **Mute** button. The native Stream viewing menu and web panel no longer expose Stream volume / Mute stream (removed in 29j), because tested streams carried no audio track.
- **Other voice channels:** Friends live in other channels are listed under **Also live**, but Discord requires you to be in the same voice channel to watch. Join their channel from the **Voice channel** card first.
- **One stream at a time:** Starting another watch replaces the current one. Closing the browser viewer tab stops a browser-started watch; a watch started from the PS5 menu stays until **Stop watching**.

---

## FAQ

> [!IMPORTANT]
> Before opening an issue, update to the **latest build** from [GitHub Releases](https://github.com/geodox/ps5-discord-ng/releases) and grab your log file from **`http://<ps5-ip>:8099/api/log`** (or via FTP at `/data/discord-ng/discord-ng.log`). Bug reports without `discord-ng.log` cannot be diagnosed.

<details>
<summary><b>Why is there no "Go Live" button in the Voice Chat panel?</b></summary>

1. **Update to the latest release** from [GitHub Releases](https://github.com/geodox/ps5-discord-ng/releases) — older builds missed consoles with different UI revisions; current releases patch dynamically on-console.
2. Fully reboot the PS5, then reopen the Voice Chat panel so the current prelude is applied. Automatic ShellUI restarts are opt-in only since 28n (empty `/data/discord-ng/auto_reload_ui` marker) and ShellUI-only reloads are no longer offered by the web UI because they can leave the overlay app unpatched.
3. **Check `discord-ng.log`** for `[hermes_ui] DYNAMICALLY PATCHED NPXS40036`.
4. **Web fallback:** You can always start or stop Go Live and change stream quality from any phone or PC browser at `http://<ps5-ip>:8099/`.

</details>

<details>
<summary><b>The Watch button says "Join a Discord voice channel first", or no streams are listed.</b></summary>

- You must be in a Discord voice channel in Game Base. The **Voice channel** card must show the channel and the native voice bridge must be ready.
- Only people live in your current voice channel are listed with a **Watch** button. Friends live elsewhere appear under **Also live**; join their voice channel first.
- If you joined voice just now, wait a moment for the PS5 UI bridge to settle, then reload `http://<ps5-ip>:8099/`.
- The viewer page is served by the PS5 at port `8099`; your phone or PC must be on the same network.

</details>

<details>
<summary><b>The viewer has no picture, no sound, or says "Playback unsupported".</b></summary>

- Use a browser with Media Source Extensions, H.264 and Opus-in-MP4 support (Chrome or Edge recommended). If only video plays, the browser cannot decode Opus in MP4.
- If the page says **No video keyframe received**, the streamer may be paused or the stream may still be starting. Ask them to resume Go Live, then reload the viewer.
- The watch path logs `[watch]` lines to `discord-ng.log` (download it at `http://<ps5-ip>:8099/api/log`).

</details>

<details>
<summary><b>The PS5 PiP window is missing, frozen, or very choppy.</b></summary>

- The native Discord **Voice Chat** panel now starts watches from the top of the **Go Live** menu (**Watch: Name** / **Stop watching**); **Voice Overlay → Stream PiP** turns the PiP on/off and chooses its corner and size. Make sure **Stream PiP** is **On**.
- If the native decoder is available, the PS5 feeds the PiP itself; no phone is needed. The browser's **Show on PS5** button is only the fallback. Check for `[native]` lines in `discord-ng.log` (setup errors, `H.264 hardware decoder ready`, `PS5 audio output ready`).
- Up to about 10 fps is expected from the ShellUI image overlay, even though the stream is decoded at full rate. 27p double-buffers the image and draws the active frame on top so the loading slot cannot cover it. If RNPS `Image` does not fire `onLoad` on the console, a 350 ms fallback activates the frame instead of freezing on the first one; check `[pip] HTTP JPEG frames=` in the log to confirm that new JPEGs are being requested. The 27n log showed the source/SFU delivering about 6 fps, so the cap alone cannot guarantee 10. The browser player stays smooth at full frame rate.
- If the PS5 PiP still does not appear, confirm the voice overlay is supported on your firmware (`http://<ps5-ip>:8099/api/overlay` returns `"supported": true` and `"native_available": true`). Successful native frames are logged as `[native] PS5 decoder is feeding the PiP`; fallback relay frames are logged as `[pip]`.
- To stop it, use **Go Live → Stop watching** (or **Hide from PS5** / close the tab if using the browser fallback). A PS5-started watch keeps going until stopped; a browser-started watch stops when its tab closes.

</details>

<details>
<summary><b>QR sign-in asks for a CAPTCHA. What do I do?</b></summary>

- Discord occasionally asks for a CAPTCHA on QR logins (especially on VPNs, new IPs, or repeated attempts). The setup page shows the CAPTCHA directly: solve it and sign-in continues.
- If the CAPTCHA does not load, make sure the device viewing the setup page can reach `hcaptcha.com`, then click **Refresh QR**.
- Older releases stop with `Error: Discord requested CAPTCHA (HTTP/1.1 400 Bad Request)`. Update, or try the QR code again later off VPN.
- **Warning:** Pasting a manual token can get your Discord account disabled. At least one tester's account was disabled for "suspicious activity" after pasting a browser token. Use it only as a last resort, and at your own risk.
- To use the manual fallback, expand **Or paste token manually** below the QR code on `http://<ps5-ip>:8099/`:
  1. Open [discord.com/app](https://discord.com/app) in a desktop browser and sign in.
  2. Open **DevTools (<kbd>F12</kbd>) → Network**, filter by `api`, and click any request to `discord.com/api/...`.
  3. Copy the **`Authorization`** request header value and paste it into the manual token field on `http://<ps5-ip>:8099/`.
- Treat your token like a password — **never** post it in GitHub issues or public chats.

</details>

<details>
<summary><b>Voice chat is stuck on "Switching...", "Joining voice chat..." or "Starting voice chat...". How do I fix it?</b></summary>

1. **Make sure `ps5-discord-ng.elf` is still running** — it stays resident in the background to apply DAVE E2EE support whenever the voice service starts. If it was killed or stopped, Discord rejects the voice connection.
2. **Update to the latest release** from [GitHub Releases](https://github.com/geodox/ps5-discord-ng/releases) — includes the daemon watcher and recovery fixes.
3. **Check DNS and network blockers** — make sure your DNS, router, or PSN blocker is **not** blocking `discord.com`, `*.discord.gg`, or `*.discord.media`.
4. **Check your PS5 date and time** — a wrong system date or year breaks TLS and voice handshakes.
5. Still stuck? Open a [Bug Report](https://github.com/geodox/ps5-discord-ng/issues/new/choose) and attach `/data/discord-ng/discord-ng.log`.

</details>

<details>
<summary><b>Game Base doesn't appear, or it shows "Sign in" or a network error. What's wrong?</b></summary>

- Your local PS5 user must be **offline-activated and fake-signed-in** first if it has never signed into PSN; otherwise PS5 hides Game Base completely. Use [ps5-account-activator](https://github.com/Epinorr/ps5-account-activator) for both.
- **Already activated and fake-signed-in, but Game Base still shows "Sign in":** your DNS is not blocking the Sony server that verifies the sign-in. This usually means your router or ISP is overriding the DNS set on the PS5. Turn off DNS override or DNS hijacking on your router, or use a DNS server your ISP cannot intercept.

</details>

<details>
<summary><b><code>http://&lt;ps5-ip&gt;:8099</code> doesn't load, or no <code>discord-ng.log</code> is created. What now?</b></summary>

- Confirm you are opening port **`:8099`** (not `:8089`).
- Send `ps5-discord-ng.elf` with **`elfldr` (`:9021`)** and wait ~10 seconds after `kstuff` finishes initializing before sending payloads.
- Confirm your downloaded `ps5-discord-ng.elf` is the full ~6.4 MB binary (not truncated).

</details>

<details>
<summary><b>How do I build it myself?</b></summary>

You need Linux or WSL with `clang`, `ld.lld`, CMake, `git` and `python3`. See [DEPENDENCIES.md](DEPENDENCIES.md) for versions.

1. Install [ps5-payload-sdk](https://github.com/ps5-payload-dev/sdk) to `~/ps5-payload-sdk`, or set `PS5_PAYLOAD_SDK` to where it is. Firmware 14.23 and newer needs a version newer than v0.50, built from source.
2. Build the libraries. You only need to do this once:

   ```bash
   bash probes/build_dave_test.sh
   ```

   The libraries install to `~/dave-ps5-test/prefix`. Set `DAVE_PREFIX` when running `src/build_payload.sh` if you keep them elsewhere.
3. Build the payload:

   ```bash
   bash src/build_payload.sh
   ```

The unified payload is written to `out/ps5-discord-ng.elf`. To rebuild the embedded Hermes HBC deltas (requires stock `NPXS40036.hbc` dumps), run:

```bash
HBC_TOOLS_DIR=/path/to/hbc-tools HBC_DUMPS_DIR=/path/to/dumps node native_ui/build_hbc_deltas.js
```

`HBC_TOOLS_DIR` holds `hbc.js`, `hbc_rebuild.js` and `make_delta.js`. `HBC_DUMPS_DIR` has one folder per firmware (e.g. `13.20/rnps/NPXS40036.hbc`).

Host-side checks used by CI include `node scripts/check_js.mjs`, `bash probes/run_mp4_tests.sh`, `bash probes/run_edge264_tests.sh`, `bash probes/run_h264_rx_tests.sh`, `bash probes/run_dave_host_tests.sh`, `bash probes/run_sfx_tests.sh`, and the JSON/HTTP/RTP self-tests wired in `.github/workflows/host-checks.yml`.

**Source layout:**

```text
src/            payload entry, process hooks, encrypted vault, QR Remote Auth, Hermes UI installer
caves/          position-independent x86_64 code caves (SceShellUI, ScePartyDaemon, SceDiscordDaemon, libhermes)
stream/         native Go Live engine (Avcap2 H.264/Opus, BoringSSL WS, DAVE E2EE, RTP/RTCP, HTTP API on :8099),
                browser viewer (decode-only RTC, DAVE decrypt, H.264 RTP depacketizer, fragmented MP4) and native PS5 playback
(Edge264 default H.264 software decoder, opt-in libSceVideodec2, libopus audio, ShellUI PiP + PS5 audio output)
native_ui/      Hermes HBC v89 delta builder for the Voice Chat panel Go Live button
icon-worker/    Cloudflare Worker serving Rich Presence game icons (Discord fetches it; the console never contacts Sony)
scripts/        deployment & status helpers (ctl.py)
assets/         README banner and on-console screenshots
```

</details>

---

## Credits

- **PS5 homebrew community** — [ps5-payload-sdk](https://github.com/ps5-payload-dev/sdk) and the toolchain this project builds with.
- **Discord** — open-source [libdave](https://github.com/discord/libdave) (DAVE E2EE protocol).
- **Open-source libraries** — [mlspp](https://github.com/cisco/mlspp), [BoringSSL](https://github.com/google/boringssl), [nlohmann/json](https://github.com/nlohmann/json) and [Opus](https://github.com/xiph/opus). See [DEPENDENCIES.md](DEPENDENCIES.md) and [THIRD_PARTY_LICENSES.txt](THIRD_PARTY_LICENSES.txt).
- **Edge264** by Thibault Raffaillac — the bundled default software H.264 decoder, under the BSD-3-Clause license (see `third_party/edge264/LICENSE_BSD.txt`).
- **stb_image_write** by Sean Barrett — public-domain/MIT JPEG writer bundled at `stream/stb_image_write.h`.
- **Ko-fi supporters** — thank you for [supporting development](https://ko-fi.com/geodox). You keep this project going.
- **Testers** — everyone who tried beta builds on their own console and sent logs in [issues](https://github.com/geodox/ps5-discord-ng/issues) or on [Discord](https://discord.gg/VEAsPEMkYg). Every fix here started with one of your reports.

This is an independent, unofficial community homebrew project. It is not affiliated with or endorsed by Sony Interactive Entertainment, PlayStation, or Discord.

## License

The source code in this repository is under the [MIT License](LICENSE). The released `ps5-discord-ng.elf` includes GPLv3+ code from the PS5 Payload SDK, so the binary is distributed under the [GNU GPL v3](licenses/GPL-3.0.txt). See [DEPENDENCIES.md](DEPENDENCIES.md) for everything it's built with. Bundled third-party components keep their own licenses; Edge264 is BSD-3-Clause (`third_party/edge264/LICENSE_BSD.txt`) and stb_image_write is public-domain/MIT.
