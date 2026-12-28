```text
╔══════════════════════════════════════════════════════════════════╗
║    ▀▄        │                                                   ║
║     ▀█▄      │   L O G O S   W I N D O W S   N O D E             ║
║     ▄▀█▄     │   ─────────────────────────────────────────────   ║
║    ▄▀  ▀█▄   │   Unofficial Windows build                        ║
║   ▀▀     ▀▀  │                                                   ║
╚══════════════════════════════════════════════════════════════════╝
```

<p align="center">
  <a href="https://github.com/yayguru/logos-blockchain-ui/releases/latest">
    <img src="https://img.shields.io/github/v/release/yayguru/logos-blockchain-ui?label=UI%20Release&color=f97316" alt="UI Release">
  </a>
  <a href="https://github.com/yayguru/logos-blockchain-module/releases/latest">
    <img src="https://img.shields.io/github/v/release/yayguru/logos-blockchain-module?label=Node%20Module&color=22c55e" alt="Node Module Release">
  </a>
  <img src="https://img.shields.io/badge/Logos%20Node-0.4.4-2563eb" alt="Logos Node 0.4.4">
  <img src="https://img.shields.io/badge/Basecamp-0.4.2-6366f1" alt="Logos Basecamp 0.4.2">
  <img src="https://img.shields.io/badge/Platform-Windows%2010%2F11%20x64-0ea5e9" alt="Windows 10/11 x64">
  <img src="https://img.shields.io/badge/Build-Unofficial%20Windows%20build-64748b" alt="Unofficial Windows build">
</p>

> [!NOTE]
> **Unofficial Windows build** of the Logos Blockchain node (`0.4.4`) and Blockchain app UI (`0.4.1-windows.5`) for **Logos Basecamp** on Windows 10/11 x64.
> Not an official Logos or Basecamp release and not endorsed by the Logos project. Maintainer: OPDE.

---

## Choose Your Setup Path

Pick the option that matches your PC:

<p align="center">
  <a href="#already-have-basecamp">
    <img src="https://img.shields.io/badge/%E2%9C%85%20Already%20have%20Basecamp%20installed%3F-Click%20for%20step--by--step%20guide-22c55e?style=for-the-badge" alt="Already have Basecamp installed?">
  </a>
  &nbsp;&nbsp;
  <a href="#basecamp-not-installed">
    <img src="https://img.shields.io/badge/%F0%9F%9A%80%20Basecamp%20not%20installed%20yet%3F-Click%20for%20fresh%20install%20guide-f97316?style=for-the-badge" alt="Basecamp not installed yet?">
  </a>
</p>

| Component | Version | Repository |
| :--- | :--- | :--- |
| **Logos Basecamp** (official desktop app) | `0.4.2` | [`logos-co/logos-basecamp`](https://github.com/logos-co/logos-basecamp/releases) |
| **Blockchain Node Module** (unofficial Windows build) | `v0.4.4-windows.1` (node `0.4.4`) | [`yayguru/logos-blockchain-module`](https://github.com/yayguru/logos-blockchain-module/releases/latest) |
| **Blockchain UI + One-Click Installer** (unofficial Windows build) | `v0.4.1-windows.5` | [`yayguru/logos-blockchain-ui`](https://github.com/yayguru/logos-blockchain-ui/releases/latest) |

> [!IMPORTANT]
> Do **not** install the blockchain node from Basecamp's built-in catalog on Windows — the official catalog does not include a Windows node binary. Always use the installer below.

---

## Preview

<p align="center">
  <img src="docs/screenshots/node-dashboard.png" alt="Logos Blockchain Node dashboard running inside Basecamp 0.4.2 on Windows" width="880">
  <br>
  <sub><b>Node Dashboard:</b> live sync status, peers, Blend mode, epoch, CPU/RAM/disk usage, and one-click node &amp; mining controls (balances and Peer ID hidden).</sub>
</p>

<p align="center">
  <img src="docs/screenshots/mining-autoclaim.png" alt="Logos Blockchain Mining and Auto-claim tab inside Basecamp 0.4.2 on Windows" width="880">
  <br>
  <sub><b>Mining &amp; Auto-claim:</b> adjust CPU threads on the fly without restarting the node, and enable automatic reward claiming (balances and wallet address hidden).</sub>
</p>

---

<a id="already-have-basecamp"></a>
## ✅ Already have Basecamp installed?

Use this path if **Logos Basecamp** is already installed on your Windows PC.

> **Safe with your existing Basecamp:** The installer upgrades Basecamp to `0.4.2` **only** if your installed Basecamp is older. If you already have `0.4.2` or newer, Basecamp is **never downgraded or reinstalled** — your existing user directory, wallets, and keys stay untouched.

### Step 1 — Close Basecamp
If Logos Basecamp is currently running, close it cleanly so the Windows module files are not locked.

### Step 2 — Run the one-click installer
1. Download **`LogosBlockchain-installer-windows.zip`** from the [latest UI release](https://github.com/yayguru/logos-blockchain-ui/releases/latest).
2. Extract the zip file into any folder.
3. Double-click **`Install-LogosBlockchain.cmd`** (no Administrator rights required).

What the script does automatically:
- Checks your installed Basecamp version (upgrades only if older than `0.4.2`; never downgrades).
- Downloads `blockchain_module-0.4.4-windows-x86_64.lgx` and `blockchain_ui-0.4.1-windows-x86_64.lgx` and verifies their pinned **SHA-256** checksums.
- Installs both packages directly into your standard Logos Basecamp profile (`%APPDATA%\Logos\LogosBasecamp`, `modules/` and `plugins/`), compatible with Basecamp `0.4.2`, without creating extra profiles or desktop shortcuts — keeping your existing wallet, node config, and `module_data` untouched.

> **Upgrading from an earlier `0.4.1-windows.3` or `0.4.1-windows.4` build?** Run the installer once for `v0.4.1-windows.5` (this release rotates the 1-click updater signing key). After that, future releases update with one click inside **Settings → About → Update now**.

### Step 3 — Launch Basecamp and continue
Open **Logos Basecamp** and jump to **[First Run & Daily Use](#first-run)** below.

---

<a id="basecamp-not-installed"></a>
## 🚀 Basecamp not installed yet?

Use this path for a **brand-new Windows 10/11 x64 setup**. You do **not** need WSL, Docker, or Administrator privileges.

### Step 1 — Download the one-click installer
1. Open the [latest UI release](https://github.com/yayguru/logos-blockchain-ui/releases/latest).
2. Download **`LogosBlockchain-installer-windows.zip`**.
3. Right-click the zip → **Extract All…** into a folder (for example, `Downloads\LogosBlockchain-installer`).

### Step 2 — Run `Install-LogosBlockchain.cmd`
Double-click **`Install-LogosBlockchain.cmd`** inside the extracted folder.
- If Windows SmartScreen asks for confirmation, click **More info → Run anyway** (the installer script is open-source in [`windows/Install-LogosBlockchain.ps1`](windows/Install-LogosBlockchain.ps1)).
- The installer automatically:
  1. Downloads and installs the official **Logos Basecamp `0.4.2`** Windows setup (SHA-256 verified).
  2. Downloads and verifies **`blockchain_module 0.4.4+windows.1`** and **`blockchain_ui 0.4.1-windows.5`**.
  3. Installs both packages into Basecamp and prints `Done.` when ready.

### Step 3 — Launch Logos Basecamp
Open **Logos Basecamp** from the Start Menu and follow **[First Run & Daily Use](#first-run)** below.

---

<a id="first-run"></a>
## 🧭 First Run & Daily Use

### 1. Open the Blockchain app & start your node
1. Click the **Blockchain** icon in Basecamp's left sidebar.
2. Choose how to initialize:
   - **New users:** click **Start a new node** (creates a fresh config and wallet keystore automatically).
   - **Existing node users:** click **Use an existing config** and point to your existing `user_config.yaml` *(keep only one node per wallet — never run two nodes with the same keys)*.
3. Click **Start Node**. Within a few seconds, the status switches to **Online** and begins syncing peers and blocks.

### 2. Back up your keys (do this first!)
1. Open the **Settings** tab inside the Blockchain app.
2. Click **Back up your keys → Save keystore backup**.
3. A verified copy of your keystore is saved to `Documents\LogosBackups`. Keep this backup safe offline.

### 3. Enable Mining & Auto-claim (optional)
1. Open the **Mining** tab.
2. Pick how many **CPU threads** to dedicate (you can adjust this live with `-` / `+` and **Apply** without restarting the node).
3. Click **Start mining** to begin searching for PoW tickets.
4. Toggle **Auto-claim** on so earned tickets are claimed automatically before they expire.

### 4. One-click updates
Whenever a new Windows build is published:
1. Open **Settings → About** inside the Blockchain app.
2. Click **Update now** — the built-in updater downloads the signed release manifest, verifies its **RSA-3072** signature and package **SHA-256** checksums, cleanly stops Basecamp, updates the packages, and relaunches Basecamp.

---

## Manual / PowerShell Install (Advanced)

Prefer running from PowerShell directly?

```powershell
# Run the installer script directly (installs Basecamp 0.4.2 if missing/older + both packages):
powershell -ExecutionPolicy Bypass -File .\Install-LogosBlockchain.ps1

# Or install already-downloaded .lgx files directly into Basecamp 0.4.2
# (requires -ManifestFile with its matching .sig from the UI release, or -Sha256 from SHA256SUMS):
powershell -ExecutionPolicy Bypass -File .\windows\Install-LgxDirect.ps1 `
  -UserDir "$env:APPDATA\Logos\LogosBasecamp" `
  -ModuleLgx .\blockchain_module-0.4.4-windows-x86_64.lgx `
  -UiLgx .\blockchain_ui-0.4.1-windows-x86_64.lgx `
  -ManifestFile .\logos-blockchain-update.json
```

Full technical details (ports, mining threads, stake ageing, troubleshooting, and building from source): **[WINDOWS.md](WINDOWS.md)**.

---

## Verification & Security

- Every release includes a **`SHA256SUMS`** file and a cryptographically signed **`logos-blockchain-update.json` + `.sig`** manifest (RSA-3072 SHA-256).
- Both `.lgx` packages are signed with the maintainer's Ed25519 key (`yayguru`, `https://github.com/yayguru`) and can be checked with `lgx verify`.
- Never trust `.lgx` packages from unknown signers, and never share your `user_config.yaml` or keystore files.

---

<details>
<summary>Upstream Developer Documentation</summary>

A QML + C++ backend UI module for the [Logos](https://logos.co) platform that provides a graphical interface to control and monitor the Logos blockchain node. Built with [`logos-module-builder`](https://github.com/logos-co/logos-module-builder) using the `mkLogosQmlModule` pattern (QML frontend + C++ backend with Qt Remote Objects).

</details>
