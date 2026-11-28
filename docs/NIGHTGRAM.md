# NightGram Desktop

Custom fork of **AyuGram Desktop** (Telegram Desktop) built for heavy client-side customization, zero-external-API in-app JavaScript automation, one-click folder sending/extraction, and seamless split/unified large file & folder transfers.

---

## Core Features

### 1. Built-In In-App Automator (Embedded QuickJS-ng, ES2023)
- Runs **100% inside the app process** — no broken external bot/userbot APIs, no Windows UI automation.
- Uses **QuickJS-ng** (modern ES2023: `const`/`let`, arrow functions, template strings, `JSON`, `RegExp`, timers) with a 3-second runaway loop guard so scripts can never freeze the client.
- **Built-in commands** (default prefix `.`, customizable in **AyuGram Preferences → NightGram Studio**):
  - `.help` — list built-in + script commands
  - `.reload` — hot-reload all `.js` scripts in `<1s` (zero recompilation!)
  - `.scripts` — list installed scripts and their status
  - `.pin [silent]` / `.unpin` — pin or unpin the replied-to message
  - `.archive` / `.unarchive` — archive or unarchive the current chat
  - `.mute [minutes]` / `.unmute` — mute (forever or N minutes) / unmute chat
  - `.gif <index|query|localPath>` — send from Saved GIFs, inline `@gif` search, or local GIF
  - `.sendfolder [path]` — pick or send a folder through NightGram's auto-zip / auto-split pipeline
  - `.react <emoji>` — react to the replied-to message
  - `.del` — delete the replied-to message
  - `.eval <js>` — evaluate a quick JavaScript snippet
- **Zero-Manual-Steps AI Scripting Workflow:**
  1. Open **Settings → AyuGram Preferences → NightGram Studio → Copy AI Scripting Prompt**.
  2. Paste it into any AI along with what automation you want.
  3. Click **Paste & Install AI Script**, paste the code, click **Install & Run** — active immediately with zero recompiling.
  - Full TypeScript definitions (`nightgram.d.ts`) and a starter example (`example_automations.js.disabled`) are auto-generated in `tdata/nightgram/scripts/`.

### 2. Automatic Folder ZIP & Direct Folder Download
- **Send Folder:** Drag & drop any folder into a chat, use **Attach → Send Folder (NightGram)**, run `.sendfolder`, or call `ng.sendFolder(chatId, path)`.
  - Automatically packs the folder into a Zip64 archive (`<FolderName>.ngfolder.zip`) with UTF-8 filenames, smart store-only mode for already-compressed media, and `.nightgram_folder.json` metadata.
- **Download Straight as Folder:** On NightGram clients, clicking a `.ngfolder.zip` message downloads and automatically extracts it directly into `Downloads/NightGram/<FolderName>/` (with Zip-Slip protection and duplicate-name handling) and pops a toast with an **Open** button.
- Right-clicking any `.ngfolder.zip` or standard `.zip` also offers **Download & Extract as Folder** and **Extract Folder As...**.

### 3. Auto-Split Large Files/Folders + Single Unified Message Card
- If any file or zipped folder exceeds the configurable **Auto-Split Threshold** (default `1900 MB`; lower to `10 MB` in NightGram Studio for instant testing):
  - NightGram streams and splits it into ordered parts (`<Name>.ngpart.<bundleId>.001ofNNN.bin`) with per-part and full-archive **SHA-256 checksums**.
  - Uploads parts sequentially, collects every part's real server `MsgId`, and sends a final tiny `<Name>.ngbundle.json` manifest message.
- **On standard Telegram clients:** Appears as normal separate document parts plus a readable summary & JSON manifest (so anyone can still reassemble them manually).
- **On NightGram clients:**
  - All `NG:PART` messages are automatically hidden/collapsed (`Collapse Split Parts`), leaving **one clean unified card** showing `📁 FolderName` / `📦 FileName` and `Folder • 7.42 GB (4 parts)`.
  - Clicking Download automatically fetches any unloaded part messages from Telegram, downloads all parts with live progress (`Downloading part 2/4 (64%)...`), verifies SHA-256, reassembles the file, and (if a folder) extracts it straight into a folder.
  - Right-click the bundle card for **Download & Reassemble As...**, **Show All Bundle Parts / Collapse**, **Bundle Details**, and **Delete Entire Bundle**.

### 4. Turbo Upload & Download Boost + Streaming Low-Disk Multi-Part Transfers
- **MTProto Engine Boost** (toggleable in NightGram Studio):
  - Uploads jump straight to **512 KB parts** for files ≥ 1 MB, expand per-session in-flight pipeline (`1 MB → 4 MB`), pre-warm **4–12 parallel DC upload sessions**, and reduce chunk pump interval (`200 ms → 30 ms`).
  - Downloads start immediately with **4 parallel DC sessions** (ramping up to **12**) and **16–32 parts** in flight per session.
- **Low-Disk Streaming Split & Parallel Streams:** Large files (even 100 GB+ games/ISOs) slice only active upload slots on demand and delete each temp slice as soon as Telegram confirms it, uploading & downloading up to **3–6 parts in parallel**.

### 5. "Contact Joined Telegram" → 1-Click Delete Chat & Contact
- When an old phone number from your contacts joins Telegram (`IsContactSignUp`), NightGram shows a **Delete Chat & Contact** button:
  - Right on the **Windows 10/11 native notification toast**
  - On the **in-app notification popup**
  - On the **chat & message right-click menus**
- Deletes both the Telegram contact (`contacts.deleteContacts`) and the entire conversation for both sides in one click.

### 6. Auto-Collapse Inactive Chats ("More" Drawer in Chat List)
- Automatically shrinks chats with no recent messages into a collapsible **`▾ More (N inactive chats)`** drawer at the bottom of your main chat list:
  - **People / Groups / Channels:** inactive > **30 days** (configurable)
  - **Bots:** inactive > **7 days** (configurable)
- Pinned chats, Saved Messages, unread chats, and chats where you chose **Right-click → Never Auto-Collapse** stay pinned in your main bar.
- Whenever you search & chat with someone or they message you, they automatically reappear in your main chat list.

### 7. Browser-Extension Style UI, Theme, Menu & Hook Scripting
- Beyond automation, QuickJS-ng scripts can live-customize the UI like browser extensions with zero recompilation:
  - `ng.theme.setColor(paletteKey, "#RRGGBB")`, `setBubbleRadius`, `setWideMultiplier`, `setAvatarCorners`, `setWindowTitle`, `setWindowOpacity`
  - `ng.menu.addMessageAction(label, fn)` & `ng.menu.addChatAction(label, fn)`
  - `ng.hooks.onBeforeSend(fn)` & `ng.hooks.shouldHideMessage(fn)`

### 8. Client-Side Premium & Customizations
- Automatically enables AyuGram's **Local Telegram Premium** and **Ad/Sponsored Blocking** on startup (configurable in NightGram Studio).
- Custom window title branding (`NightGram` by default, editable live).
- All settings live cleanly in `tdata/nightgram_settings.json`.

---

## NightGram Wire Protocol v1 (Cross-Platform Spec for Future NightGram4A Android)

1. **Single-Message Folder:**
   - Filename suffix: `.ngfolder.zip`
   - Optional internal zip entry `.nightgram_folder.json`:
     ```json
     { "protocol": "nightgram-folder", "version": 1, "rootName": "MyFolder", "fileCount": 42, "rawSize": 104857600 }
     ```
2. **Split Bundle Part Messages (sent 1..N):**
   - Filename: `<SanitizedName>.ngpart.<12-hex-bundleId>.<001>of<NNN>.bin`
   - Caption: `[NG:PART|<bundleId>|<index>/<total>]`
3. **Split Bundle Manifest Message (sent LAST so it loads first at bottom of chat):**
   - Filename: `<SanitizedName>.ngbundle.json`
   - Caption ends with machine tag:
     `#NG_BUNDLE:v1:<bundleId>:<file|folder>:<totalBytes>:<partCount>:<msgId1,msgId2,...>`
   - File body (UTF-8 JSON):
     ```json
     {
       "protocol": "nightgram-bundle",
       "version": 1,
       "bundleId": "a3f91c08b4e2",
       "kind": "folder",
       "name": "MyProject",
       "totalSize": 7967182848,
       "partCount": 4,
       "sha256": "...",
       "userCaption": "",
       "parts": [
         { "index": 1, "size": 1887436800, "sha256": "...", "msgId": 1042, "fileName": "..." }
       ]
     }
     ```

---

## Hybrid Build Workflow (Windows x64)

### Option A: Fast Local Incremental Debug Builds (Recommended for Active Tweaking — 5–25s per edit)
1. Install **Visual Studio 2022 Community or Build Tools** with:
   - Desktop development with C++ (`MSVC v143`)
   - C++ MFC (x86 & x64) + C++ ATL (x86 & x64)
   - Windows 11 SDK (`10.0.26100.0`)
   - Python 3.10 on PATH
2. Initialize submodules and prepare Debug-only libraries once (in `x64 Native Tools Command Prompt for VS 2022`):
   ```bat
   git submodule update --init --recursive
   cd ..
   mkdir Libraries ThirdParty
   NightGram\Telegram\build\prepare\win.bat skip-release
   ```
3. Configure once:
   ```bat
   cd NightGram\Telegram
   configure.bat x64 -D TDESKTOP_API_ID=2040 -D TDESKTOP_API_HASH=b18441a1ff607e10a989891a5462e627
   ```
4. Incremental rebuild after any C++ edit (~5–25s):
   ```bat
   cmake --build out --config Debug --target Telegram --parallel
   ```
   *(Any JS automation script changes require **0s** rebuild — just type `.reload` in any chat!)*

### Option B: Free Public GitHub Actions Cloud Build (No Local VS Install Needed)
1. Push this repo to `https://github.com/VantaStealth/NightGram---Custom-Telegram-Client`.
2. In GitHub → **Actions** → **Build NightGram Desktop (Windows x64)** → **Run workflow** (`Debug` or `Release`).
3. Download the `NightGram-win64-<config>.zip` artifact when done!
   *(Optional: add `TDESKTOP_API_ID` and `TDESKTOP_API_HASH` as repository secrets if using your own Telegram API keys.)*
