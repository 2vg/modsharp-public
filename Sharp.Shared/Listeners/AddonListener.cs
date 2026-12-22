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
using Sharp.Shared.Objects;

namespace Sharp.Shared.Listeners;

public interface IAddonListener
{
    const int ApiVersion = 1;

    /// <summary>
    ///     Listener version
    /// </summary>
    int ListenerVersion { get; }

    /// <summary>
    ///     Priority
    /// </summary>
    int ListenerPriority { get; }

    /// <summary>
    ///     Collect extra addons for this client (on top of the server addons). <br />
    ///     Called when the server answers a connection, on the new map's CheckConnect after an in-place map change,
    ///     and on <see cref="Managers.IAddonManager.RefreshClient" />. <br />
    ///     The first two run before the <c>ClientConnect</c> hook and <see cref="IClientListener.OnClientConnected" />,
    ///     so per-player state a module creates there does not exist yet (on an in-place map change the module already received
    ///     <see cref="IClientListener.OnClientDisconnected" /> for this client).
    ///     Engine fields of <paramref name="client" /> such as <see cref="IGameClient.SteamId" /> and
    ///     <see cref="IGameClient.PerfectWorld" /> are readable. <br />
    ///     A client connects several times while it downloads, return the same result for the same client on the same map. <br />
    ///     Keep it fast and synchronous.
    /// </summary>
    void OnClientQueryAddons(IGameClient client, List<ulong> addons)
    {
    }
}
