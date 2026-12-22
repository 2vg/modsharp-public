# 创意工坊插件 (Workshop Addons)

ModSharp 可以在地图之外向客户端分发创意工坊插件。

## 用法

`Sharp.Modules.AddonManager` 模块默认启用，请在 `core.json` 中列出插件：

```json
{
  "AddonManager": {
    "Addons": [123123123123, 123123123456],
    "ClientAddons": []
  }
}
```

`core.json` 在第一张地图加载前读取，因此不需要任何启动参数。
运行时也可以通过下方的 ConVar / 命令，或模块接口 `IAddonManager` 修改插件。

也可以改用启动参数 `-addons`，它会覆盖 `core.json` 中的 `Addons`：

```text
./cs2 -dedicated ... +host_workshop_map 300123123123 -addons "123123123123,123123123456"
```

> [!WARNING]
> 旧的启动参数 `-dual_addon` 已被移除，带此参数时服务端将无法启动。请改用 `-addons` 或 `core.json`。

## 分发流程

客户端每缺一个插件重连一次，工坊地图与官方地图均可用。
服务端缺少的插件会自动下载，下载完成后重新加载地图。

换图时，若客户端已挂载新地图的全部插件，则原地换图，不会断线；客户端保持连接期间，已挂载的插件不会重新校验。
否则客户端会为第一个未挂载的插件重连，之后按新连接的流程逐个重连。

客户端在线期间若服务端更新了插件，请调用 `MarkAddonUpdated(id)`（见下方运行时 API）：
在线的客户端会在下次换图时卸载并重新下载该插件，不会立即重连。
`DownloadAddon`、`ms_addon_download` 与 `ms_addon_update_onmapstart` 都不会自动调用它。
若下一张地图正是被标记的工坊地图本身，客户端会在不卸载的情况下重新下载它，与 Valve 原版换图相同（Windows 上旧版本仍挂载时更新可能失败）。
安装模块后，即使未配置任何插件，每张地图也都启用分发，因此重新加载工坊地图同样是原地换图：地图更新后请用它的 ID 调用 `MarkAddonUpdated(id)`，否则在线的客户端会继续使用旧版本。
若下一张地图是不带自身插件的官方地图（如 de_dust2），且插件全部被标记，换图仍为原地换图，客户端要等重连后才拿到新版本。

默认情况下，客户端每次重连（重进，或换图需要新插件）都会重新经历全部重连。
设置 `ms_addon_cache_duration 0`（或一个秒数）可让客户端对已下载过的插件跳过重连，但这些插件不会重新校验：
期间更新过却未调用 `MarkAddonUpdated` 的插件，或客户端本地缺失的插件，在缓存过期前会保持旧版本或不被挂载
（第一个插件，通常是工坊地图，仍由客户端自行检查）。

## 不使用模块

不安装模块时 `-addons` 依然可用：服务端仍会挂载（并下载）插件，并以相同流程分发给客户端。
模块提供的功能均不可用：`core.json` 配置、`ClientAddons`、下方的 ConVar / 命令以及模块接口 `IAddonManager`。

> [!WARNING]
> 不使用模块时客户端缓存为**启用**状态（600 秒），与模块默认的 `ms_addon_cache_duration -1` 不同，
> 因此在此期间重进的客户端会对已下载过的插件跳过重连，且不重新校验（见上文）。
> 连接超时同样为禁用状态，与模块默认的 `ms_addon_connection_timeout 30` 不同。

## 仅服务端文件（`sharp/assets`）

存在 `sharp/assets` 文件夹时，会将其加入服务端的 `GAME` 搜索路径。
其中的文件只由服务端读取，不会发送给客户端。

若希望服务端从散文件（例如由插件解包）读取插件内容而不挂载其 VPK，
请将文件放入 `sharp/assets`，并把该插件写入 `ClientAddons`：客户端仍从创意工坊下载，服务端既不挂载也不下载。

## ConVar

| ConVar | 默认值 | 说明 |
|---|---|---|
| `ms_addon_list` | `-addons` 的值，否则为 `core.json` 中的值 | 服务端插件，逗号分隔，下次换图生效。 |
| `ms_addon_client_list` | `core.json` 中的值 | 分发给所有客户端的插件（仅下载）。 |
| `ms_addon_hide_reconnect_messages` | `false` | 客户端为插件重连时隐藏 "loop shutdown" 断开消息。 |
| `ms_addon_update_onmapstart` | `false` | 每次地图开始时重新下载（更新）服务端插件。 |
| `ms_addon_redirect_timeout` | `10` | 从重定向客户端下载插件起，到它带着该插件重连为止的时限（秒），0 或负数为不限时。每次超时的客户端都会被再重定向（服务端每次记一行日志），默认值下较大的插件常会多一次快速重连，客户端反复重连时请调大。 |
| `ms_addon_connection_timeout` | `30` | 客户端反复重连却未接收第一个插件的最长时间（秒），超时踢出，0 为禁用。下载较慢不计入。 |
| `ms_addon_cache_duration` | `-1` | 记住客户端已下载的插件，重进或换图需要新插件时对它们跳过重连，直到客户端离开超过这么多秒；0 为永久，负数为禁用。 |
| `ms_addon_debug` | `false` | 输出下载流程的详细调试信息。 |

## 命令

| 命令 | 说明 |
|---|---|
| `ms_addon_add <id>` / `ms_addon_remove <id>` | 编辑服务端插件。 |
| `ms_addon_client_add <id>` / `ms_addon_client_remove <id>` | 编辑全局客户端插件。 |
| `ms_addon_download <id>` | 在服务端下载插件。 |
| `ms_addon_reloadmap` | 重新加载当前地图以应用修改。 |
| `ms_addon_refresh`（客户端） | 获取第一个尚未挂载的插件（会重连）。已挂载的插件在下次重连时重新校验。 |

## 运行时 API

其他模块通过模块接口 `IAddonManager`（`Sharp.Modules.AddonManager.Shared`）使用：

| 方法 | 用途 |
|---|---|
| `GetAddons()` / `AddAddon` / `RemoveAddon` / `ClearAddons` | 服务端插件，下次换图生效，或传入 `reloadMap: true` 立即生效。 |
| `GetClientAddons` / `AddClientAddon` / `RemoveClientAddon` / `ClearClientAddons` | 分发给所有客户端的仅下载插件；传入 SteamID 时只针对该客户端（传 0，例如 bot 的 SteamID，会抛异常）。 |
| `RefreshClient(steamId)` | 向在线客户端发送第一个它尚未挂载的插件（客户端会重连），没有时返回 false。已挂载的插件在它下次重连时重新校验。 |
| `DownloadAddon(id, reloadMap)` | 在服务端下载（更新）插件。 |
| `MarkAddonUpdated(id)` | 在线的客户端在下次换图时重新下载该插件，更新插件后调用。 |
| `ReloadMap()` | 重新加载当前地图。服务端已有的工坊地图使用 `ds_workshop_changelevel`，否则使用 `host_workshop_map`。 |

## 按客户端属性分发

模块的客户端插件按 SteamID 登记。若要按连接中客户端的属性（如 `IGameClient.PerfectWorld`）决定，
请实现 `IAddonListener` 并通过 `ISharedSystem.GetAddonManager().InstallAddonListener` 安装，可与模块同时使用。
监听器在 `ClientConnect` hook 与 `OnClientConnected` 之前被询问，在这两处为客户端添加的插件赶不上本次连接：会在下次重连或换图时下发，
也可以等客户端进入游戏后用 `RefreshClient(steamId, resetCache: false)` 立即下发，代价是多一次重连。

> [!NOTE]
> `ISharedSystem.GetAddonManager()`（`Sharp.Shared.Managers.IAddonManager`）是模块所依赖的底层 API，
> 用于安装 `IAddonListener` 或编写自己的插件管理器。若同时引用两个命名空间，请为其中一个起别名
> （例如 `using IAddonManager = Sharp.Modules.AddonManager.Shared.IAddonManager;`）。

参见示例：[IAddonManager](../examples/addon-manager.md)
