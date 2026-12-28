# Logos Blockchain node on Windows (Basecamp) — user guide

**What it is:** an unofficial Windows build of the Logos Blockchain testnet node, packaged as two
plugins for **Logos Basecamp**. The node runs inside Basecamp: no WSL, no admin rights, no terminal.
You get the node, PoW mining, a wallet (transfer, LEZ bridge, inscriptions) and a block explorer.
Maintainer: OPDE. Not an official Logos or Basecamp release.

> Unofficial Windows build, not an official Logos release.
> **Do not install the "blockchain" node from Basecamp's official catalog on Windows** — it has no
> Windows version and fails with *"Package does not contain variant for platform windows-x86_64"*.
> Always use the two files below.

## 1. Download (two files)

| What | File to download | Where |
|---|---|---|
| Node (module) | `blockchain_module-0.4.2-windows-x86_64.lgx` | [v0.4.2-windows.2](https://github.com/yayguru/logos-blockchain-module/releases/tag/v0.4.2-windows.2) (current Latest; also listed on [module releases](https://github.com/yayguru/logos-blockchain-module/releases)) |
| App (UI) | `blockchain_ui-0.4.1-windows-x86_64.lgx` | [v0.4.1-windows.4](https://github.com/yayguru/logos-blockchain-ui/releases/tag/v0.4.1-windows.4) (current Latest; also listed on [UI releases](https://github.com/yayguru/logos-blockchain-ui/releases)) |

Each UI release says which module it needs. You also need **Logos Basecamp** for Windows, the newest version you can get: this build was tested on **0.4.0, 0.4.1 and 0.4.2-rc.1**
([0.4.2-rc.1 setup](https://github.com/logos-co/logos-basecamp/releases/tag/pre-release-488dfe4-1610), installs per user to `%LOCALAPPDATA%\Programs\Logos Basecamp`).
The one-click installer installs it for you and never downgrades an installed Basecamp.
The module is the Logos testnet node **0.4.2** (upstream logos-blockchain 0.4.2) with the Windows fixes.
UI `0.4.1-windows.4` (the same package file as `0.4.1-windows.3`, with the updated one-click installer) is the official Blockchain app UI 0.4.1 plus the Windows additions (same app as `0.4.1-windows.1`);
it goes with module `v0.4.2-windows.2`.
Optional: check a download against the release's `SHA256SUMS`:

```powershell
Get-FileHash .\blockchain_ui-0.4.1-windows-x86_64.lgx -Algorithm SHA256
```

Needs about 3 GB of disk for the chain and about 1–1.3 GB of RAM while running.

**Shortcut:** `LogosBlockchain-installer-windows.zip` (on the newest UI release) does all of
section 2 for you — see [One-click installer](#one-click-installer).

## 2. Install in Basecamp (module first, then UI)

> **Basecamp 0.4.2 (Windows: 0.4.2-rc.1, 10.12.2026):** Package Manager refuses a local package named
> `blockchain_module` or `blockchain_ui` unless Logos signed it ("Uses the name of a Logos package but isn't
> signed by Logos"). This unofficial build is signed with the maintainer's key, so on Basecamp 0.4.2 do **not**
> use **Install Local Package**, **Upgrade** or **Reinstall** for these two files. Packages already installed keep
> working: Basecamp 0.4.2 checks the name only when a package goes through its install dialog.
> Use the [one-click installer](#one-click-installer), **Settings → About → Update now**, or
> `windows/Install-LgxDirect.ps1`, which put the packages in the same folders without that dialog.
> The package names stay `blockchain_module` and `blockchain_ui`: other apps depend on `blockchain_module`
> by that name.

1. Put each `.lgx` in its **own new empty folder** (the file names never change between versions,
   so this stops the file dialog from picking an old copy).
2. Basecamp → **Package Manager → Install Local Package** → pick the **module** `.lgx`.
3. Same again for the **UI** `.lgx`.
4. The first time you install this unofficial build, Basecamp warns that the package is signed by a
   publisher you don't trust yet, and offers **Trust & install** or **Trust & upgrade**.
   That is expected for **this** build only: the files are signed with the maintainer's own key
   (the signer name shown in Basecamp is "yayguru"), not by Logos. Press **Trust & install** / **Trust & upgrade**.
   Do not Trust a package from any other or unknown signer.
   After this signer is trusted, later updates use **Upgrade**, **Reinstall**, or **Settings → About → Update now**.
5. If Windows Firewall asks about `logos_host.exe`, Cancel is fine; outgoing connections still work.

   On Basecamp 0.4.2, steps 2–3 are refused (see the note above). Download `logos-blockchain-update.json` and `logos-blockchain-update.sig` from the UI release alongside the `.lgx` files and unpack them with Basecamp closed:

   ```powershell
   powershell -NoProfile -ExecutionPolicy Bypass -File .\windows\Install-LgxDirect.ps1 -UserDir "$env:APPDATA\Logos\LogosBasecamp" -ModuleLgx .\blockchain_module-0.4.4-windows-x86_64.lgx -UiLgx .\blockchain_ui-0.4.1-windows-x86_64.lgx -ManifestFile .\logos-blockchain-update.json
   ```

   Alternatively, verify against the release's `SHA256SUMS` by passing `-Sha256 blockchain_module=<sha256>,blockchain_ui=<sha256>` instead of `-ManifestFile` (for local developer builds only, pass `-AllowUnsigned`).

## 3. First start

Open **Blockchain** in Basecamp.

* **You already ran a node before (LogosMiner / CLI):** choose **Use an existing config** and pick your
  existing `user_config.yaml` (for example `C:\LogosMiner\data\user_config.yaml`). The `keystore.yaml`
  and `state\` next to it are reused: **same keys, same balance, no new sync.**
* **Brand-new user:** choose **Start a new node**. It creates new keys and a config in a folder you pick,
  then syncs the chain (takes a while). Never do this on a PC that already has a node — you would get a
  second identity and a second copy of the chain.

Press **Start Node**. The header goes *Starting → Bootstrapping → Online*. After a restart the node can
stay in *Bootstrapping* for up to an hour (the network's normal waiting period); that is not an error.

## 4. Back up your keys (do this first)

`keystore.yaml` is the only thing that cannot be replaced. Lose it and the coins on those keys are gone.

**Settings → Back up your keys → Save keystore backup.** The folder field is already filled with
`Documents\LogosBackups`, so one click is enough. The app writes `keystore-backup-YYYYMMDD.yaml` there,
reads it back and checks it is byte-identical to the original (size + SHA-256), then shows the full path
and a **Show in folder** button. You never type a file name.
To save somewhere else (a USB stick or a cloud-synced folder is best), open that folder in Explorer, click
the address bar, copy the path, paste it into the field and press **Save keystore backup** again.
The folder is created if it does not exist. The red *"Back up your keys"* banner on the Node tab disappears
after a verified backup.
If you created the built-in LEZ account, press **Save LEZ key backup** too (same folder, `lez-account-backup-YYYYMMDD.json`).
Never share these files with anyone.

## 5. Mining

* **Start mining / Stop mining** — header button or the **Mining** tab.
* **Threads:** Mining tab → −/+ → **Apply**. Applies to the running node immediately (module windows.5+)
  and is saved to `user_config.yaml`.
* Mining needs the node to be *Online*. Auto-claim collects mined PoW tickets for you; the Mining tab
  shows how many are ready.

## 6. Stake, in plain words

* There is **no separate staking wallet and nothing to "stake" by hand.** Your wallet's coins (notes)
  *are* your stake. Once a note has aged (about 3.5 hours after it arrived), the node automatically enters
  it in the leader lottery every slot.
* The **Node tab** bar shows this track: *Funded → Aged → Proposing → Earning (stake)*.
  * **Waiting for a slot** = your aged stake is in the lottery; nothing won right now. Normal. With a small
    stake (under ~1 token) wins are rare.
  * **Earning** shows only while the node holds an **unclaimed leader voucher** (it just won a slot).
    After the voucher is claimed it goes back to *Waiting for a slot*.
* This runs whether or not mining is on. **Mining** (PoW, uses CPU) and **stake** (uses aged coins, almost
  no CPU) are two separate ways to earn. The Node tab's *Ready to Claim* = leader vouchers;
  the Mining tab's *Ready to claim* = PoW tickets.

## 7. Updating to a new version

**Since UI `v0.4.0-windows.2`: Settings → About → *Update now*** (or the *Update available* banner) (see [One-click update](#one-click-update)).
The manual way below still works and is needed once, to get from 0.3.x to 0.4.0.

Your config, keystore and chain live in your node folder (e.g. `C:\LogosMiner\data`). Installing packages
never touches them — but **back up `keystore.yaml` first anyway** (section 4).

* **Only the UI changed** (the release says the module is unchanged): just **Reinstall** the UI `.lgx`.
  The node keeps running.
* **Module changed too:**
  1. **Stop Node**
  2. Package Manager → **Reinstall** the module `.lgx`
  3. **Reinstall** the UI `.lgx`
  4. **Start Node** (with *Use the existing config* — never *Start a new node*)

  About one minute offline; same keys and stake afterwards.
* *Resume after restart* (Settings, on by default) restarts the node and mining by itself when Basecamp
  loads again. Pressing **Stop Node** yourself turns that off until you start it again.

## 8. Troubleshooting

| Symptom | Fix |
|---|---|
| "Package does not contain variant for platform windows-x86_64" | You installed from the official catalog. Use the `.lgx` files from the releases above instead. |
| Install dialog picks an old file | Put the new `.lgx` in a new empty folder |
| Node starts syncing from zero | Settings → Config must point at your existing `user_config.yaml` |
| Stuck on *Bootstrapping* after a restart | Wait up to 1 hour (normal waiting period) |
| Stuck on *Stop Node* after a reinstall | Click once more; it reconciles to *Start Node* |
| Keystore backup asks for a file name / Save stays greyed | Fixed in UI windows.14: Settings → **Save keystore backup** (no file dialog any more) |
| `os error 1314` in logs | Use module windows.2 or newer |
| Memory slowly grows | Use module windows.2 or newer (leak fix) |
| Node falls behind the network and stays behind (testnet 0.4.0) | Use module `v0.4.0-windows.2` / UI `v0.4.0-windows.3` or newer (sync fix: block download timeout, failed downloads retried from another peer) |
| Inscribe or Channel Withdraw fails with `tx_fee(N) exceeds max_tx_fee(M)` | Use UI `v0.4.0-windows.4` or newer. It sends an explicit fee limit (twice the estimate), retries once with a higher limit if the fee still moved, and has an optional **Max fee** field |

## One-click update

Since UI `v0.4.0-windows.2` the app updates itself (windows.1's updater could not quit Basecamp 0.4.0; install windows.2 once by hand). **Settings → About** shows the installed versions and
checks the newest release when you open Settings (or press **Check for updates**). If there is a newer one,
press **Update now**. That is the only click. What happens next:

1. A small updater (`Update-LogosBlockchain.ps1`, shipped inside the UI package) downloads
   `logos-blockchain-update.json` from the newest [UI release](https://github.com/yayguru/logos-blockchain-ui/releases/latest)
   and checks its RSA signature against the key built into the updater. Anything not signed by the maintainer
   is refused before a single file is touched.
2. It downloads the new module and UI `.lgx` (only from `github.com/yayguru/...` release links) and checks size,
   SHA-256 and the package's own root hash against the signed list.
3. It quits Basecamp normally through its tray menu (the same as right-click on the Logos Basecamp icon next to
   the clock → **Quit**; closing the window only hides Basecamp to the tray). It waits and never kills it.
   Basecamp stops the node on the way out (if the node does not stop within Basecamp's own time limit, Basecamp
   ends it; the chain database recovers by itself on the next start).
4. It moves the old packages to `<user dir>\backups\` (the last two are kept), puts the new ones where
   Basecamp's **Reinstall** would, and starts Basecamp again with the same user directory.
   If anything fails, the old packages are put back.
5. Open the **Blockchain** app: *Resume after restart* starts the **same** node again (one node, same config, keys
   and chain) and turns mining back on if it was on. Basecamp 0.4.0 loads the node only when the Blockchain app is opened.

Your node folder (config, `keystore.yaml`, chain) is never read or changed by the updater, and nothing is added to
Basecamp's trusted-publisher list. Log: `<user dir>\BlockchainUI\update.log`.
It needs *Resume after restart* to be on (the default) for the node to come back by itself; otherwise press
**Start Node** after the restart.

## One-click installer

`Install-LogosBlockchain.cmd` (inside `LogosBlockchain-installer-windows.zip` on the UI release, source in `windows/`):
installs the newest tested Basecamp (0.4.2; official setup, pinned sha256) if Basecamp is missing or older, and leaves a Basecamp that is
the same or newer alone (it never downgrades or reinstalls it). It then downloads both packages and checks their sha256,
writes them straight into Logos Basecamp's standard default profile (`%APPDATA%\Logos\LogosBasecamp\modules\` and `plugins\`, the same layout as Basecamp's **Reinstall**, and the only way that works on Basecamp 0.4.2), backs up older copies to `<user dir>\backups\`,
and starts official Logos Basecamp normally (no extra desktop folders or custom shortcuts). Close Basecamp first.
It never creates keys, never touches `module_data` / wallets / configs, and never touches Basecamp's trusted-publisher list.
Options: `-UserDir <dir>`, `-ModuleLgx <file>` / `-UiLgx <file>`, `-Latest` (ask GitHub for the newest Basecamp Windows setup; used only if newer than the tested one and GitHub lists its sha256), `-DryRun`, `-NoLaunch`.

Signer key (both packages):
`did:jwk:eyJjcnYiOiJFZDI1NTE5Iiwia3R5IjoiT0tQIiwieCI6InRpMUIwVG5nODRHTU5wTThCOXNsZmZUSmdJWVJMWHlsNVppOFBiQ2daMW8ifQ`

---

## Wallet reference

Use the **Wallet** tab. Every action shows a review screen with the exact amount in base units
and the estimated fee. Nothing is sent until you tick the confirmation box and press Confirm.

| Section | What it does | Notes |
|---|---|---|
| Accounts | Lists the keys in your keystore and their balances | Read only |
| Transfer | Sends tokens to a 64-hex wallet address | Fee about 2,300 base units |
| LEZ Bridge | Deposits tokens to a LEZ public account through the bridge channel | Fee about 4,200 base units. The page detects the LEZ version (0.3 or 0.4) first, see *LEZ 0.3 and 0.4* below. |
| Inscribe | Writes a short text, or an image (PNG/JPEG/GIF/WebP up to 512 KB, windows.13+), into your own inscription channel | Press *Estimate fee* first (about 3,900 base units for 42 bytes of text). Optional **Max fee** (windows.4+): the most you allow; empty = twice the estimate. The channel key is `inscribe_key.json` next to your config. |
| Others › Channel Deposit | Moves whole notes into a *channel* (an app's own lane on the chain, e.g. the LEZ bridge) | Advanced; most users never need it. The selected notes are used **in full**, and only the holder of that channel's key can withdraw them back. |
| Others › Channel Withdraw | Releases notes deposited in **your** channel back to normal spendable notes | Needs that channel's key file (default `inscribe_key.json`), the channel id and the note ids. Press *Estimate fee* first. Fee about 3,900 for one note. |
| Others › SDP | Service Declaration Protocol: status, declarations, snapshot, plus declaration/activity/withdrawal forms | **A declaration locks a stake note of at least 1 token (1,000,000,000 base units) and registers you as a Blend provider.** If the declaration uses the node's own Blend keys, the node switches to Blend *core* mode. It must then be reachable from the internet on the declared UDP/QUIC locator, which needs port forwarding and a firewall rule. It also does proof and cover-traffic work. Do not declare from a PC behind NAT. Activity needs a real Blend activity proof. Withdrawal unlocks the stake one epoch after the withdrawal takes effect. There is no slashing. Mining does not need SDP. |

**Others** (windows.5+) is an unfoldable entry in the left menu (`+` / `−`, folded by default, the choice is remembered). It holds Channel Deposit, Channel Withdraw and SDP, which most people never use.

1 token = 1,000,000,000 base units ("lepta").

### Wallet accounts (windows.16+, needs module windows.6+)

- **Wallet › Accounts** is one scrolling page: balances in LGO, short address with copy, **Receive** (address + QR code) and **Rename** (display name only; keys are not touched).
- **+ New account** backs up `keystore.yaml`, `user_config.yaml` and `lez_account.json` to `Documents\LogosBackups` (verified), adds one new key through the module (`wallet_create_account`: never replaces an existing key, keeps every tracked key and auto-claim target, restores both files on any error), backs up the keystore again. Since windows.17 there is no restart prompt: the address can receive at once and the account is listed right away with an *activates on next node start* badge. The node (0.3.4) only learns keys when it starts, so until its next natural start the app reads transfers paying the new account off the block stream and shows them on its card. If something arrives and the node keeps running until its restart backfill could no longer reach that block (about 9.5 h, measured by LIB), the app restarts the node once by itself about an hour before, and mining resumes; **Apply now** does it at once.
- **Node › Stake** is the *aged* stake (notes in the current epoch snapshot), not the balance. A send spends whole notes and its change is a new note, so a small send can lower Stake by much more than the amount until the next epoch; the caption shows the difference as *+X ageing*.
- Settings › **About** shows the UI build, the module it needs and the config in use.

### LEZ 0.3 and 0.4 (windows.15+)

LEZ 0.4 changed what a bridge deposit has to carry to name its recipient:

* **LEZ 0.3** expects the recipient's 32-byte **account id**.
* **LEZ 0.4** (the public testnet `https://testnet.lez.logos.co/` runs it) expects 35 bytes: `01 00 00` + a 32-byte **key commitment**,
  `SHA-256("/LEE/v0.3/KeyCommitment/Schnorr/" || public key)`. The LEZ **account id** is derived from that commitment (not the same id as under 0.3).
  The release candidates (rc1-rc3) used `01 00` + public key (34 bytes); the final LEZ **skips** that form, so the tokens stay locked in the channel.
  Builds before windows.5 sent that older form and derived the old account id: such deposits were not credited (see *Stuck deposits* below).
* Credit comes after the L1 block is **final** (LIB passes its slot), which can take hours. It does not come minutes after the block.

Each version ignores the other's format, and the tokens then stay locked in the channel.
So LEZ Bridge asks the LEZ RPC which version it runs before it builds a deposit, and shows the version, RPC and channel.
If it cannot tell, it builds no deposit. For 0.4 it also reads the recent final L1 blocks, takes the LEZ recipients of deposits in the 35-byte form,
and only builds your deposit if at least one of them is credited on LEZ (your node must be synced; otherwise the page says why and builds nothing).
Your built-in LEZ account works with both versions; its id is now the 0.4 id. A `lez_account.json` made by an older build is still accepted (same key).
**Sending to someone else's LEZ account on 0.4 (UI windows.6+).** Paste their **account id** or their **public key**:
* **Public key** (64 hex, the `pk` of `wallet account get --keys -a Public/<account id>`): always works. The page shows the account id that key gives; check it is the address you were given.
* **Account id** (base58, ~44 characters): the id is a hash, so the key commitment a deposit needs cannot be computed from it. But every earlier bridge deposit to that account carries the commitment on L1. The page reads the LEZ bridge deposits of final L1 blocks in the background (small slices through your node, kept between runs; back to the start of the LEZ 0.4 channel, about 2.5 days of slots on 2026-12-03, first run a few minutes), finds a deposit whose commitment gives **exactly** that id, and reuses it. While it reads, it says so and checks again by itself.
* If the account exists on LEZ but no bridge deposit to it is on L1 (it was funded inside LEZ), or it has **never been credited** at all, the page says so and asks for the public key. It never falls back to the old 0.3 form, which would lock the tokens.
The **LEZ RPC** field can point the page at another sequencer: https anywhere, or plain http to `localhost` / `127.0.0.1` only. Leave it empty for the public testnet.

**One deposit at a time.** A second deposit started while the first is still in the node's mempool can pick the same funding note and is dropped as a double spend.
The page therefore does not start a new deposit while one sent from it is not yet in a block (it says so; press *Forget* in the tracker if the node dropped it).

#### Stuck deposits (windows.4 and older)

A deposit with 34-byte metadata, or one to the old-style account id, is accepted on L1 but never credited. The tokens sit in the LEZ channel.
Recovering them needs the recipient key and the LEZ side; this build does not touch them.

### UI 0.4.1-windows.4: installer for Basecamp 0.4.2, never downgrades Basecamp

Same app and same package file as windows.3. Only the one-click installer changed: it installs the newest tested Basecamp (0.4.2-rc.1) when Basecamp is missing or older and leaves a Basecamp that is the same or newer alone (before, it also replaced a newer Basecamp with 0.4.0). It writes the two packages straight into the user folders, which is what works on Basecamp 0.4.2 (Package Manager there refuses the names `blockchain_module` and `blockchain_ui` unless Logos signed them). Tested on Windows 10 x64 with Basecamp 0.4.2-rc.1: those two refusals, packages installed on 0.4.0 still loading after the upgrade to 0.4.2, a fresh direct install loading the module and the app, and **Update now** swapping a package. Nothing was started on a real node config.

### UI 0.4.1-windows.3 + module 0.4.2-windows.2: module logging no longer blocks

The app is unchanged from `0.4.1-windows.1`; only its build number changed, so that **Update now** installs the new module.
Module `v0.4.2-windows.2` writes its log lines through a bounded queue and one logger thread. Before, a stderr pipe that nobody drained could block the module's own threads in `fprintf`, and the app showed "No response from the node" for hours while the node kept running. Same node 0.4.2. Keys, config and the chain database carry over.

### UI 0.4.1-windows.2 + module 0.4.2-windows.1: node 0.4.2

The app is unchanged from `0.4.1-windows.1`; only its build number changed, so that **Update now** installs the new module.
Module `v0.4.2-windows.1` is upstream node **0.4.2** (upstream changes: faster bootstrap and a bound on the RAM used during sync)
plus the Windows fix for the node going silent: the module no longer waits forever on the node, so the app keeps updating.
Keys, config and the chain database carry over. If Basecamp does not close within 10 minutes, quit it from Task Manager and run Update now again.

### UI 0.4.1-windows.1: official 0.4.1 merged

The official Blockchain app UI 0.4.1 (tag `0.4.1`, logos-blockchain/logos-blockchain-ui `317d288`) is merged in:

* **Auto-claim from the Mining tab**: *Set up* opens the targets editor there; each target row names the account that gets paid. The manual claim box is hidden while auto-claim is on.
* **Reset the database from the app**: Settings › *Reset the database* › **Reset and restart**, or the Node page when the database fails.
  A confirmation names the folder. The app stops the node, deletes only that `db*` folder and starts the node again (it re-syncs from peers; unclaimed PoW tickets are lost).
  The Windows build adds checks: it deletes only if every file in the folder is a RocksDB file and `CURRENT` is there, and it moves the folder aside first, so a file still held open on Windows means *nothing* is deleted.
  The old windows.13 *Reset database* switch is replaced by this.
* **Dashboard: Total stake** across all keys (no single address any more); the Windows *+X ageing* hint stays.
* **Clearer errors**: config problems say how to get going again; the app says when the node stopped on its own.
* Balances, notes and account order display correctly (accounts are picked by address, not by row).

Same node: module `v0.4.0-windows.2` (official blockchain_module 0.4.0) — no module update. Not related to the 7 December network upgrade.

### LEZ Send (UI 0.4.0-windows.8+, LEZ 0.4 only)

**Wallet › LEZ Send** moves LGO from your built-in LEZ account to any **public** LEZ account, inside LEZ (no L1 deposit).
Four steps, each with its own colour: green done, orange ready / current, yellow waiting, red error.

1. **To**: paste `Public/<account id>` or the id alone (base58, 32 bytes). The page checks it on LEZ (`getAccount`).
   *Private/...* ids and your own id are refused.
   An account that has **never been credited** does not exist on LEZ yet. LEZ only creates it if the transaction carries the account's **initial key**
   (`wallet account show` prints it: 66 hex starting `00`; a 64-hex public key also works).
   The page asks for it and checks that it gives exactly that id; if an earlier bridge deposit to the id is on L1 it takes the key from there.
   Without the key it does not let you send: LEZ would reject the transfer and still charge the fee.
2. **Amount** in LGO. **Max** = balance minus the highest fee. The page shows *Fee ≈ X · up to Y*.
3. **Review**: amount, the full canonical `Public/<id>`, fee, and a confirm switch. **Sign and send** signs on this PC.
4. **Sent**: the transaction hash (copy), then *pending* → *applied* (green) or *reverted* (red, fee charged), from `getTransactionReceipt`.

How it is built: the same public `native_token` *Transfer* the LEZ 0.4 wallet sends (BIP-340 Schnorr, one signer, the signer's next key,
`gas_limit 0`, `tip 0`). The fee is the transaction size in bytes × the storage base fee (about 590 bytes × 8 = 4.7k lepta today).
`max_fee` = bytes × the storage fee ceiling five blocks ahead. The key in `lez_account.json` signs the first transaction;
later ones use keys derived from it the same way the LEZ wallet derives them. Nothing about the key is logged or shown.
The `wallet account import public --secret` command of the 0.4 CLI derives a **different** account from the same hex, so do not import `lez_account.json` there.
Setting `LOGOS_LEZ_SEND_DRYRUN=1` before Basecamp starts signs and shows the hash but submits nothing (for testing).

### LEZ deposit tracker and inscription history (windows.10+)

Basecamp does not let UI plugins use the network (*"sandboxed ui_qml modules may not use the network"*).
So both features read the chain **through the blockchain module** (`getCryptarchiaInfo`, `getBlock`), not over HTTP.
In windows.9 they used HTTP and were blocked inside Basecamp; windows.10 fixes this.

* **LEZ Bridge → Deposit tracker** follows every bridge deposit through four steps:
  *Sent → In an L1 block → Final on L1 → Credited on LEZ*.
  Since windows.5 it finds the block by the note the deposit spends (the module's answer has no transaction hash), walking back from the tip (up to 900 blocks per check),
  and says when the node holds the transaction but no block has it yet, or when the node dropped it.
  It shows how many slots are left until that block is final (LIB).
  Since windows.11 the last step is automatic: the UI backend (C++, outside the QML sandbox) asks the LEZ RPC
  (`https://testnet.lez.logos.co/`, method `getAccountBalance`, HTTPS only, nothing else) for the account balance.
  It records the balance when you send, and marks the deposit *Credited* once the balance has grown by at least the amount
  (the live LEZ credits only after L1 finality). You can still press **Mark credited** yourself.
  New deposits are added automatically. To follow an older deposit, enter its tx hash, amount, LEZ account and the L1 slot.
  The list is kept in `blockchain_ui_lez_tracker.ini` and survives restarts. It only reads data and never sends anything.
* If the channel field holds anything other than the LEZ bridge channel,
  the bridge screen says *"To channel …"* instead of LEZ. Nothing credits a LEZ account in that case.
  Only the holder of that channel's key can withdraw the note again.
* **Inscribe → Inscription history** shows what your channel has written on chain, newest first.
  The channel id is filled from your default inscribe key when the screen opens.
  *Scan recent* reads the last 100 blocks; *Scan older* continues 100 blocks further back each time. (windows.5: every inscription gets its own row; before, rows were keyed by a missing hash and collapsed into one.)
  It reads from your own node only.

### Decimal separator

Amount fields accept **both** `.` and `,` as the decimal mark (`0.5` = `0,5`). This matters on Russian, German and similar locales.
Do not use thousands separators: `1.234,5` is rejected as ambiguous.
You can enter at most 9 decimals. The field shows the exact base-unit value, and Review stays disabled until the amount is valid.

### Error messages

Errors are shown in plain words, with the raw node message after "Details:":
* *The node is not reachable right now* means you should Start Node and wait for Online.
* *Not enough funds* shows what is available in tokens and base units.
* *That address is not valid* means a wallet address is 64 hex characters and a LEZ account is base58.
* *The fee would be higher than the maximum you allowed* means you should raise Max fee or try later.

## Technical details: updates and auto-resume

* **Since UI windows.12 + module windows.4, reinstalling the UI keeps the node running** when *Resume after restart* is on.
  The new UI finds the running node and shows it as Running. (Basecamp also tears the UI down when you open another section,
  for example Package Manager; that no longer stops the node either.) When Basecamp quits, the module stops the node.
  With older packages, reinstalling the UI stopped the node.
* With *Resume after restart* on, the **module** also remembers the last config and whether mining was on
  (`autostart.json` in its module data folder). When Basecamp loads the module again it starts the node with that
  same config and turns mining back on once the node is Online. **Stop Node** clears this.
* Since UI `v0.3.5-windows.8` the UI has **Resume after restart** (Settings, on by default).
  It remembers that the node was running, which config it used, and whether mining was on,
  in `blockchain_ui_resume.ini` in Basecamp's config folder.
  When the UI loads again it starts the node with the **same existing config** and re-arms mining once the node is synced.
  It never creates a new node. It waits about 10 s first. It does nothing if the config changed,
  or if a resume was tried in the last 2 minutes. (It also checks whether something already answers on `127.0.0.1:8080`,
  but inside Basecamp that check is blocked by the sandbox, so it only helps outside Basecamp.
  A second node on the same ports would fail to bind rather than run twice.)
  If you press **Stop Node** yourself, nothing is resumed.
* Turn the switch off if you want the node to stay stopped after an update.
* Updating the **module** package replaces `logos_blockchain.dll`. Stop Node first; Reinstall then works
  without Module Inspector (tested with module windows.4 → windows.5).
* Your config, keystore and chain state live in your node folder, for example `C:\LogosMiner\data`.
  Package installs never touch them. Back up `keystore.yaml` and `inscribe_key.json`, and never share them.

