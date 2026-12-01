<div align="center">

# 📺 raidtech-rpc

### Server-side Discord Rich Presence for Jellyfin

**Your friends see what you're watching. Nothing to install. Discord can even be closed.**

![C++17](https://img.shields.io/badge/C%2B%2B-17-00599C?style=for-the-badge&logo=cplusplus&logoColor=white)
![Discord Social SDK](https://img.shields.io/badge/Discord-Social%20SDK-5865F2?style=for-the-badge&logo=discord&logoColor=white)
![Jellyfin](https://img.shields.io/badge/Jellyfin-server-AA5CC3?style=for-the-badge&logo=jellyfin&logoColor=white)
![Authentik](https://img.shields.io/badge/Authentik-SSO-FD4B2D?style=for-the-badge&logo=authentik&logoColor=white)
![Docker](https://img.shields.io/badge/Docker-ready-2496ED?style=for-the-badge&logo=docker&logoColor=white)

</div>

---

## ✨ What it looks like

```
┌────────────────────────────────────────────────────────┐
│  Watching Raidtech                                     │
│  ┌──────────┐                                          │
│  │          │  Dirk Gently's Holistic Detective Agency │
│  │  poster  │  S02E07 · That Is Not Miami              │
│  │          │  10:12 ━━━━━━━━━━━━━━──────────── 40:32   │
│  └──────(◆)─┘                                          │
│          └─ Jellyfin logo · "Raidtech Media Server"    │
└────────────────────────────────────────────────────────┘
                    ▼  user hits pause  ▼
┌────────────────────────────────────────────────────────┐
│  Watching Raidtech                                     │
│  ┌──────────┐                                          │
│  │          │  Dirk Gently's Holistic Detective Agency │
│  │  poster  │  S02E07 · That Is Not Miami              │
│  │          │  ⏱ 0:42  (time since pause)              │
│  └──────(⏸)─┘                                          │
└────────────────────────────────────────────────────────┘
```

Inspired by PreMiD's YouTube presence — except it runs **entirely on the server**.

---

## 🧠 Why

Classic Jellyfin presence tools need a program running on every viewer's PC, next to the Discord
desktop app. That means nothing on phones, TVs or consoles.

`raidtech-rpc` flips it around: the **server** watches Jellyfin sessions and talks to Discord on
each user's behalf through the **Discord Social SDK**. Watch on a TV, a phone or a browser: your
profile updates either way.

---

## 🏗️ Architecture

```mermaid
flowchart LR
    subgraph Viewers["👀 Viewers (any device)"]
        TV["📺 TV / phone / browser"]
    end

    subgraph Server["🖥️ raidtech-rpc (one process)"]
        Poller["⏱️ Session poller<br/>every 5 s"]
        Mapper["🔗 Account mapper"]
        Clients["🎮 Discord SDK clients<br/>one per linked user"]
        Web["🌐 Link page<br/>OAuth callback"]
        Guard["🛡️ Revocation watcher"]
    end

    Jellyfin[("🎬 Jellyfin<br/>/Sessions")]
    Plugin[("📁 TwoFactorAuth<br/>SsoLinks (read-only)")]
    Authentik[("🔐 Authentik<br/>Discord source")]
    Discord(("💬 Discord"))

    TV --> Jellyfin
    Poller --> Jellyfin
    Poller --> Clients
    Web --> Mapper
    Mapper --> Authentik
    Mapper --> Plugin
    Guard --> Plugin
    Guard --> Authentik
    Clients ==>|"Rich Presence"| Discord
    Web <-->|"OAuth2"| Discord
```

---

## 🔗 How an account gets linked

There's no password to type and usually no consent screen: users who already sign in to Jellyfin
with Discord through Authentik have already granted the scopes.

```mermaid
sequenceDiagram
    autonumber
    actor U as User
    participant R as raidtech-rpc
    participant D as Discord
    participant A as Authentik
    participant P as TwoFactorAuth files

    U->>R: Open the page → "Enable my Discord status"
    R->>D: authorize (prompt=none, openid sdk.social_layer_presence)
    D-->>R: code (no consent screen, already granted)
    R->>D: exchange code with client secret (confidential client)
    D-->>R: access + refresh token, Discord user id
    R->>A: who owns this Discord id? (source connection)
    A-->>R: Authentik user uid (= OIDC sub)
    R->>P: which Jellyfin user has SsoLink.Subject == uid?
    P-->>R: Jellyfin user id ✅
    R->>D: SDK client connects → Ready
    R-->>U: "Connected as Raid" + pause / unlink buttons
```

A Discord account with no linked Jellyfin account is turned away with a friendly explanation.

---

## 🎬 Presence lifecycle

```mermaid
stateDiagram-v2
    direction LR
    [*] --> Idle
    Idle --> Playing: playback starts
    Playing --> Paused: pause
    Paused --> Playing: resume
    Playing --> Playing: seek > 15 s / next episode
    Playing --> Idle: stop
    Paused --> Idle: stop

    Idle: 🫥 Nothing shown
    Playing: ▶️ Poster + progress bar<br/>Jellyfin logo badge
    Paused: ⏸️ Poster + "time since pause"<br/>Pause badge
```

| Content | Activity type | Line 1 | Line 2 |
|---|---|---|---|
| 📺 Episode | *Watching* | Series name | `S02E07 · Episode title` |
| 🎞️ Movie | *Watching* | Movie title | Year |
| 🎵 Track | *Listening* | Track title | Artist(s) |

Discord is only contacted when something actually changes, so the 5-second polling stays far below
presence rate limits.

---

## 🛡️ Privacy & safety

- 🔒 **Confidential OAuth client.** The code exchange and token refresh happen on the server, and
  the client secret never leaves it.
- 📁 **Read-only plugin mount.** The TwoFactorAuth files also hold TOTP secrets and recovery codes;
  only `UserId` and `SsoLinks` are read.
- 🔐 **Least-privilege Authentik token.** A service account with a role limited to
  `view_user` + `view_useroauthsourceconnection`.
- ✂️ **Automatic cut-off.** If the Discord link disappears from Jellyfin (checked every minute) or
  from Authentik (every 10 minutes), the session is closed and its tokens are deleted from disk.
- 🧯 **Fail-safe.** An unreadable or empty link folder (broken mount) never triggers mass unlinking.
- ⏯️ **User control.** Each user can pause sharing or unlink from their own page (signed cookie).
- ℹ️ The `sdk.social_layer_presence` scope also covers friend-list permissions on Discord's consent
  screen. This service doesn't use them.

---

## 📦 Requirements

| What | Details |
|---|---|
| 💬 Discord application | **Social SDK enabled**, confidential client, redirect URI `https://<your-domain>/oauth/callback` |
| 🔐 Authentik | Discord source with extra scopes `openid sdk.social_layer_presence`; service account + **API** token |
| 🎬 Jellyfin | A dedicated API key; the JellyfinSecurity / TwoFactorAuth plugin (by ZL154) with an OIDC Discord provider |
| 🧩 Discord Social SDK | Download it yourself, it is **not redistributable** (see below) |
| 🐳 Docker | Compose ≥ 2.17 (for `additional_contexts`) |

### Getting the SDK

Download `DiscordSocialSdk-<version>.zip` from the Developer Portal (*Social SDK → Downloads*) and
extract only these files next to `compose.yaml`:

```
sdk/linux/include/discordpp.h
sdk/linux/include/cdiscord.h
sdk/linux/lib/libdiscord_partner_sdk.so     ← from lib/release/
```

---

## 🚀 Deploy (Docker Compose / Dockge)

The image is **built straight from this GitHub repo**; only the SDK stays local. Your stack folder
contains just:

```
📁 raidtech-rpc/
├── compose.yaml
├── .env              ← from .env.example
└── sdk/linux/...     ← Discord Social SDK
```

```sh
docker compose up -d --build
```

Adjust the `TwoFactorAuth/users` path in `compose.yaml` to your Jellyfin config folder.

🔄 **Updating:** click *Update* in Dockge (or run `docker compose up -d --build`). It fetches the
latest `main`, rebuilds and restarts.

🛠️ **Local build from a clone:**

```sh
docker buildx build --build-context sdk=sdk/linux -t raidtech-rpc .
```

---

## 🧩 Jellyfin plugin (optional)

The **Raidtech RPC** plugin brings the feature into Jellyfin itself:

- 🟣 a floating **Discord button** (bottom right) with a status dot, opening a panel with
  the card preview, *Pause / Resume*, *Hide for 1 h*, *Until tomorrow* and *Unlink*;
- 👤 a **Discord Status** entry at the top of the user's preferences page;
- 👋 a **welcome prompt** for users who haven't linked yet (*Link now*, *Later*,
  *Don't ask again*, remembered server-side across devices);
- 🔗 **one-button linking**, even for password-only users: if Discord isn't linked to the Jellyfin
  account yet, the button first runs JellyfinSecurity's own account-link flow
  (`/TwoFactorAuth/Oidc/LinkBegin`), then chains straight into the presence link.

The script is added to Jellyfin's `index.html` **in memory** as it's served, so no file is modified
and it survives Jellyfin updates. The widget only talks to the plugin's own endpoints
(`/RaidtechRpc/*`, authenticated by the user's Jellyfin session); the plugin relays to the service
with a shared secret, so **Jellyfin tokens never leave Jellyfin**. Links started from Jellyfin
carry a one-time ticket bound to that Jellyfin user: a Discord account belonging to someone else is
rejected.

**Install:** *Dashboard → Plugins → Repositories → +*

```
https://raw.githubusercontent.com/raidoudou/raidtech-rpc/main/plugin-repo/manifest.json
```

Then install **Raidtech RPC** from the catalog, restart Jellyfin, and fill in its settings
(service URL as seen from the Jellyfin server + the `RPC_PLUGIN_SECRET`).

Build a new release: `./plugin/build.ps1 -Version 1.0.1.0 -Changelog "…"` (uses the .NET SDK
Docker image), then commit `plugin-repo/`.

---

## ⚙️ Configuration

| Variable | Default | Purpose |
|---|---|---|
| `DISCORD_APP_ID` | — | Discord application ID |
| `DISCORD_CLIENT_SECRET` | — | Existing client secret (don't reset it if other services share the app) |
| `RPC_PUBLIC_URL` | `https://rpc.raidtech.xyz` | Public URL; the redirect URI is `<url>/oauth/callback` |
| `RPC_ADMIN_KEY` | — | Admin page key + cookie signing key (≥ 16 chars) |
| `RPC_PLUGIN_SECRET` | — | Shared secret with the Jellyfin plugin (≥ 24 chars); empty disables the plugin API |
| `RPC_OAUTH_PROMPT` | `none` | `none` = skip the consent screen when already granted |
| `JELLYFIN_URL` | — | Internal Jellyfin URL (API) |
| `JELLYFIN_API_KEY` | — | Jellyfin API key |
| `JELLYFIN_PUBLIC_URL` | `https://media.raidtech.xyz` | Public URL used for posters |
| `JELLYFIN_POLL_SECONDS` | `5` | Session polling interval |
| `JELLYFIN_OIDC_PROVIDER_ID` | `connect-with-discord` | Provider id in the plugin's `SsoLinks` |
| `AUTHENTIK_URL` | `https://authentication.raidtech.xyz` | Authentik base URL |
| `AUTHENTIK_TOKEN` | — | API-intent token of the service account |
| `AUTHENTIK_DISCORD_SOURCE` | `discord` | Slug of the Discord source |

---

## 🗺️ Endpoints

| Route | Who | What |
|---|---|---|
| `/` | everyone | Enable the status, then pause / unlink |
| `/link` → `/oauth/callback` | everyone | Discord OAuth flow |
| `/api/plugin/*` | Jellyfin plugin | Status, pause, snooze, unlink, link ticket, prompt dismissal (shared secret) |
| `/admin?k=…` | admin | Linked accounts, SDK status, now playing, refresh / unlink |
| `/icon/jellyfin.png` · `/icon/pause.png` | Discord | Small badges shown on the presence |
| `/healthz` | Docker | Health probe |

---

## 🧪 Validated

- [x] Presence shows with **no Discord client running**
- [x] *Watching* activity type
- [x] Linux Social SDK inside a Debian container
- [x] Several Discord clients in one process
- [x] External poster URLs (straight from Jellyfin)
- [x] `prompt=none` linking with no consent screen
- [x] Self-service linking via Authentik → TwoFactorAuth mapping

---

## ⚠️ Known limits

- The card title is always **"Watching \<Discord app name\>"**: the SDK overrides the activity name.
- Discord crops images to a square, so tall posters lose a bit of top and bottom.
- The Social SDK's Linux support is flagged **experimental** by Discord.

---

<div align="center">

Made with ☕ for **Raidtech Media Server**

<sub>Not affiliated with Discord or Jellyfin. The user-facing pages are in French.</sub>

</div>
