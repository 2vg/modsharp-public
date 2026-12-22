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
using Sharp.Shared.Listeners;
using Sharp.Shared.Types;
using Sharp.Shared.Units;

namespace Sharp.Shared.Managers;

/// <summary>
///     Low-level workshop addon delivery, the <c>Sharp.Modules.AddonManager</c> module is built on it. <br />
///     Use the module for server addons and per-SteamID client addons, install an <see cref="IAddonListener" /> here
///     to deliver by properties of the connecting client (e.g. <see cref="Objects.IGameClient.PerfectWorld" />), alongside the module. <br />
///     Active on a map whenever it has any addon or an <see cref="IAddonListener" /> is installed.
/// </summary>
public interface IAddonManager
{
    /// <summary>
    ///     Server addons applied on the next map change (seeded from the <c>-addons</c> launch parameter)
    /// </summary>
    IReadOnlyList<ulong> GetAddons();

    /// <summary>
    ///     Replace the server addons. Takes effect on the next map change, changing the map is up to the caller.
    /// </summary>
    void SetAddons(IReadOnlyList<ulong> addons);

    /// <summary>
    ///     Forget which addons every client already downloaded. <br />
    ///     A connected client verifies the addons it has mounted again only when it reconnects, not on a map change. <br />
    ///     An addon it is downloading is redirected once more when it reconnects.
    /// </summary>
    void ResetClientCache();

    /// <summary>
    ///     <see cref="ResetClientCache()" /> for one client
    /// </summary>
    /// <exception cref="System.ArgumentOutOfRangeException"><paramref name="steamId" /> is 0 (e.g. a bot)</exception>
    void ResetClientCache(SteamID steamId);

    /// <summary>
    ///     Send an in-game client the first of its addons it does not have mounted (e.g. just added by an <see cref="IAddonListener" />),
    ///     the client will reconnect to download it. <br />
    ///     <paramref name="resetCache" /> also forgets which addons it downloaded (except the current workshop map), so the ones it has mounted
    ///     are verified again on its next reconnect. They are not sent right away, a mounted addon can not be updated on Windows. <br />
    ///     Can not force Steam to verify broken local files.
    /// </summary>
    /// <returns>false when the client is not in game, still downloading, or has every addon mounted (<paramref name="resetCache" /> still applies in the last case)</returns>
    bool RefreshClient(SteamID steamId, bool resetCache = true);

    /// <summary>
    ///     Force a workshop download (update) of an addon on the server. <br />
    ///     An addon mounted by ModSharp is unmounted during the download and mounted again afterwards
    ///     (Windows locks mounted files). Addons mounted by the engine (workshop map) are not.
    /// </summary>
    /// <param name="addon">Workshop ID</param>
    /// <param name="reloadMap">Reload the map once every download that asked for it finished, skipped when all of them failed</param>
    bool UpdateAddon(ulong addon, bool reloadMap = false);

    /// <summary>
    ///     Mark an addon as updated: connected clients unmount it and download it again on the next map change,
    ///     nobody reconnects right away. A client downloading it is redirected once more when it reconnects.
    ///     New connections verify it as usual.
    ///     A client that has the marked workshop map mounted downloads it again without unmounting it when the next map is that map,
    ///     the same as Valve's own map change (the update can fail on Windows).
    ///     When every addon of a Valve map without an addon of its own is marked, none is unmounted and they are verified on the next reconnect. <br />
    ///     Never called by ModSharp (<see cref="UpdateAddon" /> included), call it yourself after updating the addon.
    /// </summary>
    void MarkAddonUpdated(ulong addon);

    /// <summary>
    ///     Reload the current map. A workshop map uses <c>ds_workshop_changelevel</c> when the server already has it
    ///     (no update check), otherwise <c>host_workshop_map</c>.
    /// </summary>
    void ReloadMap();

    /// <summary>
    ///     Tune the addon delivery
    /// </summary>
    void SetOptions(AddonOptions options);

    /// <summary>
    ///     Add <see cref="IAddonListener" /> to listen for events
    /// </summary>
    void InstallAddonListener(IAddonListener listener);

    /// <summary>
    ///     Remove <see cref="IAddonListener" />
    /// </summary>
    void RemoveAddonListener(IAddonListener listener);
}
