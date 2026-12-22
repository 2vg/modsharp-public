# Workshop Addons

ModSharp can deliver Steam Workshop addons to clients alongside the map.

## Usage

The `Sharp.Modules.AddonManager` module ships enabled. List your addons in `core.json`:

```json
{
  "AddonManager": {
    "Addons": [123123123123, 123123123456],
    "ClientAddons": []
  }
}
```

`core.json` is read before the first map loads, so no launch parameter is needed.
The addons can also be changed at runtime through the ConVars / commands below or the `IAddonManager` module interface.

The `-addons` launch parameter can be used instead, it overrides `Addons` in `core.json`:

```text
./cs2 -dedicated ... +host_workshop_map 300123123123 -addons "123123123123,123123123456"
```

> [!WARNING]
> The legacy `-dual_addon` launch parameter has been removed, the server refuses to start with it. Use `-addons` or `core.json` instead.

## Delivery flow

Clients reconnect once per addon they still need, on workshop and Valve maps alike.
Missing addons are downloaded on the server automatically and the map is reloaded once they finish.

On a map change, a client that already has every addon of the new map mounted changes the map in place without disconnecting,
the mounted addons are not verified again while it stays connected.
Otherwise it reconnects for the first addon it does not have mounted and goes through the reconnects as on a new connection.

When an addon is updated on the server while clients are connected, call `MarkAddonUpdated(id)` (see the runtime API below):
connected clients unmount it and download it again on the next map change, nobody reconnects right away.
`DownloadAddon`, `ms_addon_download` and `ms_addon_update_onmapstart` do not call it for you.
If the next map is the marked workshop map itself, clients download it again without unmounting it, the same as Valve's own map change
(the update can fail on Windows while the old version is mounted).
With the module installed the delivery is active on every map even without any addon configured, so reloading a workshop map changes it in place too:
after updating the map, call `MarkAddonUpdated(id)` with its ID or connected clients keep the old version.
If the next map is a Valve map without an addon of its own (such as de_dust2) and every addon is marked,
the map change stays in place and clients get the new versions when they reconnect.

By default clients go through all the reconnects again whenever they reconnect (a rejoin, or a map change that needs a new addon).
`ms_addon_cache_duration 0` (or a number of seconds) skips them for the addons a client already downloaded, but those are not verified again:
an addon updated in the meantime without `MarkAddonUpdated`, or missing on the client, stays outdated or unmounted
until the cache expires (the client still checks the first addon, usually the workshop map, by itself).

## Without the module

`-addons` also works without the module: the server still mounts (and downloads) the addons and delivers them to clients with the same flow.
Everything the module adds is unavailable: `core.json` settings, `ClientAddons`, the ConVars / commands below and the `IAddonManager` module interface.

> [!WARNING]
> Without the module the client cache is **enabled** (600 seconds), unlike the module's default `ms_addon_cache_duration -1`,
> so a client rejoining within that time skips the reconnects for the addons it already downloaded, without verifying them again (see above).
> The connection timeout is also disabled, unlike the module's default `ms_addon_connection_timeout 30`.

## Server-only files (`sharp/assets`)

When the `sharp/assets` folder exists it is added to the server's `GAME` search path.
Files there are only read by the server, nothing is sent to clients.

To serve an addon's content from loose files (e.g. extracted by a plugin) instead of mounting its VPK on the server,
put the files in `sharp/assets` and list the addon in `ClientAddons`: clients still download it from the workshop,
while the server neither mounts nor downloads it.

## ConVars

| ConVar | Default | Description |
|---|---|---|
| `ms_addon_list` | `-addons`, otherwise `core.json` value | Server addons, comma-separated. Applied on the next map change. |
| `ms_addon_client_list` | `core.json` value | Addons delivered to every client (download-only). |
| `ms_addon_hide_reconnect_messages` | `false` | Hide "loop shutdown" disconnect messages while clients reconnect for addons. |
| `ms_addon_update_onmapstart` | `false` | Re-download (update) server addons on every map start. |
| `ms_addon_redirect_timeout` | `10` | Seconds from redirecting a client to an addon until it reconnects with it, 0 or less is unlimited. A client that takes longer is redirected again every time (the server logs each one), with the default a larger addon often costs one extra quick reconnect, raise it if clients keep reconnecting. |
| `ms_addon_connection_timeout` | `30` | Seconds a client may keep reconnecting without accepting the first addon before being kicked, 0 disables. A slow download does not count. |
| `ms_addon_cache_duration` | `-1` | Remember the addons a client downloaded so rejoins and map changes that need a new addon skip the reconnects for them, until the client has been gone this many seconds, 0 forever, negative disables. |
| `ms_addon_debug` | `false` | Print verbose information about the download flow. |

## Commands

| Command | Description |
|---|---|
| `ms_addon_add <id>` / `ms_addon_remove <id>` | Edit the server addons. |
| `ms_addon_client_add <id>` / `ms_addon_client_remove <id>` | Edit the global client addons. |
| `ms_addon_download <id>` | Download an addon on the server. |
| `ms_addon_reloadmap` | Reload the current map to apply changes. |
| `ms_addon_refresh` (client) | Fetch the first addon not mounted yet (reconnects). The mounted addons are verified again on the next reconnect. |

## Runtime API

Other modules use the `IAddonManager` module interface (`Sharp.Modules.AddonManager.Shared`):

| Method | Purpose |
|---|---|
| `GetAddons()` / `AddAddon` / `RemoveAddon` / `ClearAddons` | Server addons, applied on the next map change or right away with `reloadMap: true`. |
| `GetClientAddons` / `AddClientAddon` / `RemoveClientAddon` / `ClearClientAddons` | Download-only addons for every client, or for one client when given its SteamID (0, such as a bot's, throws). |
| `RefreshClient(steamId)` | Send an in-game client the first addon it does not have mounted (it reconnects), false when there is none. The mounted addons are verified again on its next reconnect. |
| `DownloadAddon(id, reloadMap)` | Download (update) an addon on the server. |
| `MarkAddonUpdated(id)` | Connected clients download the addon again on the next map change, call it after updating an addon. |
| `ReloadMap()` | Reload the current map. Workshop maps use `ds_workshop_changelevel` when the server already has them, otherwise `host_workshop_map`. |

## Delivering by client properties

The module's client addons are listed per SteamID. To decide by properties of the connecting client instead
(such as `IGameClient.PerfectWorld`), implement `IAddonListener` and install it with
`ISharedSystem.GetAddonManager().InstallAddonListener`, it works alongside the module.
The listener is asked before the `ClientConnect` hook and `OnClientConnected` run,
an addon added for a client from those misses the current connection: it is delivered on the next reconnect or map change,
or right away through `RefreshClient(steamId, resetCache: false)` once the client is in game, at the cost of one more reconnect.

> [!NOTE]
> `ISharedSystem.GetAddonManager()` (`Sharp.Shared.Managers.IAddonManager`) is the low-level API the module is built on.
> Use it to install an `IAddonListener` or to write your own addon manager. If you import both namespaces, alias one of them
> (e.g. `using IAddonManager = Sharp.Modules.AddonManager.Shared.IAddonManager;`).

See the example: [IAddonManager](../examples/addon-manager.md)
