// Mock lgpd::PackageDownloaderLib for package_downloader_module unit tests
// (link-time substitution).
//
// Every method PackageDownloaderImpl calls on the library returns a JSON
// `std::string` (or, for the registry mutators, an error string), so —
// unlike package_manager_module, which needs struct registries — a plain
// LogosCMockStore string slot is enough. Each method records its call (so
// tests can assert it ran) and returns whatever the test configured via
// `t.mockCFunction("<key>").returns("<json-or-error>")`, falling back to a
// safe default when unset.
//
// Defaults when a test doesn't configure a return:
//   listRepositoriesJson / getCatalog*Json / resolveDependenciesJson → "[]"
//     (valid empty results — LogosList::parse won't throw)
//   refreshCatalogs / registry mutators → "" (empty == success)
//   downloadPackage → "" (empty path == download failure, per the impl's
//     pinnedDownload contract — a success test configures a path)
//   downloadSource → "" (source used to download the package)
//   catalogRevision → 0 (a test sets it to say the lib's catalog moved)

#include <logos_clib_mock.h>
#include <package_downloader_lib.h>   // resolves to tests/stubs/package_downloader_lib.h
#include "mock_package_downloader_lib.h"

#include <string>

std::function<void()> duringDownloadPackage;
std::vector<std::string> mockTransports = {"http"};

namespace {

// Configured return for `key`, or `fallback` when the test left it unset.
// LOGOS_CMOCK_RETURN_STRING yields "" for an unset key; we can't tell that
// apart from an explicitly-configured "", which is fine here — every key
// whose fallback differs from "" (the JSON ones) is one a test sets only
// when it wants non-empty output.
std::string mockStr(const char* key, const char* fallback) {
    const char* r = LOGOS_CMOCK_RETURN_STRING(key);
    return (r && r[0]) ? std::string(r) : std::string(fallback);
}

} // namespace

namespace lgpd {

// ── PackageDownloaderLib ────────────────────────────────────────────────

PackageDownloaderLib::PackageDownloaderLib() {
    LOGOS_CMOCK_RECORD("PackageDownloaderLib_ctor");
}

PackageDownloaderLib::PackageDownloaderLib(std::string /*configPath*/) {
    LOGOS_CMOCK_RECORD("PackageDownloaderLib_ctor");
}

PackageDownloaderLib::~PackageDownloaderLib() {
    LOGOS_CMOCK_RECORD("PackageDownloaderLib_dtor");
}

RepositoryRegistry& PackageDownloaderLib::registry() { return registry_; }
const RepositoryRegistry& PackageDownloaderLib::registry() const { return registry_; }

std::string PackageDownloaderLib::listRepositoriesJson() {
    LOGOS_CMOCK_RECORD("listRepositoriesJson");
    return mockStr("listRepositoriesJson", "[]");
}

std::string PackageDownloaderLib::getCatalogJson() {
    LOGOS_CMOCK_RECORD("getCatalogJson");
    return mockStr("getCatalogJson", "[]");
}

std::string PackageDownloaderLib::getCatalogForRepoJson(const std::string& /*urlOrName*/) {
    LOGOS_CMOCK_RECORD("getCatalogForRepoJson");
    return mockStr("getCatalogForRepoJson", "[]");
}

std::string PackageDownloaderLib::refreshCatalogs() {
    LOGOS_CMOCK_RECORD("refreshCatalogs");
    return mockStr("refreshCatalogs", "");   // empty == success
}

uint64_t PackageDownloaderLib::catalogRevision() const {
    return std::stoull(mockStr("catalogRevision", "0"));
}

std::string PackageDownloaderLib::downloadPackage(const std::string& repoUrlOrName,
                                                  const std::string& packageName,
                                                  std::string& errorMessage,
                                                  const std::string& version,
                                                  const std::string& rootHash,
                                                  const std::string& outputDir,
                                                  const ProgressFn& onProgress,
                                                  std::string* source) {
    return downloadPackage(repoUrlOrName, packageName, errorMessage, version,
                           rootHash, outputDir, onProgress, source, CancelFn{});
}

std::string PackageDownloaderLib::downloadPackage(const std::string& /*repoUrlOrName*/,
                                                  const std::string& /*packageName*/,
                                                  std::string& errorMessage,
                                                  const std::string& /*version*/,
                                                  const std::string& /*rootHash*/,
                                                  const std::string& /*outputDir*/,
                                                  const ProgressFn& onProgress,
                                                  std::string* source,
                                                  const CancelFn& isCancelled,
                                                  const TransportFn& onTransport) {
    LOGOS_CMOCK_RECORD("downloadPackage");
    if (isCancelled && isCancelled()) {
        errorMessage = "download cancelled";
        return {};
    }
    if (duringDownloadPackage) {
        duringDownloadPackage();
    }
    if (isCancelled && isCancelled()) {
        errorMessage = "download cancelled";
        return {};
    }
    // Replay a fixed two-sample transfer so tests can assert the impl turns
    // lib progress into `downloadProgress` events, tagged with the right
    // package name. The real lib rate-limits before this point, so a mock
    // that emitted a realistic per-chunk storm would be modelling the wrong
    // contract — these are the samples that already survived the throttle.
    for (const std::string& transport : mockTransports) {
        if (onTransport) onTransport(transport);
        if (onProgress) onProgress(0, 4096);
    }
    if (onProgress) {
        onProgress(4096, 4096);
    }
    if (source) {
        *source = mockStr("downloadSource", "");
    }

    return mockStr("downloadPackage", "");   // empty path == failure
}

std::string PackageDownloaderLib::resolveDependenciesJson(const std::string& /*dependenciesJson*/,
                                                          const std::string& /*installedPackagesJson*/) {
    LOGOS_CMOCK_RECORD("resolveDependenciesJson");
    return mockStr("resolveDependenciesJson", "[]");
}

void PackageDownloaderLib::setStorageFetcher(std::shared_ptr<Fetcher> /*fetcher*/) {
    LOGOS_CMOCK_RECORD("setStorageFetcher");
}

// ── RepositoryRegistry ──────────────────────────────────────────────────

std::string RepositoryRegistry::addRepository(const std::string& /*url*/) {
    LOGOS_CMOCK_RECORD("addRepository");
    return mockStr("addRepository", "");   // empty == success
}

std::string RepositoryRegistry::removeRepository(const std::string& /*url*/) {
    LOGOS_CMOCK_RECORD("removeRepository");
    return mockStr("removeRepository", "");
}

std::string RepositoryRegistry::setEnabled(const std::string& /*url*/, bool /*enabled*/) {
    LOGOS_CMOCK_RECORD("setEnabled");
    return mockStr("setEnabled", "");
}

// The names, as a JSON array in the "logosNames" mock: none by default.
std::vector<std::string> RepositoryRegistry::logosNames() const {
    LOGOS_CMOCK_RECORD("logosNames");
    std::vector<std::string> names;
    const std::string list = mockStr("logosNames", "[]");
    // ["a","b"]: names never hold a quote.
    for (size_t at = list.find('"'); at != std::string::npos; at = list.find('"', at + 1)) {
        const size_t end = list.find('"', at + 1);
        if (end == std::string::npos) break;
        names.push_back(list.substr(at + 1, end - at - 1));
        at = end;
    }
    return names;
}

DownloadSource persistedDownloadSource = DownloadSource::Any;

RepositoryRegistry::RepositoryRegistry() : downloadSource_(persistedDownloadSource) {}

DownloadSource RepositoryRegistry::downloadSource() const {
    return downloadSource_;
}

std::string RepositoryRegistry::setDownloadSource(DownloadSource source) {
    LOGOS_CMOCK_RECORD("setDownloadSource");
    downloadSource_ = source;
    return mockStr("setDownloadSource", "");   // the save error, "" == success
}

// ── Download source names (real logic: the impl parses what callers send) ─

std::string downloadSourceName(DownloadSource source) {
    switch (source) {
        case DownloadSource::Logos: return "logos";
        case DownloadSource::Http:  return "http";
        case DownloadSource::Any:   break;
    }
    return "any";
}

std::optional<DownloadSource> parseDownloadSource(const std::string& name) {
    if (name == "any")   return DownloadSource::Any;
    if (name == "logos") return DownloadSource::Logos;
    if (name == "http")  return DownloadSource::Http;
    return std::nullopt;
}

} // namespace lgpd
