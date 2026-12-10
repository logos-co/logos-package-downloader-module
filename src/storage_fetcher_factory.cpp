#include "storage_fetcher_factory.h"
#include "storage_fetcher.h"

#include "logos_sdk.h"

#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <utility>

namespace {

constexpr int64_t chunkSize = 65536;

// Packages never go over Mix.
constexpr bool isPrivate = false;

// The node neither announces nor serves the packages it downloaded.
constexpr bool advertise = false;

StorageFetcher::Unsubscribe unsubscribeOf(const logos::SubHandle& handle) {
    if (!handle) {
        return {};
    }

    return [handle]() {
        handle.cancel();
    };
}

}

std::shared_ptr<StorageFetcher> makeStorageFetcher(LogosModules& modules,
                                                   StorageFetcher::AwaitNode awaitNode) {
    StorageFetcher::DownloadToUrl downloadToUrl =
        [&modules](const std::string& cid, const std::string& path) {
            const StdLogosResult r =
                modules.storage_module.downloadToUrl(cid, path, false, chunkSize, isPrivate, advertise);

            return r.success ? std::string() : r.error;
        };

    StorageFetcher::OnStorageDownloadDone onStorageDownloadDone =
        [&modules](std::function<void(const std::string&)> callback) {
            return unsubscribeOf(modules.storage_module.onStorageDownloadDone(std::move(callback)));
        };

    StorageFetcher::OnStorageDownloadProgress onStorageDownloadProgress =
        [&modules](std::function<void(const std::string&)> callback) {
            return unsubscribeOf(modules.storage_module.onStorageDownloadProgress(std::move(callback)));
        };

    StorageFetcher::DownloadCancel downloadCancel =
        [&modules](const std::string& cid) {
            const StdLogosResult r = modules.storage_module.downloadCancel(cid);

            return r.success ? std::string() : r.error;
        };

    StorageFetcher::DownloadManifest downloadManifest =
        [&modules](const std::string& cid) {
            const StdLogosResult r = modules.storage_module.downloadManifest(cid, isPrivate, advertise);

            return r.success ? std::string() : r.error;
        };

    StorageFetcher::OnStorageDownloadManifestDone onStorageDownloadManifestDone =
        [&modules](std::function<void(const std::string&)> callback) {
            return unsubscribeOf(modules.storage_module.onStorageDownloadManifestDone(std::move(callback)));
        };

    StorageFetcher::IsNameKey isNameKey =
        [&modules](const std::string& key, bool& isNameKey) {
            const StdLogosResult r = modules.storage_module.isNameKey(key);

            // On a timeout, storage_module gives no error message.
            if (!r.success && r.error.empty()) {
                return std::string("the storage module did not answer whether the key is a name key");
            }

            if (!r.success) {
                return r.error;
            }

            if (!r.value.is_boolean()) {
                return std::string("the storage module did not say if the key is a name key");
            }

            isNameKey = r.value.get<bool>();

            return std::string();
        };

    StorageFetcher::NameResolve nameResolve =
        [&modules](const std::string& nameKey) {
            const StdLogosResult r = modules.storage_module.nameResolve(nameKey);

            return r.success ? std::string() : r.error;
        };

    StorageFetcher::OnStorageNameResolveDone onStorageNameResolveDone =
        [&modules](std::function<void(const std::string&)> callback) {
            return unsubscribeOf(modules.storage_module.onStorageNameResolveDone(std::move(callback)));
        };

    StorageFetcher::NodeRunning nodeRunning =
        [&modules]() {
            return modules.storage_module.isRunning();
        };

    StorageFetcher::Network network =
        [&modules]() {
            return makeNetwork(modules);
        };

    return std::make_shared<StorageFetcher>(downloadToUrl, onStorageDownloadDone,
                                            onStorageDownloadProgress, downloadCancel,
                                            downloadManifest, onStorageDownloadManifestDone,
                                            isNameKey, nameResolve, onStorageNameResolveDone,
                                            nodeRunning, network,
                                            std::chrono::seconds(60), std::chrono::seconds(60),
                                            std::chrono::seconds(60), std::move(awaitNode));
}

std::string makeNetwork(LogosModules& modules) {
    return storageNetwork(modules.modules_state.is_ready("storage_module"), [&modules]() {
        return modules.storage_module.loadConfigOrDefault();
    });
}

// The factory is swapped for a mock in unit tests, which have no logos_sdk.h,
// so we keep watchStorageReady here and don't rely on modules.modules_state in the mock.
std::function<void()> watchStorageReady(LogosModules& modules, std::function<void()> onReady,
                                        std::function<void()> onGone) {
    const logos::SubHandle state = modules.modules_state.onModule_state_changed(
        [onReady, onGone](const std::string& module,
                          const LogosMap&, const LogosMap&,
                          const std::string&,
                          const std::string& newState,
                          const LogosMap&, std::uint64_t) {
            if (module != "storage_module") {
                return;
            }

            if (newState == "ready") {
                onReady();
            } else if (onGone) {
                onGone();
            }
        });

    // storage_module can be ready before this subscription arms: no ready edge
    // arrives then, so the Armed replay checks is_ready once.
    modules.modules_state.onSubscriptionStatus(
        [&modules, onReady](logos::SubStatus status, std::uint64_t) {
            if (status == logos::SubStatus::Armed &&
                modules.modules_state.is_ready("storage_module")) {
                onReady();
            }
        });

    return [&modules, state]() {
        state.cancel();
        modules.modules_state.onSubscriptionStatus({});
    };
}

std::function<void()> watchStorageNode(LogosModules& modules,
                                       std::function<void(const std::string&)> onStarted,
                                       std::function<void(const std::string&)> onStopped) {
    const logos::SubHandle started = modules.storage_module.onStorageStart(std::move(onStarted));
    const logos::SubHandle stopped = modules.storage_module.onStorageStop(std::move(onStopped));

    return [started, stopped]() {
        started.cancel();
        stopped.cancel();
    };
}

StorageNode makeStorageNode(LogosModules& modules) {
    StorageNode node;

    node.isRunning = [&modules](std::function<void(bool)> done) {
        modules.storage_module.isRunningAsync(std::move(done));
    };

    node.loadConfig = [&modules](std::function<void(const std::string&, const std::string&)> done) {
        modules.storage_module.loadConfigOrDefaultAsync([done](StdLogosResult r) {
            if (!r.success) {
                done({}, r.error);
                return;
            }

            if (!r.value.is_string()) {
                done({}, "the storage module did not return a configuration");
                return;
            }

            done(r.value.get<std::string>(), {});
        });
    };

    node.init = [&modules](const std::string& config, std::function<void(bool)> done) {
        modules.storage_module.initAsync(config, std::move(done));
    };

    node.start = [&modules](std::function<void(bool)> done) {
        modules.storage_module.startAsync(std::move(done));
    };

    return node;
}
