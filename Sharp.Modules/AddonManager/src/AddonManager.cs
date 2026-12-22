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
 * ============================================================================
 * Acknowledgements
 *
 * Initially modelled on MultiAddonManager (Source2ZE/MultiAddonManager)
 * by xen, licensed under GPL-3.0.
 *
 *   https://github.com/Source2ZE/MultiAddonManager
 */

using System;
using System.Collections.Generic;
using System.Linq;
using Microsoft.Extensions.Configuration;
using Microsoft.Extensions.Logging;
using Sharp.Modules.AddonManager.Shared;
using Sharp.Shared;
using Sharp.Shared.Enums;
using Sharp.Shared.Listeners;
using Sharp.Shared.Objects;
using Sharp.Shared.Types;
using Sharp.Shared.Units;

namespace Sharp.Modules.AddonManager;

public sealed class AddonManager : IModSharpModule, IAddonManager, IAddonListener, IEventListener, IGameListener
{
    string IModSharpModule.DisplayName   => "Sharp.Modules.AddonManager";
    string IModSharpModule.DisplayAuthor => "ModSharp Dev Team";

    int IAddonListener.ListenerVersion  => IAddonListener.ApiVersion;
    int IAddonListener.ListenerPriority => 0;
    int IEventListener.ListenerVersion  => IEventListener.ApiVersion;
    int IEventListener.ListenerPriority => 0;
    int IGameListener.ListenerVersion   => IGameListener.ApiVersion;
    int IGameListener.ListenerPriority  => 0;

    private readonly ISharedSystem         _sharedSystem;
    private readonly IConfiguration        _configuration;
    private readonly ILogger<AddonManager> _logger;

    private readonly List<ulong>                      _addons             = [];
    private readonly List<ulong>                      _globalClientAddons = [];
    private readonly Dictionary<SteamID, List<ulong>> _clientAddons       = [];

    private IConVar? _cvList;
    private IConVar? _cvClientList;
    private IConVar? _cvHideReconnectMessages;
    private IConVar? _cvUpdateOnMapStart;
    private IConVar? _cvRedirectTimeout;
    private IConVar? _cvConnectionTimeout;
    private IConVar? _cvCacheDuration;
    private IConVar? _cvDebug;
    private bool     _syncingConVar;

    public AddonManager(ISharedSystem sharedSystem,
        string                             dllPath,
        string                             sharpPath,
        Version                            version,
        IConfiguration                     coreConfiguration,
        bool                               hotReload)
    {
        _sharedSystem  = sharedSystem;
        _configuration = coreConfiguration;
        _logger        = sharedSystem.GetLoggerFactory().CreateLogger<AddonManager>();
    }

#region IModSharpModule

    public bool Init()
    {
        // core.json "AddonManager" is read before the first map, unlike cvars from server.cfg,
        // so it also works where launch parameters are not available
        // -addons on the command line overrides core.json "Addons", even when empty
        // after a hot reload the native list already holds the addons this module applied
        _addons.AddRange(_sharedSystem.GetAddonManager().GetAddons().Distinct());
        if (!_sharedSystem.GetModSharp().HasCommandLine("-addons"))
        {
            _addons.AddRange(ReadConfig("AddonManager:Addons").Where(x => !_addons.Contains(x)).ToArray());
        }

        _globalClientAddons.AddRange(ReadConfig("AddonManager:ClientAddons"));
        ApplyAddons(false, false);

        // being queried keeps the delivery active even without server addons
        _sharedSystem.GetAddonManager().InstallAddonListener(this);

        var conVars = _sharedSystem.GetConVarManager();

        _cvList = conVars.CreateConVar("ms_addon_list",
                                       string.Join(',', _addons),
                                       "Workshop IDs of server addons separated by commas, applied on the next map change");

        // after a hot reload the ConVar already exists and keeps its runtime value, it wins over core.json
        if (_cvList is not null)
        {
            OnListChanged(_cvList);
        }

        _cvClientList = conVars.CreateConVar("ms_addon_client_list",
                                             string.Join(',', _globalClientAddons),
                                             "Workshop IDs of download-only addons for every client, separated by commas");

        // after a hot reload the ConVar already exists and keeps its runtime value
        if (_cvClientList is not null)
        {
            OnClientListChanged(_cvClientList);
        }

        _cvHideReconnectMessages = conVars.CreateConVar("ms_addon_hide_reconnect_messages",
                                                        false,
                                                        "Whether to hide \"loop shutdown\" disconnect messages while clients reconnect for addons");

        _cvUpdateOnMapStart = conVars.CreateConVar("ms_addon_update_onmapstart",
                                                   false,
                                                   "Whether to re-download (update) server addons on every map start even if installed");

        _cvRedirectTimeout = conVars.CreateConVar("ms_addon_redirect_timeout",
                                                  10f,
                                                  "Seconds from redirecting a client to an addon until it reconnects with it, 0 or less is unlimited");

        _cvConnectionTimeout = conVars.CreateConVar("ms_addon_connection_timeout",
                                                    30f,
                                                    "How long clients may keep reconnecting without accepting the first required addon (usually the current map) before being kicked, 0 disables");

        // off by default: a cached rejoin gets the recorded addons in ReplyConnection without a redirect and the client only checks
        // the first one, so another addon updated without MarkAddonUpdated or missing on the client stays stale or unmounted
        _cvCacheDuration = conVars.CreateConVar("ms_addon_cache_duration",
                                                -1f,
                                                "Remember the addons a client downloaded, skipping their reconnects on rejoin and on map changes that need a new addon, until the client has been gone this many seconds, 0 forever, negative disables");

        _cvDebug = conVars.CreateConVar("ms_addon_debug", false, "Whether to print some extra debug information");

        foreach (var conVar in new[] { _cvRedirectTimeout, _cvConnectionTimeout, _cvCacheDuration, _cvDebug })
        {
            if (conVar is not null)
            {
                conVars.InstallChangeHook(conVar, OnOptionChanged);
            }
        }

        ApplyOptions();

        if (_cvList is not null)
        {
            conVars.InstallChangeHook(_cvList, OnListChanged);
        }

        if (_cvClientList is not null)
        {
            conVars.InstallChangeHook(_cvClientList, OnClientListChanged);
        }

        conVars.CreateServerCommand("ms_addon_add",           OnCommandAddAddon,          "Add a workshop ID to the server addon list");
        conVars.CreateServerCommand("ms_addon_remove",        OnCommandRemoveAddon,       "Remove a workshop ID from the server addon list");
        conVars.CreateServerCommand("ms_addon_client_add",    OnCommandAddClientAddon,    "Add a workshop ID to the download-only addon list for every client");
        conVars.CreateServerCommand("ms_addon_client_remove", OnCommandRemoveClientAddon, "Remove a workshop ID from the download-only addon list for every client");
        conVars.CreateServerCommand("ms_addon_download",      OnCommandDownloadAddon,     "Download an addon manually");
        conVars.CreateServerCommand("ms_addon_reloadmap",     OnCommandReloadMap,         "Reload the current map to apply addon changes");

        // players can fetch the addons they do not have mounted: ms_addon_refresh
        _sharedSystem.GetClientManager().InstallCommandCallback("addon_refresh", OnClientCommandRefresh);

        var eventManager = _sharedSystem.GetEventManager();
        eventManager.HookEvent("player_disconnect");
        eventManager.InstallEventListener(this);

        _sharedSystem.GetModSharp().InstallGameListener(this);

        return true;
    }

    public void PostInit()
        => _sharedSystem.GetSharpModuleManager()
                        .RegisterSharpModuleInterface<IAddonManager>(this, IAddonManager.Identity, this);

    public void OnServerActivate()
    {
        if (_cvUpdateOnMapStart?.GetBool() is not true)
        {
            return;
        }

        foreach (var addon in _addons)
        {
            _sharedSystem.GetAddonManager().UpdateAddon(addon);
        }
    }

    public void Shutdown()
    {
        var conVars = _sharedSystem.GetConVarManager();

        if (_cvList is not null)
        {
            conVars.RemoveChangeHook(_cvList, OnListChanged);
        }

        if (_cvClientList is not null)
        {
            conVars.RemoveChangeHook(_cvClientList, OnClientListChanged);
        }

        foreach (var conVar in new[] { _cvRedirectTimeout, _cvConnectionTimeout, _cvCacheDuration, _cvDebug })
        {
            if (conVar is not null)
            {
                conVars.RemoveChangeHook(conVar, OnOptionChanged);
            }
        }

        conVars.ReleaseServerCommandCallback("ms_addon_add",           OnCommandAddAddon);
        conVars.ReleaseServerCommandCallback("ms_addon_remove",        OnCommandRemoveAddon);
        conVars.ReleaseServerCommandCallback("ms_addon_client_add",    OnCommandAddClientAddon);
        conVars.ReleaseServerCommandCallback("ms_addon_client_remove", OnCommandRemoveClientAddon);
        conVars.ReleaseServerCommandCallback("ms_addon_download",      OnCommandDownloadAddon);
        conVars.ReleaseServerCommandCallback("ms_addon_reloadmap",     OnCommandReloadMap);

        _sharedSystem.GetClientManager().RemoveCommandCallback("addon_refresh", OnClientCommandRefresh);
        _sharedSystem.GetAddonManager().RemoveAddonListener(this);

        _sharedSystem.GetAddonManager().SetOptions(new AddonOptions());
        _sharedSystem.GetEventManager().RemoveEventListener(this);
        _sharedSystem.GetModSharp().RemoveGameListener(this);
    }

#endregion

#region IAddonManager

    public IReadOnlyList<ulong> GetAddons()
        => _addons.ToArray();

    public bool AddAddon(ulong addon, bool reloadMap = false)
    {
        if (addon == 0 || _addons.Contains(addon))
        {
            return false;
        }

        _addons.Add(addon);
        ApplyAddons(reloadMap);

        return true;
    }

    public bool RemoveAddon(ulong addon, bool reloadMap = false)
    {
        if (!_addons.Remove(addon))
        {
            return false;
        }

        ApplyAddons(reloadMap);

        return true;
    }

    public void ClearAddons(bool reloadMap = false)
    {
        _addons.Clear();
        ApplyAddons(reloadMap);
    }

    public void ReloadMap()
        => _sharedSystem.GetAddonManager().ReloadMap();

    public IReadOnlyList<ulong> GetClientAddons()
        => _globalClientAddons.ToArray();

    public IReadOnlyList<ulong> GetClientAddons(SteamID steamId)
    {
        ArgumentOutOfRangeException.ThrowIfZero(steamId.AsPrimitive(), nameof(steamId));

        return _clientAddons.TryGetValue(steamId, out var list) ? list.ToArray() : [];
    }

    public bool AddClientAddon(ulong addon, bool refresh = false)
    {
        if (addon == 0 || _globalClientAddons.Contains(addon))
        {
            return false;
        }

        _globalClientAddons.Add(addon);
        SyncConVar(_cvClientList, _globalClientAddons);

        if (refresh)
        {
            // sends only what the clients do not have mounted yet
            RefreshClients(default, false);
        }

        return true;
    }

    public bool AddClientAddon(ulong addon, SteamID steamId, bool refresh = false)
    {
        ArgumentOutOfRangeException.ThrowIfZero(steamId.AsPrimitive(), nameof(steamId));

        if (addon == 0)
        {
            return false;
        }

        if (!_clientAddons.TryGetValue(steamId, out var list))
        {
            _clientAddons[steamId] = list = [];
        }

        if (list.Contains(addon))
        {
            return false;
        }

        list.Add(addon);

        if (refresh)
        {
            RefreshClients(steamId, false);
        }

        return true;
    }

    public bool RemoveClientAddon(ulong addon)
    {
        if (!_globalClientAddons.Remove(addon))
        {
            return false;
        }

        SyncConVar(_cvClientList, _globalClientAddons);

        return true;
    }

    public bool RemoveClientAddon(ulong addon, SteamID steamId)
    {
        ArgumentOutOfRangeException.ThrowIfZero(steamId.AsPrimitive(), nameof(steamId));

        if (!_clientAddons.TryGetValue(steamId, out var list) || !list.Remove(addon))
        {
            return false;
        }

        if (list.Count == 0)
        {
            _clientAddons.Remove(steamId);
        }

        return true;
    }

    public void ClearClientAddons()
    {
        _globalClientAddons.Clear();
        SyncConVar(_cvClientList, _globalClientAddons);
    }

    public void ClearClientAddons(SteamID steamId)
    {
        ArgumentOutOfRangeException.ThrowIfZero(steamId.AsPrimitive(), nameof(steamId));

        _clientAddons.Remove(steamId);
    }

    public bool RefreshClient(SteamID steamId)
        => _sharedSystem.GetAddonManager().RefreshClient(steamId, true);

    public bool DownloadAddon(ulong addon, bool reloadMap = false, bool force = true)
    {
        if (addon == 0)
        {
            return false;
        }

        var steam = _sharedSystem.GetModSharp().GetSteamGameServer();

        if (!steam.IsAvailable())
        {
            _logger.LogWarning("Cannot download addon {Addon}, Steam API is not available", addon);

            return false;
        }

        if (!force && steam.GetItemState(addon).HasFlag(WorkshopItemState.ItemStateInstalled))
        {
            return true;
        }

        // goes through the core so a mounted addon is unmounted while updating (Windows file lock),
        // the core also reloads the map once its downloads finish
        if (!_sharedSystem.GetAddonManager().UpdateAddon(addon, reloadMap))
        {
            if (!steam.BLoggedOn())
            {
                _logger.LogInformation("Download for addon {Addon} starts once logged on to Steam", addon);

                return true;
            }

            _logger.LogWarning("Failed to start download for addon {Addon}", addon);

            return false;
        }

        _logger.LogInformation("Download started for addon {Addon}", addon);

        return true;
    }

    public void MarkAddonUpdated(ulong addon)
        => _sharedSystem.GetAddonManager().MarkAddonUpdated(addon);

    public bool HasUGCConnection()
    {
        var steam = _sharedSystem.GetModSharp().GetSteamGameServer();

        return steam.IsAvailable() && steam.BLoggedOn();
    }

#endregion

#region Listeners

    public void OnClientQueryAddons(IGameClient client, List<ulong> addons)
    {
        addons.AddRange(_globalClientAddons);

        if (_clientAddons.TryGetValue(client.SteamId, out var list))
        {
            addons.AddRange(list.Where(x => !addons.Contains(x)));
        }
    }

    public bool HookFireEvent(IGameEvent @event, ref bool serverOnly)
    {
        // clients reconnecting for addons would spam "loop shutdown" in chat
        if (_cvHideReconnectMessages?.GetBool() is true
            && @event.GetName() == "player_disconnect"
            && @event.GetInt("reason") == (int) NetworkDisconnectionReason.LoopShutdown)
        {
            serverOnly = true;
        }

        return true;
    }

    public void FireGameEvent(IGameEvent @event)
    {
    }

#endregion

#region Commands

    private ECommandAction OnCommandAddAddon(StringCommand command)
    {
        if (ParseAddonArg(command) is { } addon)
        {
            LogResult(AddAddon(addon), "added", addon);
        }

        return ECommandAction.Handled;
    }

    private ECommandAction OnCommandRemoveAddon(StringCommand command)
    {
        if (ParseAddonArg(command) is { } addon)
        {
            LogResult(RemoveAddon(addon), "removed", addon);
        }

        return ECommandAction.Handled;
    }

    private ECommandAction OnCommandAddClientAddon(StringCommand command)
    {
        if (ParseAddonArg(command) is { } addon)
        {
            LogResult(AddClientAddon(addon), "added to client addons", addon);
        }

        return ECommandAction.Handled;
    }

    private ECommandAction OnCommandRemoveClientAddon(StringCommand command)
    {
        if (ParseAddonArg(command) is { } addon)
        {
            LogResult(RemoveClientAddon(addon), "removed from client addons", addon);
        }

        return ECommandAction.Handled;
    }

    private ECommandAction OnCommandDownloadAddon(StringCommand command)
    {
        if (ParseAddonArg(command) is { } addon)
        {
            DownloadAddon(addon);
        }

        return ECommandAction.Handled;
    }

    private ECommandAction OnCommandReloadMap(StringCommand command)
    {
        ReloadMap();

        return ECommandAction.Handled;
    }

    private ECommandAction OnClientCommandRefresh(IGameClient client, StringCommand command)
    {
        RefreshClient(client.SteamId);

        return ECommandAction.Handled;
    }

#endregion

    private void OnListChanged(IConVar conVar)
    {
        if (_syncingConVar)
        {
            return;
        }

        _addons.Clear();
        _addons.AddRange(ParseAddons(conVar.GetString()));
        ApplyAddons(false, false);
    }

    private void OnClientListChanged(IConVar conVar)
    {
        if (_syncingConVar)
        {
            return;
        }

        _globalClientAddons.Clear();
        _globalClientAddons.AddRange(ParseAddons(conVar.GetString()));
    }

    private void ApplyAddons(bool reloadMap, bool syncConVar = true)
    {
        _sharedSystem.GetAddonManager().SetAddons(_addons);

        if (syncConVar)
        {
            SyncConVar(_cvList, _addons);
        }

        _logger.LogInformation("Server addons: [{Addons}]", string.Join(", ", _addons));

        if (reloadMap)
        {
            ReloadMap();
        }
    }

    private void SyncConVar(IConVar? conVar, List<ulong> addons)
    {
        if (conVar is null)
        {
            return;
        }

        _syncingConVar = true;

        try
        {
            conVar.Set(string.Join(',', addons));
        }
        finally
        {
            _syncingConVar = false;
        }
    }

    private void RefreshClients(SteamID steamId, bool resetCache)
    {
        var addonManager = _sharedSystem.GetAddonManager();

        if (steamId != default)
        {
            addonManager.RefreshClient(steamId, resetCache);

            return;
        }

        foreach (var client in _sharedSystem.GetClientManager().GetGameClients(true))
        {
            if (!client.IsFakeClient)
            {
                addonManager.RefreshClient(client.SteamId, resetCache);
            }
        }
    }

    private void OnOptionChanged(IConVar conVar)
        => ApplyOptions();

    private void ApplyOptions()
    {
        _sharedSystem.GetAddonManager()
                     .SetOptions(new AddonOptions
                     {
                         ClientTimeout     = _cvRedirectTimeout?.GetFloat() ?? 10,
                         ConnectionTimeout = _cvConnectionTimeout?.GetFloat() ?? 30,
                         CacheDuration     = _cvCacheDuration?.GetFloat() ?? -1,
                         Debug             = _cvDebug?.GetBool() ?? false,
                     });
    }

    private IEnumerable<ulong> ReadConfig(string key)
        => _configuration.GetSection(key).Get<ulong[]>()?.Where(x => x > 0).Distinct() ?? [];

    private ulong? ParseAddonArg(StringCommand command)
    {
        if (command.ArgCount >= 1 && ulong.TryParse(command.GetArg(1), out var addon) && addon > 0)
        {
            return addon;
        }

        _logger.LogInformation("Usage: {Command} <workshop id>", command.CommandName);

        return null;
    }

    private void LogResult(bool success, string action, ulong addon)
    {
        if (success)
        {
            _logger.LogInformation("Addon {Addon} {Action}", addon, action);
        }
        else
        {
            _logger.LogWarning("Addon {Addon} was not {Action}", addon, action);
        }
    }

    private static IEnumerable<ulong> ParseAddons(string value)
        => value.Split(',', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries)
                .Select(x => ulong.TryParse(x, out var id) ? id : 0)
                .Where(x => x > 0)
                .Distinct();
}
