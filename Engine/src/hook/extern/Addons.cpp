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
 * This module is a port / re-implementation of the multi-addon download flow
 * from MultiAddonManager (Source2ZE/MultiAddonManager) by xen, licensed under
 * GPL-3.0. The hook architecture (HostStateRequest / ReplyConnection /
 * SendNetMessage), per-client addon tracking (ClientAddonInfo_t), and the
 * SignonState manipulation logic all follow MAM's design.
 *
 *   https://github.com/Source2ZE/MultiAddonManager
 *   Copyright (C) 2024-2025 xen
 */

#include "address.h"
#include "bridge/forwards/forward.h"
#include "global.h"
#include "hook/installer.h"
#include "logging.h"
#include "manager/AddonManager.h"
#include "manager/HookManager.h"
#include "module.h"
#include "sdkproxy.h"
#include "steamproxy.h"
#include "strtool.h"

#include "CoreCLR/NativeSpan.h"

#include "cstrike/interface/IEngineServer.h"
#include "cstrike/interface/IFileSystem.h"
#include "cstrike/interface/INetChannel.h"
#include "cstrike/interface/INetwork.h"
#include "cstrike/interface/IProtobufBinding.h"
#include "cstrike/interface/IServerGameClient.h"
#include "cstrike/type/CBufferString.h"
#include "cstrike/type/CHostState.h"
#include "cstrike/type/CNetworkGameServer.h"
#include "cstrike/type/CServerSideClient.h"
#include "cstrike/type/CUtlString.h"

#include <proto/networkbasetypes.pb.h>

#include <safetyhook.hpp>

#include <algorithm>
#include <deque>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

constexpr int    MAX_CLIENT_ADDONS = 64;
constexpr size_t ADDON_PATH_LENGTH = 260;

// tuned through IAddonManager.SetOptions
static double s_flClientTimeout     = 10;  // seconds from a redirect until the client reconnects with the addon, <= 0 unlimited
static double s_flConnectionTimeout = 0;   // seconds allowed to accept the first addon, 0 disables
static double s_flCacheDuration     = 600; // keep downloaded addons per client, 0 forever, < 0 disabled
static bool   s_bDebug              = false;

struct AddonsClientInfo_t
{
    double                   lastActiveTime {};
    double                   connectionStartTime {};
    double                   redirectTime {};
    bool                     connecting {};
    bool                     newConnection {};
    bool                     locked {};
    bool                     lockedKick {};
    bool                     inPlaceChanged {};
    std::vector<std::string> addons; // per-client addons from IAddonListener, as of the last query
    std::vector<std::string> downloadedAddons;
    std::vector<std::string> lockedAddons; // S2C_CONNECTION of the current connection, empty sends the engine's own
    std::vector<std::string> mounted;      // mounted on the client, not on the server
    std::vector<std::string> reverify;     // marked updated, dropped from the next in-place map change to be downloaded again
    std::vector<std::string> unverified;   // cleared from the history while connected, verified again on the next reconnect
    std::string              currentPendingAddon;
    std::string              allowedAddon;
};

struct AddonsDownload_t
{
    uint64_t fileId;
    bool     reloadMap; // reload once every reloadMap download finishes
    bool     remount;   // was mounted before an update, mount it again once done
    bool     autoMount; // queued by MountAddon, its reload counts only while it is still a server addon
};

static std::unordered_map<SteamId_t, AddonsClientInfo_t> s_ClientInfos;
static std::vector<std::string>                          s_MountedAddons;
static std::deque<AddonsDownload_t>                      s_DownloadQueue;
static std::vector<AddonsDownload_t>                     s_PreLoginDownloads; // failed to start before the Steam logon
static std::vector<SteamId_t>                            s_TimedOutClients;
static std::string                                       s_CurrentWorkshopMap;
static std::string                                       s_ScriptWorkshopMap; // s_CurrentWorkshopMap of the loaded level, committed on ServerInit
static bool                                              s_bReloadBatchSucceeded = false;
static bool                                              s_bRefreshSending       = false;

static bool HasUGC()
{
    return g_pSteamApiProxy && g_pSteamApiProxy->GetSteamUGC();
}

static std::vector<std::string> GetServerAddons()
{
    std::vector<std::string> result;
    for (const auto id : g_AddonManager.GetActiveAddons())
        result.push_back(std::to_string(id));
    return result;
}

// workshop map + server addons + per-client addons (steamId == 0 omits the per-client layer)
static std::vector<std::string> GetClientAddons(SteamId_t steamId)
{
    std::vector<std::string> result;

    if (!s_CurrentWorkshopMap.empty())
        result.push_back(s_CurrentWorkshopMap);

    auto append_unique = [&](const std::vector<std::string>& src) {
        for (const auto& a : src)
            if (std::ranges::find(result, a) == result.end())
                result.push_back(a);
    };

    append_unique(GetServerAddons());

    if (steamId != 0)
    {
        if (const auto it = s_ClientInfos.find(steamId); it != s_ClientInfos.end())
            append_unique(it->second.addons);
    }

    return result;
}

static bool Contains(const std::vector<std::string>& list, const std::string& addon)
{
    return std::ranges::find(list, addon) != list.end();
}

static void AppendUnique(std::vector<std::string>& list, const std::string& addon)
{
    if (!Contains(list, addon))
        list.push_back(addon);
}

static std::vector<std::string> SplitAddons(const char* pszAddons)
{
    auto result = StringSplit(pszAddons, ",");
    std::erase_if(result, [](const std::string& addon) { return addon.empty(); });
    return result;
}

// a name (official community map) carries no id, the client mounts it by name without downloading
static bool IsDownloaded(const AddonsClientInfo_t& info, const std::string& addon)
{
    return !StrIsNumber(addon) || Contains(info.downloadedAddons, addon);
}

// never a mounted addon: the client keeps its mounts while it downloads, and Windows locks a mounted vpk against the update
static std::string GetRedirectTarget(SteamId_t steamId, const AddonsClientInfo_t& info)
{
    for (const auto& addon : GetClientAddons(steamId))
    {
        if (StrIsNumber(addon) && !Contains(info.mounted, addon))
            return addon;
    }
    return {};
}

static void SetPendingAddon(AddonsClientInfo_t& info, const std::string& addon)
{
    info.currentPendingAddon = addon;
    info.redirectTime        = Plat_FloatTime();
    std::erase(info.reverify, addon);
    std::erase(info.unverified, addon);
}

static void LockConnection(AddonsClientInfo_t& info, std::vector<std::string> addons, bool kick)
{
    info.locked       = true;
    info.lockedKick   = kick;
    info.lockedAddons = std::move(addons);
    info.reverify.clear();
    info.unverified.clear();
    info.inPlaceChanged = false;
}

static CServerSideClient* GetClientByNetChannel(const INetChannel* pNetChan)
{
    if (!sv)
        return nullptr;

    const auto pClients = sv->GetClients();
    if (!pClients)
        return nullptr;

    for (int i = pClients->Count() - 1; i >= 0; i--)
    {
        const auto client = pClients->Element(i);
        if (client->GetNetChannel() == pNetChan)
            return client;
    }
    return nullptr;
}

static void BuildAddonPath(const char* pszAddon, char* buf, size_t len, bool bLegacy)
{
    static CFixedBufferString<ADDON_PATH_LENGTH> s_WorkingDir;
    static bool                                  s_bWorkingDirResolved = false;
    if (!s_bWorkingDirResolved)
    {
        g_pFullFileSystem->GetSearchPath("EXECUTABLE_PATH", static_cast<GetSearchPathTypes_t>(0), &s_WorkingDir, 1);
        s_bWorkingDirResolved = true;
    }

    snprintf(buf, len, "%ssteamapps/workshop/content/730/%s/%s%s.vpk",
             s_WorkingDir.Get(), pszAddon, pszAddon, bLegacy ? "" : "_dir");
}

static bool IsDownloading(uint64_t fileId)
{
    return std::ranges::any_of(s_DownloadQueue, [&](const auto& e) { return e.fileId == fileId; });
}

// DownloadItem fails until the server logs on to Steam, retried in AddonsOnSteamServersConnected
static void DeferDownload(uint64_t fileId, bool reloadMap, bool autoMount)
{
    // logged on already, the id is invalid and a retry would not help
    if (g_pSteamApiProxy->BLoggedOn())
        return;

    if (const auto it = std::ranges::find_if(s_PreLoginDownloads, [&](const auto& e) { return e.fileId == fileId; });
        it != s_PreLoginDownloads.end())
    {
        it->reloadMap |= reloadMap;
        if (reloadMap && !autoMount)
            it->autoMount = false;
    }
    else
        s_PreLoginDownloads.push_back({fileId, reloadMap, false, autoMount});
}

static bool DownloadAddon(uint64_t fileId, bool reloadMap, bool remount, bool autoMount = false)
{
    if (const auto it = std::ranges::find_if(s_DownloadQueue, [&](const auto& e) { return e.fileId == fileId; });
        it != s_DownloadQueue.end())
    {
        it->reloadMap |= reloadMap;
        it->remount |= remount;
        if (reloadMap && !autoMount)
            it->autoMount = false;
        return true;
    }

    if (!g_pSteamApiProxy->DownloadItem(fileId, false))
    {
        LogInfo("[Addons] Failed to start download for %llu", fileId);
        DeferDownload(fileId, reloadMap, autoMount);
        return false;
    }

    s_DownloadQueue.push_back({fileId, reloadMap, remount, autoMount});
    LogInfo("[Addons] Download started for %llu", fileId);
    return true;
}

static void PrintDownloadProgress()
{
    if (s_DownloadQueue.empty() || !HasUGC())
        return;

    const auto fileId = s_DownloadQueue.front().fileId;

    uint64_t downloaded = 0, total = 0;
    if (!g_pSteamApiProxy->GetItemDownloadInfo(fileId, &downloaded, &total) || total == 0)
        return;

    const double mbDownloaded = static_cast<double>(downloaded) / 1024.0 / 1024.0;
    const double mbTotal      = static_cast<double>(total) / 1024.0 / 1024.0;
    const double progress     = static_cast<double>(downloaded) * 100.0 / static_cast<double>(total);

    LogInfo("[Addons] Downloading %llu: %.2f/%.2f MB (%.2f%%)", fileId, mbDownloaded, mbTotal, progress);
}

static bool MountAddon(const char* pszAddon)
{
    // Already mounted by the engine as the current workshop map.
    if (s_CurrentWorkshopMap == pszAddon)
        return true;

    if (std::ranges::find(s_MountedAddons, pszAddon) != s_MountedAddons.end())
        return true;

    const auto fileId = strtoull(pszAddon, nullptr, 10);

    if (g_pSteamApiProxy->IsLegacyItem(fileId))
    {
        LogInfo("[Addons] %s is a legacy item (Source 1), skipping", pszAddon);
        return false;
    }
    if (!g_pSteamApiProxy->IsItemInstalled(fileId))
    {
        LogInfo("[Addons] %s is not installed, queuing a download", pszAddon);
        DownloadAddon(fileId, true, false, true);
        return false;
    }

    char path[ADDON_PATH_LENGTH];
    BuildAddonPath(pszAddon, path, sizeof(path), false);
    if (!g_pFullFileSystem->FileExists(path))
    {
        BuildAddonPath(pszAddon, path, sizeof(path), true);
        if (!g_pFullFileSystem->FileExists(path))
        {
            LogInfo("[Addons] %s not found at %s", pszAddon, path);
            return false;
        }
    }
    else
    {
        BuildAddonPath(pszAddon, path, sizeof(path), true);
    }

    g_pFullFileSystem->AddSearchPath(path, "GAME", PATH_ADD_TO_HEAD, SEARCH_PATH_PRIORITY_VPK);
    s_MountedAddons.emplace_back(pszAddon);

    LogInfo("[Addons] Mounted addon %s -> %s", pszAddon, path);
    return true;
}

static bool UnmountAddon(const std::string& addon)
{
    const auto it = std::ranges::find(s_MountedAddons, addon);
    if (it == s_MountedAddons.end())
        return false;

    char path[ADDON_PATH_LENGTH];
    BuildAddonPath(addon.c_str(), path, sizeof(path), true);
    g_pFullFileSystem->RemoveSearchPath(path, "GAME");
    s_MountedAddons.erase(it);
    return true;
}

static void UnmountAllAddons()
{
    for (const auto& addon : s_MountedAddons)
    {
        char path[ADDON_PATH_LENGTH];
        BuildAddonPath(addon.c_str(), path, sizeof(path), true);
        g_pFullFileSystem->RemoveSearchPath(path, "GAME");
    }
    s_MountedAddons.clear();
}

static void RefreshAddons(bool reloadMap)
{
    if (!g_AddonManager.IsActive())
    {
        UnmountAllAddons();
        return;
    }

    const auto addons = GetServerAddons();

    // drop addons no longer listed and the workshop map the engine mounts itself, this needs no UGC
    for (auto i = s_MountedAddons.size(); i-- > 0;)
    {
        if (const auto addon = s_MountedAddons[i]; addon == s_CurrentWorkshopMap || std::ranges::find(addons, addon) == addons.end())
            UnmountAddon(addon);
    }

    // mounting reads the item state, what is mounted stays until the Steam API is back
    if (!HasUGC())
        return;

    const auto mountedBefore = s_MountedAddons.size();
    bool       allMounted    = true;
    for (const auto& addon : addons)
    {
        // an addon being updated is mounted again once its download finishes (Windows locks mounted files)
        if (IsDownloading(strtoull(addon.c_str(), nullptr, 10)) || !MountAddon(addon.c_str()))
            allMounted = false;
    }

    LogInfo("[Addons] Load complete -> mounted=%zu/%zu [%s]",
            s_MountedAddons.size(), addons.size(), StringJoin(s_MountedAddons, ", ").c_str());

    // reload only to apply newly mounted addons, an unchanged set or client-only addons would just drop every player
    if (allMounted && reloadMap && s_MountedAddons.size() > mountedBefore)
        g_AddonManager.ReloadMap();
}

static bool IsServerAddon(uint64_t fileId)
{
    return std::ranges::find(g_AddonManager.GetAddons(), fileId) != g_AddonManager.GetAddons().end();
}

static void RemountAddon(uint64_t fileId)
{
    if (std::ranges::find(g_AddonManager.GetActiveAddons(), fileId) != g_AddonManager.GetActiveAddons().end())
        MountAddon(std::to_string(fileId).c_str());
}

static void FinishReloadBatch()
{
    const auto reloadPending = [](const auto& e) { return e.reloadMap; };
    if (std::ranges::any_of(s_DownloadQueue, reloadPending) || std::ranges::any_of(s_PreLoginDownloads, reloadPending))
        return;

    if (!std::exchange(s_bReloadBatchSucceeded, false))
    {
        LogInfo("[Addons] No download needs a map reload, skipping it");
        return;
    }

    LogInfo("[Addons] All downloads complete, reloading map");
    g_AddonManager.ReloadMap();
}

void AddonsOnDownloadItemResult(uint64_t fileId, bool success, int eResult)
{
    bool deferredReload    = false;
    bool deferredAutoMount = false;
    if (const auto deferred = std::ranges::find_if(s_PreLoginDownloads, [&](const auto& e) { return e.fileId == fileId; });
        deferred != s_PreLoginDownloads.end())
    {
        deferredReload    = deferred->reloadMap;
        deferredAutoMount = deferred->autoMount;
        s_PreLoginDownloads.erase(deferred);
    }

    const auto it = std::ranges::find_if(s_DownloadQueue, [&](const auto& e) { return e.fileId == fileId; });
    if (it == s_DownloadQueue.end())
    {
        // erased from the deferred list above, nothing else settles its reload batch
        if (deferredReload)
        {
            if (success && (!deferredAutoMount || IsServerAddon(fileId)))
                s_bReloadBatchSucceeded = true;
            FinishReloadBatch();
        }
        return;
    }

    const auto entry = *it;
    s_DownloadQueue.erase(it);

    if (success)
    {
        LogInfo("[Addons] Addon %llu downloaded", fileId);
        if (entry.reloadMap && entry.autoMount && !IsServerAddon(fileId))
            LogInfo("[Addons] Addon %llu is no longer a server addon, not reloading for it", fileId);
        else if (entry.reloadMap)
            s_bReloadBatchSucceeded = true;
    }
    else
        LogInfo("[Addons] Addon %llu download failed (%d)", fileId, eResult);

    if (entry.remount)
        RemountAddon(fileId);

    if (entry.reloadMap)
        FinishReloadBatch();
}

bool AddonsUpdateAddon(uint64_t fileId, bool reloadMap)
{
    if (!HasUGC() || fileId == 0)
        return false;

    if (IsDownloading(fileId))
        return DownloadAddon(fileId, reloadMap, false);

    // the engine keeps a mounted vpk open, on Windows that locks it and the update fails
    // with k_EResultLockingFailed, so unmount first and mount again once the download finishes
    const auto addon   = std::to_string(fileId);
    const auto remount = UnmountAddon(addon);

    if (!DownloadAddon(fileId, reloadMap, remount))
    {
        if (remount)
            MountAddon(addon.c_str());
        return false;
    }

    return true;
}

void AddonsSetOptions(double clientTimeout, double connectionTimeout, double cacheDuration, bool debug)
{
    s_flClientTimeout     = clientTimeout;
    s_flConnectionTimeout = connectionTimeout;
    s_flCacheDuration     = cacheDuration;
    s_bDebug              = debug;
}

void AddonsOnSteamApiActivated()
{
    // downloads started before a deactivation lost their callback with the old api context, start them again
    // (forced updates and manual downloads too, the refresh below only covers missing server addons)
    bool reloadDropped = false;
    for (auto it = s_DownloadQueue.begin(); it != s_DownloadQueue.end();)
    {
        if (g_pSteamApiProxy->DownloadItem(it->fileId, false))
        {
            ++it;
            continue;
        }

        LogInfo("[Addons] Failed to restart download for %llu", it->fileId);
        const auto entry = *it;
        it               = s_DownloadQueue.erase(it);
        if (entry.remount)
            RemountAddon(entry.fileId);
        DeferDownload(entry.fileId, entry.reloadMap, entry.autoMount);
        reloadDropped |= entry.reloadMap;
    }

    if (g_AddonManager.IsActive() && engine && engine->IsDedicatedServer())
    {
        LogInfo("[Addons] Steam API activated, refreshing addons");
        RefreshAddons(true);
    }

    if (reloadDropped)
        FinishReloadBatch();
}

void AddonsOnSteamServersConnected()
{
    if (s_PreLoginDownloads.empty() || !HasUGC())
        return;

    LogInfo("[Addons] Logged on to Steam, retrying %zu download(s)", s_PreLoginDownloads.size());

    // retried as updates, a mounted addon has to be unmounted first or Windows locks the vpk
    bool reloadRequested = false;
    for (const auto& e : std::exchange(s_PreLoginDownloads, {}))
    {
        if (e.autoMount)
            DownloadAddon(e.fileId, e.reloadMap, false, true);
        else
            AddonsUpdateAddon(e.fileId, e.reloadMap);
        reloadRequested |= e.reloadMap;
    }

    // a retry that failed to start is dropped, finish its batch unless the others are still queued
    if (reloadRequested)
        FinishReloadBatch();
}

static void ResetClientCache(AddonsClientInfo_t& info)
{
    for (const auto& addon : info.downloadedAddons)
        AppendUnique(info.unverified, addon);

    // the pending addon stays, it is what stops RefreshClient from sending a second CHANGELEVEL to a client
    // still downloading, which the client rejects and drops back to the main menu
    if (!info.currentPendingAddon.empty())
        AppendUnique(info.unverified, info.currentPendingAddon);

    info.downloadedAddons.clear();
}

void AddonsResetClientCache(SteamId_t steamId)
{
    if (steamId == 0)
    {
        for (auto& [id, info] : s_ClientInfos)
            ResetClientCache(info);
    }
    else if (const auto it = s_ClientInfos.find(steamId); it != s_ClientInfos.end())
    {
        ResetClientCache(it->second);
    }
}

void AddonsMarkAddonUpdated(uint64_t fileId)
{
    const auto addon = std::to_string(fileId);

    // not limited to the server's client list, clients are off it while a map change loads
    for (auto& [steamId, info] : s_ClientInfos)
    {
        std::erase(info.downloadedAddons, addon);

        if (Contains(info.mounted, addon) || info.currentPendingAddon == addon)
            AppendUnique(info.reverify, addon);
    }
}

void AddonsOnClientConnected(SteamId_t steamId)
{
    if (const auto it = s_ClientInfos.find(steamId); it != s_ClientInfos.end())
        it->second.newConnection = true;
}

void AddonsSetRefreshSending(bool sending)
{
    s_bRefreshSending = sending;
}

void AddonsCancelRefresh(SteamId_t steamId)
{
    if (const auto it = s_ClientInfos.find(steamId); it != s_ClientInfos.end())
        it->second.currentPendingAddon.clear();
}

static void QueryClientAddons(CServerSideClient* pClient, AddonsClientInfo_t& info)
{
    uint64_t        buffer[MAX_CLIENT_ADDONS];
    NativeFixedSpan span(buffer, 0, MAX_CLIENT_ADDONS);
    forwards::OnClientQueryAddons->Invoke(pClient, &span);

    info.addons.clear();
    for (int i = 0; i < std::min(span.m_nCount, MAX_CLIENT_ADDONS); i++)
    {
        if (buffer[i] > 0)
            info.addons.push_back(std::to_string(buffer[i]));
    }
}

std::string AddonsPrepareRefresh(CServerSideClient* pClient, bool resetCache)
{
    const auto steamId = pClient->GetSteamId();
    auto&      info    = s_ClientInfos[steamId];

    if (!info.currentPendingAddon.empty())
        return {};

    if (resetCache)
    {
        for (const auto& addon : info.downloadedAddons)
        {
            if (addon != s_CurrentWorkshopMap)
                AppendUnique(info.unverified, addon);
        }

        info.downloadedAddons.clear();

        // the client is in game, so it already has the map
        if (!s_CurrentWorkshopMap.empty())
            info.downloadedAddons.push_back(s_CurrentWorkshopMap);
    }

    // pick up addons the listeners added since the client connected
    QueryClientAddons(pClient, info);

    return GetRedirectTarget(steamId, info);
}

void AddonsOnHostStateRequestPre(CHostStateRequest* pRequest)
{
    s_CurrentWorkshopMap.clear();

    // without a cache a reconnect after the map change goes through the download flow again,
    // an in-place change records again what stays mounted
    if (s_flCacheDuration < 0)
    {
        for (auto& [steamId, info] : s_ClientInfos)
            info.downloadedAddons.clear();
    }

    if (!g_AddonManager.IsActive())
        return;

    if (s_bDebug)
    {
        LOG("HostStateRequest -> Addons=[%s] LevelName=[%s] ChangeLevel=%s",
            pRequest->m_Addons.Get(), pRequest->m_LevelName.Get(), BooleanSTR(pRequest->m_bChangeLevel));
    }

    s_CurrentWorkshopMap = g_AddonManager.GetWorkshopMap();

    // nothing to add (client addons only), leave the engine's own value
    if (const auto addons = GetClientAddons(0); !addons.empty())
        pRequest->m_Addons = StringJoin(addons, ",").c_str();

    LOG("HostStateRequest --> Addons=[%s] workshop_map=%s official=%s",
        pRequest->m_Addons.Get(), s_CurrentWorkshopMap.c_str(), BooleanSTR(g_AddonManager.IsOfficialWorkshopMap()));
}

void AddonsOnSignonStateNetMessagePre(INetChannel* pNetChannel, CNetMessagePB<CNETMsg_SignonState>* pData)
{
    const auto pClient = GetClientByNetChannel(pNetChannel);
    if (!pClient || pClient->IsFakeClient())
        return;

    const auto steamId = pClient->GetSteamId();
    if (steamId == 0)
        return;

    auto& info          = s_ClientInfos[steamId];
    info.lastActiveTime = Plat_FloatTime();

    if (s_bDebug)
        LOG("SignonState -> Steam=%llu State=%d Addons=[%s]", steamId, pData->signon_state(), pData->addons().c_str());

    if (pData->signon_state() == SIGNONSTATE_CHANGELEVEL)
    {
        if (s_bRefreshSending)
        {
            if (!pData->addons().empty())
                SetPendingAddon(info, pData->addons());
            return;
        }

        // an engine map change: still on the old level, and the module already saw OnClientDisconnected
        // (engine 20261217: Inactivate disconnects the client at 0x1800ba8de before sending this), so the
        // listeners are not asked here but on the new level's CheckConnect
        const auto all = GetClientAddons(steamId);
        if (all.empty())
        {
            info.mounted.clear();
            info.inPlaceChanged = true;
            return;
        }

        std::vector<std::string> keep;
        std::string              prefix;

        if (!StrIsNumber(all[0]))
        {
            keep.push_back(all[0]);
            for (size_t i = 1; i < all.size(); i++)
            {
                if (StrIsNumber(all[i]) && Contains(info.mounted, all[i]) && !Contains(info.reverify, all[i]))
                    keep.push_back(all[i]);
            }
        }
        else
        {
            // HACK Valve 24/7/27: sending 2+ ids on a native changelevel stalls the client
            std::string target;
            if (const auto it = std::ranges::find_if(all, [&](const auto& addon) { return !Contains(info.mounted, addon); });
                it != all.end())
                target = *it;
            else if (all[0] == s_CurrentWorkshopMap && Contains(info.reverify, all[0]))
                target = all[0];

            if (!target.empty())
            {
                pData->set_addons(target);
                SetPendingAddon(info, target);
                return;
            }

            for (const auto& addon : all)
            {
                if (!Contains(info.reverify, addon))
                    keep.push_back(addon);
            }
            if (keep.empty())
                keep = all;

            // the client reads no id from a leading comma and changes level in place, keeping its connection
            prefix = ",";
        }

        for (const auto& addon : all)
        {
            if (Contains(info.reverify, addon) && !Contains(keep, addon))
                std::erase(info.downloadedAddons, addon);
        }

        // skipping these keeps a deliberate clear (MarkAddonUpdated, ResetClientCache, refresh) for the next reconnect
        // the allowed addon waits for the new level's CheckConnect, a client still downloading it drops back to the main menu
        for (const auto& addon : keep)
        {
            if (StrIsNumber(addon) && addon != info.allowedAddon && !Contains(info.reverify, addon) && !Contains(info.unverified, addon))
                AppendUnique(info.downloadedAddons, addon);
        }

        pData->set_addons(prefix + StringJoin(keep, ","));
        info.mounted        = std::move(keep);
        info.inPlaceChanged = true;
        return;
    }

    const auto target = GetRedirectTarget(steamId, info);
    if (target.empty())
        return;

    SetPendingAddon(info, target);
    pData->set_addons(target);
    pData->set_signon_state(SIGNONSTATE_CHANGELEVEL);
}

BeginStaticHookScope(ReplyConnection)
{
    DeclareStaticDetourHook(ReplyConnection, void, (CNetworkGameServer * pServer, CServerSideClient * pClient))
    {
        if (!g_AddonManager.IsActive() || pClient->IsFakeClient())
            return ReplyConnection(pServer, pClient);

        const auto steamId = pClient->GetSteamId();
        if (steamId == 0)
            return ReplyConnection(pServer, pClient);

        auto& info = s_ClientInfos[steamId];

        const auto reply = [&](const std::vector<std::string>& addons) {
            if (addons.empty())
                return ReplyConnection(pServer, pClient);

            const std::string originalAddons = pServer->GetAddonName() ? pServer->GetAddonName() : "";

            pServer->SetAddonName(StringJoin(addons, ",").c_str());
            ReplyConnection(pServer, pClient);
            pServer->SetAddonName(originalAddons.c_str());
        };

        // engine 20261217 also replies to a resent C2S_CONNECT (0x1800a2e13) and every tick before the first packet
        // (0x18009bc94), neither goes through Connected; the answer must not flip within one connection
        if (!info.newConnection && info.locked)
        {
            if (info.lockedKick)
            {
                s_TimedOutClients.push_back(steamId);
                return;
            }
            return reply(info.lockedAddons);
        }

        info.newConnection = false;
        info.allowedAddon.clear();

        const auto now  = Plat_FloatTime();
        const auto idle = now - info.lastActiveTime;

        if (s_flCacheDuration > 0 && idle > s_flCacheDuration)
        {
            if (s_bDebug)
                LOG("ReplyConnection -> %llu has not connected for a while, clearing the cache", steamId);

            info.currentPendingAddon.clear();
            info.downloadedAddons.clear();
        }
        info.lastActiveTime = now;

        QueryClientAddons(pClient, info);

        const auto allAddons = GetClientAddons(steamId);
        if (allAddons.empty())
        {
            info.currentPendingAddon.clear();
            LockConnection(info, {}, false);
            info.mounted = SplitAddons(pServer->GetAddonName());
            return ReplyConnection(pServer, pClient);
        }

        // the timeout catches a client bouncing back without accepting the addon, one that was away longer
        // than the timeout (downloading a large addon, or gave up and came back later) starts over
        if (!info.connecting || idle > s_flConnectionTimeout)
        {
            info.connecting          = true;
            info.connectionStartTime = now;
        }
        else if (s_flConnectionTimeout > 0 && (now - info.connectionStartTime) > s_flConnectionTimeout)
        {
            // restart the timer here, the deferred kick misses a client that is already gone
            // and a stale start time would then time out every later attempt
            info.connecting = false;
            LockConnection(info, {}, true);
            info.mounted.clear();

            // kicking right now crashes on Windows, defer to the next frame
            s_TimedOutClients.push_back(steamId);
            return;
        }

        // the client checks only the first id and mounts the rest as is (a stale vpk mounted, a missing one skipped)
        std::string allowed;
        if (!IsDownloaded(info, allAddons[0]))
        {
            allowed = allAddons[0];
        }
        else if (const auto& pending = info.currentPendingAddon;
                 !pending.empty() && Contains(allAddons, pending) && !IsDownloaded(info, pending)
                 && !Contains(info.reverify, pending) && !Contains(info.unverified, pending))
        {
            if (s_flClientTimeout <= 0 || now - info.redirectTime < s_flClientTimeout)
                allowed = pending;
            else
                LogInfo("[Addons] %llu came back %.1fs after the redirect to %s, over the %.1fs timeout, not accepting it",
                        steamId, now - info.redirectTime, pending.c_str(), s_flClientTimeout);
        }

        std::vector<std::string> clientAddons;
        for (const auto& addon : allAddons)
        {
            if (IsDownloaded(info, addon) || addon == allowed)
                clientAddons.push_back(addon);
        }

        if (s_bDebug)
        {
            LOG("ReplyConnection -> Steam=%llu Addons=[%s] allowed=%s (original=[%s])",
                steamId, StringJoin(clientAddons, ",").c_str(), allowed.c_str(), pServer->GetAddonName() ? pServer->GetAddonName() : "");
        }

        info.allowedAddon = allowed;
        info.mounted      = clientAddons;
        LockConnection(info, clientAddons, false);

        reply(clientAddons);
    }
}

BeginStaticHookScope(ScriptGetAddon)
{
    // returns the first id of the engine's mounted addon list, workshop save data is read and written under it, keep it the workshop map
    // the old level's scripts still run (and save their data) between the host state request and the next level, so
    // this follows the loaded level instead of the requested one (MAM 3e04eff)
    DeclareStaticDetourHook(ScriptGetAddon, uint64_t, ())
    {
        if (s_ScriptWorkshopMap.empty())
            return ScriptGetAddon();

        const auto id = strtoull(s_ScriptWorkshopMap.c_str(), nullptr, 10);
        return id > 0 ? id : ScriptGetAddon();
    }
}

static void OnClientConnectPre(PlayerSlot_t slot, const char* /*name*/, SteamId_t steamId, bool bot)
{
    if (bot || !g_AddonManager.IsActive())
        return;

    auto& info = s_ClientInfos[steamId];

    info.connecting = false;

    // an in-place map change never replies to the connection again
    if (info.inPlaceChanged)
    {
        const auto pClient = sv->GetClient(slot);
        AssertPtr(pClient);

        QueryClientAddons(pClient, info);
        info.inPlaceChanged = false;
    }

    // marked or reset after the connection was locked, left for the next reconnect or map change to verify
    if (!info.allowedAddon.empty() && !Contains(info.reverify, info.allowedAddon) && !Contains(info.unverified, info.allowedAddon))
    {
        AppendUnique(info.downloadedAddons, info.allowedAddon);

        if (s_bDebug)
            LOG("ClientConnect -> %llu connected with the allowed addon %s", steamId, info.allowedAddon.c_str());
    }

    info.allowedAddon.clear();
    info.currentPendingAddon.clear();

    info.lastActiveTime = Plat_FloatTime();
}

static void OnClientDisconnectPost(PlayerSlot_t /*slot*/, int32_t /*reason*/, const char* /*name*/, SteamId_t steamId)
{
    if (steamId == 0 || !g_AddonManager.IsActive())
        return;

    auto& info          = s_ClientInfos[steamId];
    info.lastActiveTime = Plat_FloatTime();
    info.connecting     = false;

    // without a cache a client that really leaves goes through the download flow again when it rejoins,
    // one leaving to download its pending addon (refresh, the next addon of the flow) keeps the history
    if (s_flCacheDuration < 0 && info.currentPendingAddon.empty())
        info.downloadedAddons.clear();
}

static void OnClientActivatePost(PlayerSlot_t /*slot*/, const char* /*name*/, SteamId_t steamId)
{
    if (steamId == 0 || !g_AddonManager.IsActive())
        return;

    s_ClientInfos[steamId].currentPendingAddon.clear();
}

static void OnGameFrame(bool /*sim*/, bool /*first*/, bool /*last*/)
{
    if (!sv || !g_AddonManager.IsActive())
        return;

    if (!s_TimedOutClients.empty())
    {
        const auto pClients = sv->GetClients();
        for (auto i = pClients->Count() - 1; i >= 0; i--)
        {
            const auto pClient = pClients->Element(i);
            if (!pClient || std::ranges::find(s_TimedOutClients, pClient->GetSteamId()) == s_TimedOutClients.end())
                continue;

            engine->KickClient(pClient->GetSlot(), "Required Workshop addon download was not accepted in time", IServerGameClient::NETWORK_DISCONNECT_TIMEDOUT);
            s_ClientInfos[pClient->GetSteamId()].connecting = false;
        }
        s_TimedOutClients.clear();
    }

    static double s_flNextUpdate = 0;
    const auto    flTime         = Plat_FloatTime();
    if (flTime <= s_flNextUpdate)
        return;
    s_flNextUpdate = flTime + 1.0;

    const auto pClients = sv->GetClients();
    for (auto i = pClients->Count() - 1; i >= 0; i--)
    {
        const auto pClient = pClients->Element(i);
        if (!pClient || !pClient->IsInGame() || pClient->IsFakeClient())
            continue;

        if (const auto steamId = pClient->GetSteamId(); steamId != 0)
            s_ClientInfos[steamId].lastActiveTime = flTime;
    }

    PrintDownloadProgress();
}

static void OnServerInitPre()
{
    s_ScriptWorkshopMap = s_CurrentWorkshopMap;
}

static void OnServerInitPost()
{
    // kicks deferred on a map without addons never ran, do not apply them to this one
    s_TimedOutClients.clear();

    if (engine && engine->IsDedicatedServer())
        RefreshAddons(false);
}

void InstallAddonsHooks()
{
    g_pHookManager->Hook_ClientConnect(HookType_Pre, OnClientConnectPre);
    g_pHookManager->Hook_ClientDisconnect(HookType_Post, OnClientDisconnectPost);
    g_pHookManager->Hook_ClientActivate(HookType_Post, OnClientActivatePost);
    g_pHookManager->Hook_GameFrame(HookType_Post, OnGameFrame);
    g_pHookManager->Hook_ServerInit(HookType_Pre, OnServerInitPre);
    g_pHookManager->Hook_ServerInit(HookType_Post, OnServerInitPost);

    SHOOK(ReplyConnection);
    SHOOK(ScriptGetAddon);
}
