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

namespace Sharp.Shared.Types;

/// <summary>
///     Tuning of the addon delivery
/// </summary>
public sealed record AddonOptions
{
    /// <summary>
    ///     Seconds from redirecting a client to an addon until it reconnects with it, 0 or negative is unlimited
    /// </summary>
    public float ClientTimeout { get; init; } = 10;

    /// <summary>
    ///     Seconds allowed to accept the first addon before the client is kicked, 0 disables
    /// </summary>
    public float ConnectionTimeout { get; init; }

    /// <summary>
    ///     Seconds a client may stay away before the addons it downloaded are forgotten, 0 never forgets, negative disables the cache
    /// </summary>
    public float CacheDuration { get; init; } = 600;

    /// <summary>
    ///     Print verbose information about the download flow
    /// </summary>
    public bool Debug { get; init; }
}
