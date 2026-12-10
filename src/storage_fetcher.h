#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <future>
#include <map>
#include <mutex>
#include <string>

#include <package_downloader_lib.h>

/**
 * lgpd::Fetcher backed by the Logos storage network: fetches an artifact
 * by CID through storage_module.
 */
class StorageFetcher : public lgpd::Fetcher {
public:
    // Extract Storage Module function types to make tests easier.
    using DownloadToUrl = std::function<std::string(const std::string& cid, const std::string& filePath)>;
    using Unsubscribe = std::function<void()>;
    using OnStorageDownloadDone = std::function<Unsubscribe(std::function<void(const std::string& payload)>)>;
    using OnStorageDownloadProgress = std::function<Unsubscribe(std::function<void(const std::string& payload)>)>;
    using DownloadCancel = std::function<std::string(const std::string& cid)>;
    using DownloadManifest = std::function<std::string(const std::string& cid)>;
    using OnStorageDownloadManifestDone = std::function<Unsubscribe(std::function<void(const std::string& payload)>)>;

    // Sets isNameKey: true for a name key, false for a dataset CID.
    // Returns the error when the key can't be checked, otherwise "".
    using IsNameKey = std::function<std::string(const std::string& key, bool& isNameKey)>;
    using NameResolve = std::function<std::string(const std::string& nameKey)>;
    using OnStorageNameResolveDone = std::function<Unsubscribe(std::function<void(const std::string& payload)>)>;
    using NodeRunning = std::function<bool()>;
    using Network = std::function<std::string()>;

    // Brings the node up if need be and waits for it, up to the timeout: ""
    // once it runs, otherwise why it cannot be used.
    using AwaitNode = std::function<std::string(std::chrono::milliseconds timeout)>;

    // Default timeout for the manifest: 60 seconds.
    // Default timeout for a name key resolve: 60 seconds.
    // The transfer has no total limit: it gives up
    // after 60 seconds without a progress event.
    // A node that is not running gets 10 seconds to start (canHandle).
    // An index (get) then gets 50 seconds in all: the resolve, the manifest and
    // the transfer. So Logos Storage takes 60 seconds at most, then the catalog
    // read falls back to HTTP.
    StorageFetcher(
        DownloadToUrl downloadToUrl,
        OnStorageDownloadDone onStorageDownloadDone,
        OnStorageDownloadProgress onStorageDownloadProgress,
        DownloadCancel downloadCancel,
        DownloadManifest downloadManifest,
        OnStorageDownloadManifestDone onStorageDownloadManifestDone,
        IsNameKey isNameKey,
        NameResolve nameResolve,
        OnStorageNameResolveDone onStorageNameResolveDone,
        NodeRunning nodeRunning,
        Network network,
        std::chrono::milliseconds stallTimeout = std::chrono::seconds(60),
        std::chrono::milliseconds manifestTimeout = std::chrono::seconds(60),
        std::chrono::milliseconds resolveTimeout = std::chrono::seconds(60),
        AwaitNode awaitNode = {},
        std::chrono::milliseconds startTimeout = std::chrono::seconds(10),
        std::chrono::milliseconds storageIndexTimeout = std::chrono::seconds(50));

    ~StorageFetcher() override;

    // Takes the storage_module subscriptions, once. Called on its first
    // `ready`: a host without the module then keeps no pending subscriptions.
    void subscribe();

    // Fails the downloads in flight with `reason`, and every later one.
    void cancelPendingDownloads(const std::string& reason = "the module is unloading");

    // Accepts a logos: url on the storage network.
    // If the network matches, it starts the node and waits for it (awaitNode).
    bool canHandle(const std::string& url) const override;

    std::string network() const override;

    lgpd::FetchResult get(const std::string& cid, std::string& out) override;
    lgpd::FetchResult getToFile(const std::string& url, const std::string& path) override;
    lgpd::FetchResult getToFile(const std::string& url, const std::string& path,
                                const lgpd::ProgressFn& onProgress) override;

private:
    lgpd::FetchResult fetchManifest(const std::string& cid, std::chrono::milliseconds timeout);

    // On success, cid is the dataset CID that the name record gives.
    lgpd::FetchResult resolveName(const std::string& nameKey, std::string& cid,
                                  std::chrono::milliseconds timeout);
    // Gives up at `endBy`, whatever the other timeouts.
    lgpd::FetchResult fetchToFile(const std::string& url, const std::string& path,
                                  const lgpd::ProgressFn& onProgress,
                                  std::chrono::milliseconds resolveTimeout,
                                  std::chrono::milliseconds manifestTimeout,
                                  std::chrono::steady_clock::time_point endBy);

    void onDownloadDone(const std::string& payload);
    void onDownloadProgress(const std::string& payload);
    void onManifestDone(const std::string& payload);
    void onNameResolveDone(const std::string& payload);

    struct Resolved {
        lgpd::FetchResult result;
        std::string cid;
    };

    struct Pending {
        std::promise<lgpd::FetchResult> result;
        lgpd::ProgressFn onProgress;
        std::uint64_t received = 0;
        std::chrono::steady_clock::time_point lastProgress;
    };

    DownloadToUrl m_downloadToUrl;
    DownloadCancel m_downloadCancel;
    DownloadManifest m_downloadManifest;
    IsNameKey m_isNameKey;
    NameResolve m_nameResolve;

    OnStorageDownloadDone m_onStorageDownloadDone;
    OnStorageDownloadProgress m_onStorageDownloadProgress;
    OnStorageDownloadManifestDone m_onStorageDownloadManifestDone;
    OnStorageNameResolveDone m_onStorageNameResolveDone;
    NodeRunning m_nodeRunning;
    Network m_network;
    AwaitNode m_awaitNode;

    std::chrono::milliseconds m_stallTimeout;
    std::chrono::milliseconds m_manifestTimeout;
    std::chrono::milliseconds m_resolveTimeout;
    std::chrono::milliseconds m_startTimeout;
    std::chrono::milliseconds m_storageIndexTimeout;

    std::mutex m_mutex;

    // Guarded by m_mutex: subscribe() runs on the main thread, downloads on workers.
    bool m_subscribed = false;
    Unsubscribe m_unsubscribeDone;
    Unsubscribe m_unsubscribeProgress;
    Unsubscribe m_unsubscribeManifest;
    Unsubscribe m_unsubscribeNameResolve;

    // Set by cancelPendingDownloads(): the error of every download from then on.
    std::string m_cancelled;
    std::map<std::string, Pending> m_pending;
    std::map<std::string, std::promise<lgpd::FetchResult>> m_pendingManifests;
    std::map<std::string, std::promise<Resolved>> m_pendingResolves;
};
