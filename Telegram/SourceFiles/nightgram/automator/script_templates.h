#pragma once

namespace NightGram::Automator {

inline constexpr auto kNightGramDts = R"DTS(// NightGram Desktop Automator & Extension API Definitions (ES2023 / QuickJS-ng)
// Drop or edit any .js script/extension in tdata/nightgram/scripts/ — NightGram auto hot-reloads it live!

interface NightGramScriptMeta {
  name: string;
  version?: string;
  description?: string;
  author?: string;
}

interface NightGramSendOptions {
  replyTo?: number;
  silent?: boolean;
  scheduleSeconds?: number;
}

interface NightGramChat {
  id: string;
  title: string;
  username: string;
  type: "user" | "group" | "channel" | "unknown";
  isArchived: boolean;
  isMuted: boolean;
  unreadCount: number;
}

interface NightGramMe {
  id: string;
  firstName: string;
  lastName: string;
  username: string;
  isPremium: boolean;
}

interface NightGramMessage {
  chatId: string;
  chatTitle: string;
  chatType: "user" | "group" | "channel" | "unknown";
  msgId: number;
  senderId: string;
  senderName: string;
  senderUsername: string;
  text: string;
  isOutgoing: boolean;
  isReply: boolean;
  replyToMsgId: number;
  hasMedia: boolean;
  fileName: string;
  fileSize: number;
  timestamp: number;
  reply(text: string, options?: NightGramSendOptions): void;
  send(text: string, options?: NightGramSendOptions): void;
  react(emoji: string): void;
  pin(silent?: boolean, pmOneside?: boolean): void;
  unpin(): void;
  archive(): void;
  unarchive(): void;
  mute(seconds?: number): void;
  unmute(): void;
  del(revoke?: boolean): void;
}

interface NightGramCommandContext {
  command: string;
  args: string[];
  rawArgs: string;
  chatId: string;
  chatTitle: string;
  replyToMsgId: number;
  send(text: string, options?: NightGramSendOptions): void;
  reply(text: string, options?: NightGramSendOptions): void;
  sendFile(localPath: string, caption?: string): void;
  sendFolder(folderPath: string, caption?: string): void;
  sendGif(queryOrIndexOrPath: string | number, replyToMsgId?: number): void;
  pin(msgId?: number, silent?: boolean, pmOneside?: boolean): void;
  unpin(msgId?: number): void;
  archive(): void;
  unarchive(): void;
  mute(seconds?: number): void;
  unmute(): void;
  react(emoji: string, msgId?: number): void;
  toast(text: string): void;
}

interface NightGramDraftContext {
  chatId: string;
  chatTitle: string;
  text: string;
  replyToMsgId: number;
}

interface NightGramThemeAPI {
  setColor(paletteKey: string, hexColor: string): boolean;
  setBubbleRadius(px: number): void;
  setWideMultiplier(multiplier: number): void;
  setAvatarCorners(px: number): void;
  setWindowTitle(title: string): void;
  setWindowOpacity(opacity: number): void;
}

interface NightGramMenuAPI {
  addMessageAction(label: string, handler: (msg: NightGramMessage) => void): void;
  addChatAction(label: string, handler: (chat: NightGramChat) => void): void;
}

interface NightGramHooksAPI {
  /** Return a modified string to replace outgoing text, null/false to block send, or undefined to leave unchanged. */
  onBeforeSend(handler: (draft: NightGramDraftContext) => string | boolean | null | void): void;
  /** Return true to hide a message in chat history (custom JS filter). */
  shouldHideMessage(handler: (msg: NightGramMessage) => boolean): void;
}

interface NightGramStorage {
  get(key: string): string | null;
  set(key: string, value: string): void;
  remove(key: string): void;
}

interface NightGramAPI {
  readonly version: string;
  registerScript(meta: NightGramScriptMeta): void;
  onCommand(name: string, handler: (ctx: NightGramCommandContext) => void): void;
  onMessage(handler: (msg: NightGramMessage) => void): void;

  send(chatId: string | number, text: string, options?: NightGramSendOptions): void;
  reply(chatId: string | number, msgId: number, text: string, options?: NightGramSendOptions): void;
  edit(chatId: string | number, msgId: number, newText: string): void;
  deleteMessages(chatId: string | number, msgIds: number[], revoke?: boolean): void;
  forward(fromChatId: string | number, toChatId: string | number, msgIds: number[]): void;
  sendFile(chatId: string | number, localPath: string, caption?: string): void;
  sendFolder(chatId: string | number, folderPath: string, caption?: string): void;
  sendGif(chatId: string | number, queryOrIndexOrPath: string | number, replyToMsgId?: number): void;

  pin(chatId: string | number, msgId: number, silent?: boolean, pmOneside?: boolean): void;
  unpin(chatId: string | number, msgId: number): void;
  archive(chatId: string | number): void;
  unarchive(chatId: string | number): void;
  mute(chatId: string | number, seconds?: number): void;
  unmute(chatId: string | number): void;
  markRead(chatId: string | number): void;
  react(chatId: string | number, msgId: number, emoji: string): void;
  typing(chatId: string | number): void;

  getCurrentChat(): NightGramChat | null;
  getChat(chatIdOrUsername: string | number): NightGramChat | null;
  getMe(): NightGramMe | null;
  getRecentMessages(chatId: string | number, limit?: number): NightGramMessage[];

  setTimeout(fn: () => void, ms: number): number;
  setInterval(fn: () => void, ms: number): number;
  clearTimer(id: number): void;

  readonly theme: NightGramThemeAPI;
  readonly menu: NightGramMenuAPI;
  readonly hooks: NightGramHooksAPI;
  readonly storage: NightGramStorage;
  toast(text: string): void;
  log(text: string): void;
}

declare const ng: NightGramAPI;
)DTS";

inline constexpr auto kAiScriptingPrompt = R"PROMPT(# NightGram Extensions & Automator — AI Scripting Guide

You are writing a JavaScript (ES2023) extension/automation script for **NightGram Desktop** (custom Telegram client).
NightGram embeds QuickJS-ng inside the app itself — works like browser extensions for Telegram! NO Node.js `require`, NO external APIs, NO OS automation.
Scripts placed or edited in `tdata/nightgram/scripts/*.js` are automatically detected and hot-reloaded live by NightGram's file watcher (no rebuild or manual reload needed).
All automation, UI theming, context menu actions, and message hooks run through the global `ng` object.

## Rules for Generated Scripts
1. Always call `ng.registerScript({ name, version, description })` at the top.
2. Output a single standalone `.js` file with zero external imports.
3. Never use `while (true)` or blocking loops — use `ng.setTimeout` / `ng.setInterval`.
4. Always guard `ng.onMessage` with `!msg.isOutgoing` unless explicitly handling own messages.
5. `chatId` is passed as a string (e.g. `"123456789"` or `"-1001234567890"`).
6. Custom commands are triggered in any chat with the prefix (default `.`, e.g. `.mycmd arg1`).

## Available Global API (`ng`)
### Commands & Message Events
- `ng.registerScript({ name, version, description, author })`
- `ng.onCommand(name, (ctx) => { ... })`
  - `ctx`: `{ command, args, rawArgs, chatId, chatTitle, replyToMsgId, send, reply, sendFile, sendFolder, sendGif, pin, unpin, archive, unarchive, mute, unmute, react, toast }`
- `ng.onMessage((msg) => { ... })`
  - `msg`: `{ chatId, chatTitle, chatType, msgId, senderId, senderName, senderUsername, text, isOutgoing, isReply, replyToMsgId, hasMedia, fileName, fileSize, timestamp, reply, send, react, pin, unpin, archive, unarchive, mute, unmute, del }`

### Browser-Extension Style UI, Theme, Context Menus & Hooks
- `ng.theme.setColor(paletteKey, "#RRGGBB")` — live-recolors any Telegram palette key (e.g. `"windowBgActive"`, `"dialogsBgActive"`, `"msgOutBg"`, `"msgInBg"`, `"historyComposeAreaBg"`, `"windowFg"`)
- `ng.theme.setBubbleRadius(px)` / `ng.theme.setWideMultiplier(mult)` / `ng.theme.setAvatarCorners(px)`
- `ng.theme.setWindowTitle(title)` / `ng.theme.setWindowOpacity(0.4..1.0)`
- `ng.menu.addMessageAction("My Action", (msg) => { ... })` — adds a custom right-click menu button on messages
- `ng.menu.addChatAction("My Chat Action", (chat) => { ... })` — adds a custom right-click menu button on chats
- `ng.hooks.onBeforeSend((draft) => newText | false | null | undefined)` — transform or cancel outgoing text before it sends
- `ng.hooks.shouldHideMessage((msg) => boolean)` — custom JS message filter (return `true` to hide)

### Messaging & Chat Controls
- `ng.send(chatId, text, { replyTo?, silent?, scheduleSeconds? })` / `ng.reply(chatId, msgId, text, opts?)`
- `ng.edit(chatId, msgId, newText)` / `ng.deleteMessages(chatId, [msgId], revoke?)` / `ng.forward(fromChatId, toChatId, [msgId])`
- `ng.sendFile(chatId, localPath, caption?)` / `ng.sendFolder(chatId, folderPath, caption?)` / `ng.sendGif(chatId, queryOrIndexOrPath, replyToMsgId?)`
- `ng.pin(chatId, msgId, silent?, pmOneside?)` / `ng.unpin(chatId, msgId)`
- `ng.archive(chatId)` / `ng.unarchive(chatId)` / `ng.mute(chatId, seconds?)` / `ng.unmute(chatId)` / `ng.markRead(chatId)`
- `ng.react(chatId, msgId, emoji)` / `ng.typing(chatId)`

### Queries, Timers, Storage & UI
- `ng.getCurrentChat()` / `ng.getChat(chatIdOrUsername)` / `ng.getMe()` / `ng.getRecentMessages(chatId, limit)`
- `ng.setTimeout(fn, ms)` / `ng.setInterval(fn, ms)` / `ng.clearTimer(id)`
- `ng.storage.get(key)` / `ng.storage.set(key, strVal)` / `ng.storage.remove(key)`
- `ng.toast(text)` / `ng.log(text)`

Now write a NightGram extension/automation script for the following request:
)PROMPT";

inline constexpr auto kExampleScript = R"EXAMPLE(// Rename this file to remove ".disabled" (so it ends with ".js") and type .reload in any chat!

ng.registerScript({
  name: "NightGram Starter Extension",
  version: "1.1",
  description: "Example browser-style extension: custom menus, text macros, commands (.remind, .gg, .chatid, .neon).",
  author: "NightGram"
});

// 1. Custom message right-click menu item: bookmark any message into Saved Messages
ng.menu.addMessageAction("Save Quote to Saved Messages", (msg) => {
  const me = ng.getMe();
  if (!me) return;
  ng.send(me.id, `📌 From ${msg.senderName} (${msg.chatTitle}):\n\n${msg.text}`);
  ng.toast("Saved quote to Saved Messages!");
});

// 2. Custom chat right-click menu item: instant mute + archive
ng.menu.addChatAction("Silence & Archive", (chat) => {
  ng.mute(chat.id, 0);
  ng.archive(chat.id);
  ng.toast(`Silenced & archived ${chat.title}`);
});

// 3. Outgoing text macro hook: expands ":shrug:" and ":fire:" automatically before send
ng.hooks.onBeforeSend((draft) => {
  if (draft.text.includes(":shrug:") || draft.text.includes(":fire:")) {
    return draft.text
      .replaceAll(":shrug:", "¯\\_(ツ)_/¯")
      .replaceAll(":fire:", "🔥🔥🔥");
  }
});

// 4. Live UI customization command: .neon -> switches accent color + rounded bubbles live!
ng.onCommand("neon", (ctx) => {
  ng.theme.setColor("windowBgActive", "#7C3AED");
  ng.theme.setColor("dialogsBgActive", "#6D28D9");
  ng.theme.setBubbleRadius(18);
  ctx.toast("Applied NightGram Neon Purple accent!");
});

// 5. .chatid -> shows current chat ID
ng.onCommand("chatid", (ctx) => {
  ctx.toast(`Chat "${ctx.chatTitle}" ID: ${ctx.chatId}`);
});

// 6. .gg -> sends a celebratory GIF
ng.onCommand("gg", (ctx) => {
  ctx.sendGif("celebrate", ctx.replyToMsgId || 0);
});

// 7. .remind <seconds> <text>
ng.onCommand("remind", (ctx) => {
  const secs = parseInt(ctx.args[0] || "10", 10);
  const note = ctx.args.slice(1).join(" ") || "Reminder!";
  if (isNaN(secs) || secs <= 0) {
    ctx.toast("Usage: .remind <seconds> <message>");
    return;
  }
  ctx.toast(`Reminder set for ${secs}s`);
  const chatId = ctx.chatId;
  ng.setTimeout(() => {
    ng.send(chatId, `⏰ Reminder: ${note}`);
  }, secs * 1000);
});
)EXAMPLE";

} // namespace NightGram::Automator
