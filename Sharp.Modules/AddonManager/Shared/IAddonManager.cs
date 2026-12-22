/*
 * ModSharp
 * Copyright (C) 2023-2026 Kxnrl. All Rights Reserved.
 *
 * This file is part of ModSharp.
 * ModSharp is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as
 * published by the Free Software Foundation, either version 3 of the
 * License, or (at your option) any later version.
 *
 * ModSharp is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with ModSharp. If not, see <https://www.gnu.org/licenses/>.
 */

using System.Collections.Generic;
using Sharp.Shared.Units;

namespace Sharp.Modules.AddonManager.Shared;

/// <summary>
///     Workshop addon management. <br />
///     Server addon changes take effect on the next map change, pass <c>reloadMap</c> or call <see cref="ReloadMap" /> to apply them. <br />
///     Per-client addons live in the module and are cleared when it is reloaded, add them again from <c>OnLibraryConnected</c>.
/// </summary>
public interface IAddonManager
{
    const string Identity = nameof(IAddonManager);

    /// <summary>
    ///     Server addons (mounted on the server and delivered to every client)
    /// </summary>
    IReadOnlyList<ulong> GetAddons();

    bool AddAddon(ulong addon, bool reloadMap = false);

    bool RemoveAddon(ulong addon, bool reloadMap = false);

    void ClearAddons(bool reloadMap = false);

    /// <summary>
    ///     Reload the current map (workshop maps are reloaded through the workshop)
    /// </summary>
    void ReloadMap();

    /// <summary>
    ///     Client-only addons of every client
    /// </summary>
    IReadOnlyList<ulong> GetClientAddons();

    /// <summary>
    ///     Client-only addons of one client
    /// </summary>
    /// <exception cref="System.ArgumentOutOfRangeException"><paramref name="steamId" /> is 0 (e.g. a bot)</exception>
    IReadOnlyList<ulong> GetClientAddons(SteamID steamId);

    /// <summary>
    ///     Add a client-only addon for every client. <br />
    ///     <paramref name="refresh" /> sends it to clients already in game (they will reconnect).
    /// </summary>
    bool AddClientAddon(ulong addon, bool refresh = false);

    /// <summary>
    ///     Add a client-only addon for one client. <br />
    ///     <paramref name="refresh" /> sends it right away if the client is in game (it will reconnect).
    /// </summary>
    /// <exception cref="System.ArgumentOutOfRangeException"><paramref name="steamId" /> is 0 (e.g. a bot)</exception>
    bool AddClientAddon(ulong addon, SteamID steamId, bool refresh = false);

    bool RemoveClientAddon(ulong addon);

    /// <exception cref="System.ArgumentOutOfRangeException"><paramref name="steamId" /> is 0 (e.g. a bot)</exception>
    bool RemoveClientAddon(ulong addon, SteamID steamId);

    void ClearClientAddons();

    /// <exception cref="System.ArgumentOutOfRangeException"><paramref name="steamId" /> is 0 (e.g. a bot)</exception>
    void ClearClientAddons(SteamID steamId);

    /// <summary>
    ///     Forget which addons an in-game client downloaded, so the ones it has mounted are verified again on its next reconnect,
    ///     and send it the first addon it does not have mounted (it will reconnect). <br />
    ///     Mounted addons are not sent right away, a mounted addon can not be updated on Windows. <br />
    ///     Returns false when the client is not in game, still downloading, or has every addon mounted (the downloads are forgotten in the last case too).
    /// </summary>
    bool RefreshClient(SteamID steamId);

    /// <summary>
    ///     Start a workshop download on the server, false while the Steam API is not available,
    ///     before the Steam logon it starts once logged on. <br />
    ///     <paramref name="reloadMap" /> reloads the map once every download started with it finishes, skipped when all of them failed. <br />
    ///     <paramref name="force" /> false skips an addon the server already has installed.
    /// </summary>
    bool DownloadAddon(ulong addon, bool reloadMap = false, bool force = true);

    /// <summary>
    ///     Mark an addon as updated: connected clients unmount it and download it again on the next map change,
    ///     nobody reconnects right away. A client downloading it is redirected once more when it reconnects.
    ///     New connections verify it as usual.
    ///     A client that has the marked workshop map mounted downloads it again without unmounting it when the next map is that map,
    ///     the same as Valve's own map change (the update can fail on Windows).
    ///     When every addon of a Valve map without an addon of its own is marked, none is unmounted and they are verified on the next reconnect. <br />
    ///     Never called by the module (<see cref="DownloadAddon" />, <c>ms_addon_download</c> and <c>ms_addon_update_onmapstart</c> included),
    ///     call it yourself after updating the addon.
    /// </summary>
    void MarkAddonUpdated(ulong addon);

    /// <summary>
    ///     Whether the server can download addons (Steam API available)
    /// </summary>
    bool HasUGCConnection();
}
