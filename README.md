# logos-blockchain-ui

A QML + C++ backend UI module for the [Logos](https://logos.co) platform that provides a graphical interface to control and monitor the Logos blockchain node.

Built with [`logos-module-builder`](https://github.com/logos-co/logos-module-builder) using the `mkLogosQmlModule` pattern (QML frontend + C++ backend with Qt Remote Objects).

## Unofficial Windows build — start here

This fork (default branch `windows-0.4.1`) is an unofficial Windows build of the Logos Blockchain node and app
for Logos Basecamp. It is not an official Logos or Basecamp release and is not endorsed by the Logos project.
Maintainer: OPDE.

Latest packages, for Logos testnet v0.4.0: the **module** [`v0.4.2-windows.2`](https://github.com/yayguru/logos-blockchain-module/releases/tag/v0.4.2-windows.2)
(`blockchain_module-0.4.2-windows-x86_64.lgx`, node 0.4.2) and the **UI** [`v0.4.1-windows.4`](https://github.com/yayguru/logos-blockchain-ui/releases/tag/v0.4.1-windows.4)
(`blockchain_ui-0.4.1-windows-x86_64.lgx`). This UI is the official Blockchain app UI 0.4.1 plus the Windows additions;
UI windows.4 is the same app as windows.3 and windows.1 (same package file); it only brings the new one-click installer (Basecamp 0.4.2 support, never downgrades Basecamp).

1. Download those two files from the newest [module](https://github.com/yayguru/logos-blockchain-module/releases) and [UI](https://github.com/yayguru/logos-blockchain-ui/releases) releases,
   or use `LogosBlockchain-installer-windows.zip` from the UI release (it also installs the newest tested Basecamp, 0.4.2-rc.1, if Basecamp is missing or older; it never downgrades).
2. Basecamp → Package Manager → Install Local Package: **module first, then UI**.
   The first time, Basecamp shows **Trust & install** or **Trust & upgrade** for this unofficial package (the signer name shown is "yayguru"). That is expected for **this** build only — it is how the maintainer key is added. Do not Trust a package from anyone else or an unknown signer.
   After this signer is trusted: **Upgrade**, **Reinstall**, or **Settings → About → Update now**.
3. Open **Blockchain**. If you already have a node, choose *Use an existing config* (keep one node — never start a second one). New users: *Start a new node*. Then **Start Node**.
4. **Settings → Back up your keys → Save keystore backup** (saves a verified copy to `Documents\LogosBackups`).
5. Later updates: **Settings → About → Update now** (one click, signed and checked). Manual way: Stop Node → Reinstall module (if it changed) → Reinstall UI → Start Node.

Needs Logos Basecamp 0.4.0 or newer (official setup; tested up to 0.4.2-rc.1). On Basecamp 0.4.2 use the one-click installer or `windows/Install-LgxDirect.ps1` instead of Install Local Package (see WINDOWS.md). The module is the testnet node 0.4.2 (upstream logos-blockchain 0.4.2) with the Windows fixes.

Do **not** install the node from Basecamp's official catalog on Windows: it has no Windows version.
Full guide (mining, threads, stake explained, updates, troubleshooting): **[WINDOWS.md](WINDOWS.md)**.

---

The rest of this README is the upstream developer documentation.

## Features

- Start/Stop blockchain node
- Configure node parameters (config path, deployment)
- Check wallet balances
- Monitor node status and information
- Account management

## Standalone App Quickstart

1. Build and run the app:

```bash
nix run
```

2. Generate a new config using initial peers from the live testnet. See the [⚙️ Initialize Your Node](https://github.com/logos-blockchain/logos-blockchain/releases/latest#-initialize-your-node) section of the latest release notes
> Note that what's shown in the release document is a CLI command.
> For the UI's "Initial peers" field, strip everything but the peer addresses themselves (no quotes, brackets, or commas) and paste one per line.
> 
> Like so:
> ```text
> /ip4/203.0.113.10/udp/3000/quic-v1/p2p/12D3KooWh82pJGF9p7kpzb6eU326EFZf2cDnimbTFVeJtx1qtBmU
> /ip4/203.0.113.10/udp/3001/quic-v1/p2p/12D3KooWNJAEqN76R7PwPfHt3oWb8R6cKvhgyxQdDn53jFrK6wFx
> /ip4/203.0.113.10/udp/3002/quic-v1/p2p/12D3KooW7RJWhvQBQPEjJmki5fhBboGBWRJhmcFkMvrr4Fu3tMSJ
> /ip4/203.0.113.10/udp/3003/quic-v1/p2p/12D3KooW5EdynMEiYSyiWAH9GpcbHpeUzeSQF9ZY6q4x8AhBskUf
> ```

3. Start the node and let it sync. Track progress:

```bash
watch -n1 'curl -s localhost:8080/cryptarchia/info'
```

Compare the `height` with the [block explorer](https://testnet.blockchain.logos.co/web/explorer/).

4. Request funds from the [faucet](https://testnet.blockchain.logos.co/web/faucet/) — copy one of the keys from the UI and paste it there.

5. Once synced, refresh your balance to see your funds.

Leaving the node running for ~3.5 hours allows your tokens to age and become eligible for consensus participation (automatic).

For a video walkthrough, see this [recording](https://drive.google.com/file/d/1hw6rQZnuka3Y_JBpUz0WyLXglTSPiZEc/view?usp=drive_link).

## How to Run

### Standalone (recommended for development)

```bash
# Run directly
nix run

# With local workspace overrides
nix run --override-input liblogos_blockchain_module path:../logos-blockchain-module \
        --override-input liblogos_blockchain_module/logos-module-builder path:../logos-module-builder
```

### In Basecamp

```bash
# Build LGX
nix build .#lgx

# Install into Basecamp's plugin directory
lgpm --ui-plugins-dir ~/Library/Application\ Support/Logos/LogosBasecampDev/plugins \
     install --file result/*.lgx
```

Or from the workspace:

```bash
ws bundle logos-blockchain-ui --auto-local
```

### Build Targets

```bash
nix build            # default — combined plugin + QML output
nix build .#lgx      # .lgx package for distribution
nix build .#install  # lgpm-installed output (modules/ + plugins/)
nix run              # standalone app with blockchain module
nix develop          # enter development shell
```

## Module Structure

```
logos-blockchain-ui/
├── flake.nix                       # mkLogosQmlModule
├── metadata.json                   # Module config (ui_qml type)
├── CMakeLists.txt                  # logos_module() macro
└── src/
    ├── BlockchainBackend.rep       # RemoteObject interface
    ├── BlockchainBackend.h/cpp     # Business logic (extends BlockchainBackendSimpleSource)
    ├── BlockchainPlugin.h/cpp      # Thin plugin entry point
    ├── BlockchainPluginInterface.h # Plugin interface marker
    ├── AccountsModel.h/cpp         # QAbstractListModel for accounts
    ├── LogModel.h/cpp              # QAbstractListModel for logs
    └── qml/
        └── BlockchainView.qml     # QML frontend (+ sub-views)
```

## Configuration

### Blockchain Node Configuration

- **Via UI**: Enter the config path in the "Config Path" field
- **Via Environment Variable**: Set `LB_CONFIG_PATH` to your configuration file path

### QML Hot Reload

During development, set the environment variable to load QML from disk:

```bash
export BLOCKCHAIN_UI_QML_PATH=/path/to/logos-blockchain-ui/src/qml
```

## Dependencies

| Dependency | Purpose |
|---|---|
| Qt6 Core, Gui, RemoteObjects, Declarative | UI framework + IPC |
| [`logos-module-builder`](https://github.com/logos-co/logos-module-builder) | Build system (mkLogosQmlModule) |
| [`logos-blockchain-module`](https://github.com/logos-blockchain/logos-blockchain-module) | Blockchain backend module |

## Related Repositories

| Repository | Role |
|---|---|
| [`logos-blockchain-module`](https://github.com/logos-blockchain/logos-blockchain-module) | Blockchain backend — this UI's required dependency |
| [`logos-module-builder`](https://github.com/logos-co/logos-module-builder) | Module build system |
| [`logos-liblogos`](https://github.com/logos-co/logos-liblogos) | Logos Core platform |
