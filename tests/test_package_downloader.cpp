// Unit tests for PackageDownloaderImpl — the bridge between the Logos
// module ABI and lgpd::PackageDownloaderLib.
//
// The library is replaced at link time by mocks/mock_package_downloader_lib.cpp
// (see tests/stubs/package_downloader_lib.h for the stubbed surface), so
// these tests exercise the bridge's own logic — JSON pass-through,
// success/error result shaping, the pinned-download mapping, and the
// resolve+download exception fence / error attribution — without any
// real network or disk access.
//
// Each test configures the mocked library's return for a method via
// `t.mockCFunction("<method>").returns("<json-or-error>")` and asserts on
// the LogosMap / LogosList the impl produces.

#include <logos_test.h>
#include "package_downloader_impl.h"
#include "mocks/mock_package_downloader_lib.h"
#include "mocks/mock_storage_fetcher_factory.h"

#include <package_downloader_lib.h>
#include "storage_fetcher.h"

#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

// ── Repository management ────────────────────────────────────────────────

LOGOS_TEST(addRepository_success_when_lib_returns_empty) {
    auto t = LogosTestContext("package_downloader");
    PackageDownloaderImpl impl;
    impl.start();

    // Unset return → mock yields "" → success.
    LogosMap r = impl.addRepository("https://example.com/logos-repo.json");
    LOGOS_ASSERT_TRUE(r["success"].get<bool>());
    LOGOS_ASSERT_FALSE(r.contains("error"));
    LOGOS_ASSERT_TRUE(t.cFunctionCalled("addRepository"));
}

LOGOS_TEST(addRepository_failure_surfaces_error) {
    auto t = LogosTestContext("package_downloader");
    t.mockCFunction("addRepository").returns("not a valid repo URL");
    PackageDownloaderImpl impl;
    impl.start();

    LogosMap r = impl.addRepository("nonsense");
    LOGOS_ASSERT_FALSE(r["success"].get<bool>());
    LOGOS_ASSERT_EQ(r["error"].get<std::string>(), std::string("not a valid repo URL"));
}

LOGOS_TEST(removeRepository_forwards_and_succeeds) {
    auto t = LogosTestContext("package_downloader");
    PackageDownloaderImpl impl;
    impl.start();

    LogosMap r = impl.removeRepository("https://example.com/logos-repo.json");
    LOGOS_ASSERT_TRUE(r["success"].get<bool>());
    LOGOS_ASSERT_TRUE(t.cFunctionCalled("removeRepository"));
}

LOGOS_TEST(setRepositoryEnabled_forwards_and_succeeds) {
    auto t = LogosTestContext("package_downloader");
    PackageDownloaderImpl impl;
    impl.start();

    LogosMap r = impl.setRepositoryEnabled("https://example.com/logos-repo.json", false);
    LOGOS_ASSERT_TRUE(r["success"].get<bool>());
    // The impl calls registry().setEnabled(...) — the mock records "setEnabled".
    LOGOS_ASSERT_TRUE(t.cFunctionCalled("setEnabled"));
}

LOGOS_TEST(listRepositories_parses_json_array) {
    auto t = LogosTestContext("package_downloader");
    t.mockCFunction("listRepositoriesJson").returns(
        R"([{"url":"u1","enabled":true,"isDefault":true,"name":"default"},
            {"url":"u2","enabled":false,"isDefault":false,"name":"mine"}])");
    PackageDownloaderImpl impl;
    impl.start();

    LogosList list = impl.listRepositories();
    LOGOS_ASSERT_EQ(list.size(), static_cast<size_t>(2));
    LOGOS_ASSERT_EQ(list[0]["name"].get<std::string>(), std::string("default"));
    LOGOS_ASSERT_TRUE(list[0]["isDefault"].get<bool>());
    LOGOS_ASSERT_EQ(list[1]["name"].get<std::string>(), std::string("mine"));
    LOGOS_ASSERT_FALSE(list[1]["enabled"].get<bool>());
    LOGOS_ASSERT_TRUE(t.cFunctionCalled("listRepositoriesJson"));
}

LOGOS_TEST(refreshCatalog_success_when_lib_returns_empty) {
    auto t = LogosTestContext("package_downloader");
    PackageDownloaderImpl impl;
    impl.start();

    LogosMap r = impl.refreshCatalog();
    LOGOS_ASSERT_TRUE(r["success"].get<bool>());
    LOGOS_ASSERT_TRUE(t.cFunctionCalled("refreshCatalogs"));
}

LOGOS_TEST(refreshCatalog_failure_surfaces_error) {
    auto t = LogosTestContext("package_downloader");
    t.mockCFunction("refreshCatalogs").returns("repo X unreachable");
    PackageDownloaderImpl impl;
    impl.start();

    LogosMap r = impl.refreshCatalog();
    LOGOS_ASSERT_FALSE(r["success"].get<bool>());
    LOGOS_ASSERT_EQ(r["error"].get<std::string>(), std::string("repo X unreachable"));
}

// Basecamp and the Package Manager UI each keep a copy of the catalog; a
// refresh by one has to reach the other.
LOGOS_TEST(refreshCatalog_that_moved_the_catalog_emits_catalogChanged) {
    logos_test::EventCapture events;
    auto t = LogosTestContext("package_downloader");
    t.mockCFunction("catalogRevision").returns("1");
    PackageDownloaderImpl impl;
    impl.start();

    impl.refreshCatalog();
    LOGOS_ASSERT_TRUE(events.has("catalogChanged"));
}

LOGOS_TEST(refreshCatalog_that_fetched_the_same_catalog_emits_nothing) {
    logos_test::EventCapture events;
    auto t = LogosTestContext("package_downloader");
    PackageDownloaderImpl impl;
    impl.start();

    impl.refreshCatalog();
    LOGOS_ASSERT_FALSE(events.has("catalogChanged"));
}

// An index that failed earlier can be read by any call; the first call to
// see the new revision announces it, the rest stay quiet.
LOGOS_TEST(each_catalog_revision_is_announced_once) {
    logos_test::EventCapture events;
    auto t = LogosTestContext("package_downloader");
    t.mockCFunction("catalogRevision").returns("1");
    PackageDownloaderImpl impl;
    impl.start();

    impl.getCatalog();
    impl.resolveDependencies(R"(["wallet_module"])", "");
    impl.refreshCatalog();
    LOGOS_ASSERT_EQ(events.all("catalogChanged").size(), static_cast<size_t>(1));
}

// ── Catalog ──────────────────────────────────────────────────────────────

LOGOS_TEST(getCatalog_parses_merged_json) {
    auto t = LogosTestContext("package_downloader");
    t.mockCFunction("getCatalogJson").returns(
        R"([{"name":"wallet_module","versions":[{"manifest":{"version":"1.0.0"}}]}])");
    PackageDownloaderImpl impl;
    impl.start();

    LogosList catalog = impl.getCatalog();
    LOGOS_ASSERT_EQ(catalog.size(), static_cast<size_t>(1));
    LOGOS_ASSERT_EQ(catalog[0]["name"].get<std::string>(), std::string("wallet_module"));
    LOGOS_ASSERT_TRUE(t.cFunctionCalled("getCatalogJson"));
}

LOGOS_TEST(getCatalog_empty_when_unset) {
    auto t = LogosTestContext("package_downloader");
    PackageDownloaderImpl impl;
    impl.start();

    LogosList catalog = impl.getCatalog();   // mock default "[]"
    LOGOS_ASSERT_EQ(catalog.size(), static_cast<size_t>(0));
}

LOGOS_TEST(getCatalogForRepo_parses_scoped_json) {
    auto t = LogosTestContext("package_downloader");
    t.mockCFunction("getCatalogForRepoJson").returns(
        R"([{"name":"chat_module"}])");
    PackageDownloaderImpl impl;
    impl.start();

    LogosList catalog = impl.getCatalogForRepo("my-catalog");
    LOGOS_ASSERT_EQ(catalog.size(), static_cast<size_t>(1));
    LOGOS_ASSERT_EQ(catalog[0]["name"].get<std::string>(), std::string("chat_module"));
    LOGOS_ASSERT_TRUE(t.cFunctionCalled("getCatalogForRepoJson"));
}

// ── getLogosNames ───────────────────────────────────────────────────────

LOGOS_TEST(getLogosNames_passes_the_registry_names_through) {
    auto t = LogosTestContext("package_downloader");
    t.mockCFunction("logosNames").returns(R"(["wallet_ui","wallet_ui_backend"])");
    PackageDownloaderImpl impl;
    impl.start();

    LogosList names = impl.getLogosNames();
    LOGOS_ASSERT_EQ(names.size(), static_cast<size_t>(2));
    LOGOS_ASSERT_EQ(names[0].get<std::string>(), std::string("wallet_ui"));
    LOGOS_ASSERT_EQ(names[1].get<std::string>(), std::string("wallet_ui_backend"));
    LOGOS_ASSERT_TRUE(t.cFunctionCalled("logosNames"));
}

LOGOS_TEST(getLogosNames_is_empty_before_any_are_known) {
    auto t = LogosTestContext("package_downloader");
    PackageDownloaderImpl impl;
    impl.start();

    LOGOS_ASSERT_EQ(impl.getLogosNames().size(), static_cast<size_t>(0));
}

// ── resolveDependencies (preview, no download) ───────────────────────────

LOGOS_TEST(resolveDependencies_passes_resolver_output_through) {
    auto t = LogosTestContext("package_downloader");
    t.mockCFunction("resolveDependenciesJson").returns(
        R"([{"name":"dep_a","version":"1.0.0","rootHash":"h1","repositoryUrl":"r","url":"u","topLevel":false},
            {"name":"chat_module","version":"2.0.0","rootHash":"h2","repositoryUrl":"r","url":"u2","topLevel":true}])");
    PackageDownloaderImpl impl;
    impl.start();

    LogosList plan = impl.resolveDependencies(R"([{"name":"chat_module"}])", "");
    LOGOS_ASSERT_EQ(plan.size(), static_cast<size_t>(2));
    LOGOS_ASSERT_EQ(plan[0]["name"].get<std::string>(), std::string("dep_a"));
    LOGOS_ASSERT_FALSE(plan[0]["topLevel"].get<bool>());
    LOGOS_ASSERT_EQ(plan[1]["name"].get<std::string>(), std::string("chat_module"));
    LOGOS_ASSERT_TRUE(plan[1]["topLevel"].get<bool>());
    LOGOS_ASSERT_TRUE(t.cFunctionCalled("resolveDependenciesJson"));
    // Pure preview — must NOT download.
    LOGOS_ASSERT_FALSE(t.cFunctionCalled("downloadPackage"));
}

LOGOS_TEST(resolveDependencies_malformed_output_attributes_error_to_requested) {
    auto t = LogosTestContext("package_downloader");
    t.mockCFunction("resolveDependenciesJson").returns("{ this is not valid json");
    PackageDownloaderImpl impl;
    impl.start();

    LogosList plan = impl.resolveDependencies(R"([{"name":"chat_module"}])", "");
    LOGOS_ASSERT_EQ(plan.size(), static_cast<size_t>(1));
    LOGOS_ASSERT_EQ(plan[0]["name"].get<std::string>(), std::string("chat_module"));
    LOGOS_ASSERT_CONTAINS(plan[0]["error"].get<std::string>(), std::string("resolver exception"));
}

// ── downloadPinned ───────────────────────────────────────────────────────

LOGOS_TEST(downloadPinned_success_returns_path) {
    auto t = LogosTestContext("package_downloader");
    t.mockCFunction("downloadPackage").returns("/tmp/dl/wallet_module-1.0.0.lgx");
    PackageDownloaderImpl impl;
    impl.start();

    LogosMap r = impl.downloadPinned("my-catalog", "wallet_module", "1.0.0", "deadbeef");
    LOGOS_ASSERT_EQ(r["name"].get<std::string>(), std::string("wallet_module"));
    LOGOS_ASSERT_EQ(r["path"].get<std::string>(), std::string("/tmp/dl/wallet_module-1.0.0.lgx"));
    LOGOS_ASSERT_FALSE(r.contains("error"));
    LOGOS_ASSERT_EQ(r["version"].get<std::string>(), std::string("1.0.0"));
    LOGOS_ASSERT_EQ(r["rootHash"].get<std::string>(), std::string("deadbeef"));
    LOGOS_ASSERT_TRUE(t.cFunctionCalled("downloadPackage"));
}

LOGOS_TEST(downloadPinned_reports_the_transport_that_served_the_package) {
    auto t = LogosTestContext("package_downloader");
    t.mockCFunction("downloadPackage").returns("/tmp/dl/wallet_module-1.0.0.lgx");
    t.mockCFunction("downloadSource").returns("logos:logos.test:zDvZRwzm3g3mPcYu1NmDKV5jCccw4FZ83XKyu85AjSCg7gH7zQdL");
    PackageDownloaderImpl impl;
    impl.start();

    LogosMap r = impl.downloadPinned("my-catalog", "wallet_module", "1.0.0", "deadbeef");
    LOGOS_ASSERT_EQ(r["source"].get<std::string>(),
                    std::string("logos:logos.test:zDvZRwzm3g3mPcYu1NmDKV5jCccw4FZ83XKyu85AjSCg7gH7zQdL"));
}

LOGOS_TEST(downloadPinned_failure_returns_error_row) {
    auto t = LogosTestContext("package_downloader");
    // Unset downloadPackage → "" → empty path → failure.
    PackageDownloaderImpl impl;
    impl.start();

    LogosMap r = impl.downloadPinned("", "wallet_module", "", "");
    LOGOS_ASSERT_EQ(r["name"].get<std::string>(), std::string("wallet_module"));
    LOGOS_ASSERT_TRUE(r.contains("error"));
    LOGOS_ASSERT_FALSE(r.contains("path"));
}

// ── downloadResolvedDependencies (resolve + download) ────────────────────

LOGOS_TEST(downloadResolvedDependencies_downloads_each_resolved_entry) {
    auto t = LogosTestContext("package_downloader");
    t.mockCFunction("resolveDependenciesJson").returns(
        R"([{"name":"chat_module","version":"2.0.0","rootHash":"h2","repositoryUrl":"r"}])");
    t.mockCFunction("downloadPackage").returns("/tmp/dl/chat_module.lgx");
    PackageDownloaderImpl impl;
    impl.start();

    LogosList results = impl.downloadResolvedDependencies(R"([{"name":"chat_module"}])", "");
    LOGOS_ASSERT_EQ(results.size(), static_cast<size_t>(1));
    LOGOS_ASSERT_EQ(results[0]["name"].get<std::string>(), std::string("chat_module"));
    LOGOS_ASSERT_EQ(results[0]["path"].get<std::string>(), std::string("/tmp/dl/chat_module.lgx"));
    LOGOS_ASSERT_TRUE(t.cFunctionCalled("resolveDependenciesJson"));
    LOGOS_ASSERT_TRUE(t.cFunctionCalled("downloadPackage"));
}

LOGOS_TEST(downloadResolvedDependencies_attributes_unnamed_resolver_error) {
    auto t = LogosTestContext("package_downloader");
    // Resolver reports an error with no `name`; the caller asked for
    // exactly one package, so the impl attributes the error to it.
    t.mockCFunction("resolveDependenciesJson").returns(
        R"([{"error":"no candidate matches 'chat_module'"}])");
    PackageDownloaderImpl impl;
    impl.start();

    LogosList results = impl.downloadResolvedDependencies(R"([{"name":"chat_module"}])", "");
    LOGOS_ASSERT_EQ(results.size(), static_cast<size_t>(1));
    LOGOS_ASSERT_EQ(results[0]["name"].get<std::string>(), std::string("chat_module"));
    LOGOS_ASSERT_CONTAINS(results[0]["error"].get<std::string>(), std::string("no candidate"));
    // The error short-circuits before any download.
    LOGOS_ASSERT_FALSE(t.cFunctionCalled("downloadPackage"));
}

LOGOS_TEST(downloadResolvedDependencies_malformed_output_attributes_error_per_request) {
    auto t = LogosTestContext("package_downloader");
    t.mockCFunction("resolveDependenciesJson").returns("not json at all");
    PackageDownloaderImpl impl;
    impl.start();

    LogosList results = impl.downloadResolvedDependencies(
        R"([{"name":"a"},{"name":"b"}])", "");
    LOGOS_ASSERT_EQ(results.size(), static_cast<size_t>(2));
    LOGOS_ASSERT_EQ(results[0]["name"].get<std::string>(), std::string("a"));
    LOGOS_ASSERT_EQ(results[1]["name"].get<std::string>(), std::string("b"));
    LOGOS_ASSERT_CONTAINS(results[0]["error"].get<std::string>(), std::string("downloader exception"));
}

// ── downloadProgress events ──────────────────────────────────────────────
//
// The mocked library replays a two-sample transfer (0/4096 then 4096/4096)
// for every downloadPackage call, standing in for what the real lib emits
// after its own rate limiting. These assert the bridge turns those samples
// into correctly-attributed `downloadProgress` events.

LOGOS_TEST(downloadPinned_emits_progress_events_for_the_package) {
    logos_test::EventCapture events;
    auto t = LogosTestContext("package_downloader");
    t.mockCFunction("downloadPackage").returns("/tmp/dl/wallet_module-1.0.0.lgx");
    PackageDownloaderImpl impl;
    impl.start();

    impl.downloadPinned("my-catalog", "wallet_module", "1.0.0", "deadbeef");

    auto progress = events.all("downloadProgress");
    LOGOS_ASSERT_EQ(progress.size(), static_cast<size_t>(2));
    LOGOS_ASSERT_EQ(progress[0].data, std::string("wallet_module:0/4096@http"));
    LOGOS_ASSERT_EQ(progress[1].data, std::string("wallet_module:4096/4096@http"));
}

LOGOS_TEST(downloadPinned_emits_downloadDone_with_the_source) {
    logos_test::EventCapture events;
    auto t = LogosTestContext("package_downloader");
    t.mockCFunction("downloadPackage").returns("/tmp/dl/wallet_module-1.0.0.lgx");
    t.mockCFunction("downloadSource").returns("https://example.com/wallet_module-1.0.0.lgx");
    PackageDownloaderImpl impl;
    impl.start();

    impl.downloadPinned("my-catalog", "wallet_module", "1.0.0", "deadbeef");

    auto done = events.all("downloadDone");
    LOGOS_ASSERT_EQ(done.size(), static_cast<size_t>(1));
    LOGOS_ASSERT_EQ(done[0].data,
                    std::string("wallet_module:https://example.com/wallet_module-1.0.0.lgx"));
}

LOGOS_TEST(downloadPinned_emits_no_downloadDone_when_the_download_fails) {
    logos_test::EventCapture events;
    auto t = LogosTestContext("package_downloader");
    // The real lib writes the source before checks that can still fail.
    t.mockCFunction("downloadSource").returns("https://example.com/wallet_module-1.0.0.lgx");
    PackageDownloaderImpl impl;
    impl.start();

    impl.downloadPinned("", "wallet_module", "", "");

    LOGOS_ASSERT_FALSE(events.has("downloadDone"));
}

// A failed download still reports the bytes that did move — the UI needs
// them to keep the bar honest right up to the point of failure.
LOGOS_TEST(downloadPinned_emits_progress_even_when_the_download_fails) {
    logos_test::EventCapture events;
    auto t = LogosTestContext("package_downloader");
    // Unset downloadPackage → "" → empty path → failure.
    PackageDownloaderImpl impl;
    impl.start();

    LogosMap r = impl.downloadPinned("", "wallet_module", "", "");
    LOGOS_ASSERT_TRUE(r.contains("error"));
    LOGOS_ASSERT_TRUE(events.has("downloadProgress"));
}

// Each package in a resolved plan reports under its OWN name, so the UI can
// attribute bytes to the right row while installing a dependency chain.
LOGOS_TEST(downloadResolvedDependencies_attributes_progress_per_package) {
    logos_test::EventCapture events;
    auto t = LogosTestContext("package_downloader");
    t.mockCFunction("resolveDependenciesJson").returns(
        R"([{"name":"chat_module","version":"2.0.0","rootHash":"h2","repositoryUrl":"r"},)"
        R"({"name":"waku_module","version":"1.0.0","rootHash":"h1","repositoryUrl":"r"}])");
    t.mockCFunction("downloadPackage").returns("/tmp/dl/pkg.lgx");
    PackageDownloaderImpl impl;
    impl.start();

    impl.downloadResolvedDependencies(R"([{"name":"chat_module"}])", "");

    auto progress = events.all("downloadProgress");
    LOGOS_ASSERT_EQ(progress.size(), static_cast<size_t>(4));
    LOGOS_ASSERT_EQ(progress[0].data, std::string("chat_module:0/4096@http"));
    LOGOS_ASSERT_EQ(progress[1].data, std::string("chat_module:4096/4096@http"));
    LOGOS_ASSERT_EQ(progress[2].data, std::string("waku_module:0/4096@http"));
    LOGOS_ASSERT_EQ(progress[3].data, std::string("waku_module:4096/4096@http"));
}

LOGOS_TEST(downloadResolvedDependencies_emits_downloadDone_with_the_source) {
    logos_test::EventCapture events;
    auto t = LogosTestContext("package_downloader");
    t.mockCFunction("resolveDependenciesJson").returns(
        R"([{"name":"chat_module","version":"2.0.0","rootHash":"h2","repositoryUrl":"r"},)"
        R"({"name":"waku_module","version":"1.0.0","rootHash":"h1","repositoryUrl":"r"}])");
    t.mockCFunction("downloadPackage").returns("/tmp/dl/pkg.lgx");
    t.mockCFunction("downloadSource").returns("https://example.com/pkg.lgx");
    PackageDownloaderImpl impl;
    impl.start();

    impl.downloadResolvedDependencies(R"([{"name":"chat_module"}])", "");

    auto done = events.all("downloadDone");
    LOGOS_ASSERT_EQ(done.size(), static_cast<size_t>(2));
    LOGOS_ASSERT_EQ(done[0].data, std::string("chat_module:https://example.com/pkg.lgx"));
    LOGOS_ASSERT_EQ(done[1].data, std::string("waku_module:https://example.com/pkg.lgx"));
}

// A resolver error short-circuits before any transfer, so there is nothing
// to report — no phantom progress for a package that never downloaded.
LOGOS_TEST(downloadResolvedDependencies_emits_no_progress_when_resolution_fails) {
    logos_test::EventCapture events;
    auto t = LogosTestContext("package_downloader");
    t.mockCFunction("resolveDependenciesJson").returns(
        R"([{"error":"no candidate matches 'chat_module'"}])");
    PackageDownloaderImpl impl;
    impl.start();

    impl.downloadResolvedDependencies(R"([{"name":"chat_module"}])", "");
    LOGOS_ASSERT_FALSE(events.has("downloadProgress"));
}

// ── Storage node bring-up ────────────────────────────────────────────────

namespace {

// Only an address: the mocked factory never dereferences it.
int unusedModules = 0;

void makeContextReady(PackageDownloaderImpl& impl) {
    impl._logosCoreSetLogosModulesPtr_(&unusedModules);
    impl._logosCoreSetContext_("", "", "");
}

// Answers at once, so the start is over when fireStorageReady() returns. Like
// a node that comes up at once: running from the moment it is started.
StorageNode fakeNode(bool& started) {
    StorageNode node;

    node.isRunning = [&started](std::function<void(bool)> done) { done(started); };
    node.loadConfig = [](std::function<void(const std::string&, const std::string&)> done) { done("{}", ""); };
    node.init = [](const std::string&, std::function<void(bool)> done) { done(true); };
    node.start = [&started](std::function<void(bool)> done) {
        started = true;
        done(true);
    };

    return node;
}

// Plays the lib picking a logos: url for a download: true once the node runs,
// on the network the url names.
bool downloadFromLogos() {
    const std::shared_ptr<StorageFetcher> fetcher = fakeStorageFetcher.lock();
    return fetcher && fetcher->canHandle("logos:" + fakeStorageNetwork + ":cid-1");
}

} // namespace

// Loading the module touches neither the config nor storage_module.
LOGOS_TEST(context_ready_starts_nothing) {
    auto t = LogosTestContext("package_downloader");
    fireStorageReady = nullptr;
    PackageDownloaderImpl impl;

    makeContextReady(impl);

    LOGOS_ASSERT_FALSE(t.cFunctionCalled("PackageDownloaderLib_ctor"));
    LOGOS_ASSERT_FALSE(t.cFunctionCalled("setStorageFetcher"));
    LOGOS_ASSERT_FALSE(static_cast<bool>(fireStorageReady));
    LOGOS_ASSERT_EQ(impl.getState(), std::string("stopped"));
}

// Before any call is served: setStorageFetcher then never waits on the lib's
// lock, which a first catalog fetch holds across the network.
LOGOS_TEST(start_installs_the_storage_fetcher) {
    auto t = LogosTestContext("package_downloader");
    PackageDownloaderImpl impl;

    makeContextReady(impl);
    impl.start();

    LOGOS_ASSERT_TRUE(t.cFunctionCalled("setStorageFetcher"));
}

LOGOS_TEST(storage_ready_after_stop_starts_nothing) {
    auto t = LogosTestContext("package_downloader");
    bool started = false;
    const StorageNode defaultNode = fakeStorageNode;
    fakeStorageNode = fakeNode(started);
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.start();
    impl.stop();

    fireStorageReady();

    fakeStorageNode = defaultNode;

    LOGOS_ASSERT_FALSE(started);
}

// Nothing needs the node yet: the first download from a logos: url starts it.
LOGOS_TEST(storage_ready_leaves_the_node_off) {
    auto t = LogosTestContext("package_downloader");
    bool started = false;
    const StorageNode defaultNode = fakeStorageNode;
    fakeStorageNode = fakeNode(started);
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.start();

    fireStorageReady();

    // Before the assertion, which may end the test: the fake holds a
    // reference to `started`.
    fakeStorageNode = defaultNode;

    LOGOS_ASSERT_FALSE(started);
    LOGOS_ASSERT_EQ(impl.getStorageState()["state"].get<std::string>(), std::string("idle"));
}

// Started by the Storage app, say: the downloader uses it as it is.
LOGOS_TEST(storage_ready_reports_a_node_already_running) {
    auto t = LogosTestContext("package_downloader");
    bool started = true;
    int starts = 0;
    const StorageNode defaultNode = fakeStorageNode;
    fakeStorageNode = fakeNode(started);
    fakeStorageNode.start = [&starts](std::function<void(bool)> done) {
        ++starts;
        done(true);
    };
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.start();

    fireStorageReady();
    fakeStorageNode = defaultNode;

    LOGOS_ASSERT_EQ(starts, 0);
    LOGOS_ASSERT_EQ(impl.getStorageState()["state"].get<std::string>(), std::string("running"));
}

// Nothing to subscribe to before the module is there: a host without it
// keeps no pending subscription.
LOGOS_TEST(storage_events_are_subscribed_on_the_first_ready) {
    auto t = LogosTestContext("package_downloader");
    fakeFetcherSubscriptions = 0;
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.start();

    const int beforeReady = fakeFetcherSubscriptions;
    fireStorageReady();
    fireStorageReady();

    LOGOS_ASSERT_EQ(beforeReady, 0);
    LOGOS_ASSERT_EQ(fakeFetcherSubscriptions, 3);
}

// ── Lifecycle ────────────────────────────────────────────────────────────

LOGOS_TEST(a_call_before_start_is_refused) {
    auto t = LogosTestContext("package_downloader");
    PackageDownloaderImpl impl;

    LogosMap r = impl.downloadPinned("my-catalog", "wallet_module", "1.0.0", "deadbeef");

    LOGOS_ASSERT_CONTAINS(r.value("error", ""), std::string("not started"));
    LOGOS_ASSERT_FALSE(t.cFunctionCalled("downloadPackage"));
    LOGOS_ASSERT_FALSE(impl.addRepository("https://example.com/r.json")["success"].get<bool>());
    LOGOS_ASSERT_FALSE(t.cFunctionCalled("addRepository"));
}

LOGOS_TEST(start_runs_the_downloader_once) {
    auto t = LogosTestContext("package_downloader");
    PackageDownloaderImpl impl;

    LOGOS_ASSERT_EQ(impl.getState(), std::string("stopped"));
    LOGOS_ASSERT_TRUE(impl.start()["success"].get<bool>());
    LOGOS_ASSERT_TRUE(impl.start()["success"].get<bool>());

    LOGOS_ASSERT_EQ(impl.getState(), std::string("running"));
    LOGOS_ASSERT_EQ(t.cFunctionCallCount("PackageDownloaderLib_ctor"), 1);
}

LOGOS_TEST(stop_refuses_later_calls_and_start_serves_them_again) {
    auto t = LogosTestContext("package_downloader");
    PackageDownloaderImpl impl;
    impl.start();

    LOGOS_ASSERT_TRUE(impl.stop()["success"].get<bool>());
    LOGOS_ASSERT_EQ(impl.getState(), std::string("stopped"));
    LOGOS_ASSERT_TRUE(t.cFunctionCalled("PackageDownloaderLib_dtor"));
    LOGOS_ASSERT_FALSE(impl.addRepository("https://example.com/r.json")["success"].get<bool>());
    LOGOS_ASSERT_FALSE(t.cFunctionCalled("addRepository"));

    impl.start();

    LOGOS_ASSERT_EQ(impl.getState(), std::string("running"));
    LOGOS_ASSERT_TRUE(impl.addRepository("https://example.com/r.json")["success"].get<bool>());
}

LOGOS_TEST(stop_cancels_a_download_in_flight) {
    auto t = LogosTestContext("package_downloader");
    t.mockCFunction("downloadPackage").returns("/tmp/dl/wallet_module-1.0.0.lgx");
    PackageDownloaderImpl impl;
    impl.start();

    duringDownloadPackage = [&]() { impl.stop(); };

    const LogosMap result =
        impl.downloadPinned("my-catalog", "wallet_module", "1.0.0", "deadbeef");
    duringDownloadPackage = nullptr;

    LOGOS_ASSERT_FALSE(result.contains("path"));
    LOGOS_ASSERT_CONTAINS(result.value("error", ""), std::string("download cancelled"));
    LOGOS_ASSERT_EQ(impl.getState(), std::string("stopped"));
}

LOGOS_TEST(start_and_stop_report_each_state_change) {
    logos_test::EventCapture events;
    auto t = LogosTestContext("package_downloader");
    PackageDownloaderImpl impl;

    impl.start();
    impl.start();   // already running: nothing changes
    impl.stop();
    impl.stop();    // already stopped: nothing changes
    impl.start();

    std::vector<std::string> states;
    for (const auto& e : events.all("stateChanged")) states.push_back(e.data);

    LOGOS_ASSERT_EQ(states.size(), static_cast<size_t>(3));
    LOGOS_ASSERT_EQ(states[0], std::string("running"));
    LOGOS_ASSERT_EQ(states[1], std::string("stopped"));
    LOGOS_ASSERT_EQ(states[2], std::string("running"));
}

// The host tears the event path down: an unload reports nothing.
LOGOS_TEST(unload_reports_no_state_change) {
    logos_test::EventCapture events;
    auto t = LogosTestContext("package_downloader");
    PackageDownloaderImpl impl;
    impl.start();

    impl._logosCoreAboutToUnload_();
    impl.stop();
    impl.start();

    LOGOS_ASSERT_EQ(events.all("stateChanged").size(), static_cast<size_t>(1));
    LOGOS_ASSERT_EQ(impl.getState(), std::string("stopped"));
}

LOGOS_TEST(start_after_aboutToUnload_is_refused) {
    auto t = LogosTestContext("package_downloader");
    PackageDownloaderImpl impl;
    impl._logosCoreAboutToUnload_();

    LogosMap r = impl.start();

    LOGOS_ASSERT_FALSE(r["success"].get<bool>());
    LOGOS_ASSERT_EQ(r.value("error", ""), std::string("the module is unloading"));
    LOGOS_ASSERT_EQ(impl.getState(), std::string("stopped"));
}

// ── Unload ───────────────────────────────────────────────────────────────

LOGOS_TEST(a_call_after_aboutToUnload_is_refused) {
    auto t = LogosTestContext("package_downloader");
    PackageDownloaderImpl impl;
    impl.start();

    LOGOS_ASSERT_TRUE(impl._logosCoreAboutToUnload_() == LogosShutdown::Synchronous);

    LogosMap r = impl.downloadPinned("my-catalog", "wallet_module", "1.0.0", "deadbeef");

    LOGOS_ASSERT_EQ(r.value("error", ""), std::string("the module is unloading"));
    LOGOS_ASSERT_FALSE(t.cFunctionCalled("downloadPackage"));
}

// Unload reaches the library's cancellation callback during a download, so
// it stops the transfer and the host sees no events or successful path.
LOGOS_TEST(a_download_in_flight_is_cancelled_after_aboutToUnload) {
    logos_test::EventCapture events;
    auto t = LogosTestContext("package_downloader");
    t.mockCFunction("downloadPackage").returns("/tmp/dl/wallet_module-1.0.0.lgx");
    PackageDownloaderImpl impl;
    impl.start();

    int finished = 0;
    impl._logosCoreSetUnloadFinished_([&finished]() { ++finished; });

    LogosShutdown shutdown = LogosShutdown::Synchronous;
    duringDownloadPackage = [&]() { shutdown = impl._logosCoreAboutToUnload_(); };

    const LogosMap result =
        impl.downloadPinned("my-catalog", "wallet_module", "1.0.0", "deadbeef");
    duringDownloadPackage = nullptr;

    LOGOS_ASSERT_TRUE(shutdown == LogosShutdown::Asynchronous);
    LOGOS_ASSERT_FALSE(result.contains("path"));
    LOGOS_ASSERT_CONTAINS(result.value("error", ""), std::string("download cancelled"));
    LOGOS_ASSERT_FALSE(events.has("downloadProgress"));
    LOGOS_ASSERT_FALSE(events.has("downloadDone"));
    LOGOS_ASSERT_EQ(finished, 1);
}

// The host destroys the impl at process exit, possibly under a call that
// outlived its wait: the call's share keeps the lib alive until it returns.
LOGOS_TEST(a_call_in_flight_keeps_the_lib_past_the_destructor) {
    auto t = LogosTestContext("package_downloader");
    t.mockCFunction("downloadPackage").returns("/tmp/dl/wallet_module-1.0.0.lgx");
    auto* impl = new PackageDownloaderImpl();
    impl->start();

    bool freedUnderTheCall = true;
    duringDownloadPackage = [&]() {
        impl->_logosCoreAboutToUnload_();
        delete impl;
        freedUnderTheCall = t.cFunctionCalled("PackageDownloaderLib_dtor");
    };

    impl->downloadPinned("my-catalog", "wallet_module", "1.0.0", "deadbeef");
    duringDownloadPackage = nullptr;

    LOGOS_ASSERT_FALSE(freedUnderTheCall);
    LOGOS_ASSERT_TRUE(t.cFunctionCalled("PackageDownloaderLib_dtor"));
}

// ── Download source ──────────────────────────────────────────────────────

LOGOS_TEST(setDownloadSource_persists_the_source_and_emits_catalogChanged) {
    logos_test::EventCapture events;
    auto t = LogosTestContext("package_downloader");
    PackageDownloaderImpl impl;
    impl.start();

    LogosMap r = impl.setDownloadSource("logos");

    LOGOS_ASSERT_TRUE(r["success"].get<bool>());
    LOGOS_ASSERT_TRUE(t.cFunctionCalled("setDownloadSource"));
    LOGOS_ASSERT_EQ(impl.getDownloadSource(), std::string("logos"));
    LOGOS_ASSERT_TRUE(events.has("catalogChanged"));
}

LOGOS_TEST(setDownloadSource_refuses_an_unknown_source) {
    logos_test::EventCapture events;
    auto t = LogosTestContext("package_downloader");
    PackageDownloaderImpl impl;
    impl.start();

    LogosMap r = impl.setDownloadSource("ftp");

    LOGOS_ASSERT_FALSE(r["success"].get<bool>());
    LOGOS_ASSERT_CONTAINS(r["error"].get<std::string>(), std::string("any, logos or http"));
    LOGOS_ASSERT_FALSE(t.cFunctionCalled("setDownloadSource"));
    LOGOS_ASSERT_EQ(impl.getDownloadSource(), std::string("any"));
    LOGOS_ASSERT_FALSE(events.has("catalogChanged"));
}

// Nothing to refresh: the catalog's availability marks did not move.
LOGOS_TEST(setDownloadSource_to_the_current_source_emits_nothing) {
    logos_test::EventCapture events;
    auto t = LogosTestContext("package_downloader");
    PackageDownloaderImpl impl;
    impl.start();

    LogosMap r = impl.setDownloadSource("any");

    LOGOS_ASSERT_TRUE(r["success"].get<bool>());
    LOGOS_ASSERT_FALSE(events.has("catalogChanged"));
}

LOGOS_TEST(setDownloadSource_surfaces_a_save_error) {
    logos_test::EventCapture events;
    auto t = LogosTestContext("package_downloader");
    t.mockCFunction("setDownloadSource").returns("cannot write config file: /x");
    PackageDownloaderImpl impl;
    impl.start();

    LogosMap r = impl.setDownloadSource("http");

    LOGOS_ASSERT_FALSE(r["success"].get<bool>());
    LOGOS_ASSERT_EQ(r["error"].get<std::string>(), std::string("cannot write config file: /x"));
    LOGOS_ASSERT_FALSE(events.has("catalogChanged"));
}

// ── Download source gates the storage node ───────────────────────────────

namespace {

std::vector<std::string> storageStates(logos_test::EventCapture& events) {
    std::vector<std::string> states;
    for (const auto& e : events.all("storageStateChanged")) states.push_back(e.data);
    return states;
}

} // namespace

// A user who chose GitHub only must never see the storage node come up.
LOGOS_TEST(a_saved_http_source_never_starts_storage) {
    auto t = LogosTestContext("package_downloader");
    lgpd::persistedDownloadSource = lgpd::DownloadSource::Http;
    fireStorageReady = nullptr;
    PackageDownloaderImpl impl;
    makeContextReady(impl);

    impl.start();
    const bool watched = static_cast<bool>(fireStorageReady);
    lgpd::persistedDownloadSource = lgpd::DownloadSource::Any;

    LOGOS_ASSERT_FALSE(watched);
    LOGOS_ASSERT_EQ(impl.getStorageState()["state"].get<std::string>(), std::string("off"));
}

// A first run chooses before start(), or the default "any" would bring the
// node up before the choice arrived.
LOGOS_TEST(a_source_set_before_start_is_saved_by_start_and_gates_storage) {
    auto t = LogosTestContext("package_downloader");
    fireStorageReady = nullptr;
    PackageDownloaderImpl impl;
    makeContextReady(impl);

    LogosMap r = impl.setDownloadSource("http");
    const std::string beforeStart = impl.getDownloadSource();
    const bool savedBeforeStart = t.cFunctionCalled("setDownloadSource");
    impl.start();

    LOGOS_ASSERT_TRUE(r["success"].get<bool>());
    LOGOS_ASSERT_EQ(beforeStart, std::string("http"));
    LOGOS_ASSERT_FALSE(savedBeforeStart);
    LOGOS_ASSERT_TRUE(t.cFunctionCalled("setDownloadSource"));
    LOGOS_ASSERT_EQ(impl.getDownloadSource(), std::string("http"));
    LOGOS_ASSERT_FALSE(static_cast<bool>(fireStorageReady));
}

LOGOS_TEST(an_unknown_source_before_start_is_refused) {
    auto t = LogosTestContext("package_downloader");
    PackageDownloaderImpl impl;

    LogosMap r = impl.setDownloadSource("ftp");

    LOGOS_ASSERT_FALSE(r["success"].get<bool>());
    LOGOS_ASSERT_EQ(impl.getDownloadSource(), std::string());
}

LOGOS_TEST(storage_state_reports_waiting_idle_starting_running) {
    logos_test::EventCapture events;
    auto t = LogosTestContext("package_downloader");
    bool started = false;
    const StorageNode defaultNode = fakeStorageNode;
    fakeStorageNode = fakeNode(started);
    PackageDownloaderImpl impl;
    makeContextReady(impl);

    impl.start();
    fireStorageReady();
    const bool usable = downloadFromLogos();
    fakeStorageNode = defaultNode;

    LOGOS_ASSERT_TRUE(usable);
    const std::vector<std::string> states = storageStates(events);
    LOGOS_ASSERT_EQ(states.size(), static_cast<size_t>(4));
    LOGOS_ASSERT_EQ(states[0], std::string("waiting"));
    LOGOS_ASSERT_EQ(states[1], std::string("idle"));
    LOGOS_ASSERT_EQ(states[2], std::string("starting"));
    LOGOS_ASSERT_EQ(states[3], std::string("running"));
    LOGOS_ASSERT_EQ(impl.getStorageState()["state"].get<std::string>(), std::string("running"));
}

// The failure is what the shell shows; before this it was only logged.
LOGOS_TEST(a_refused_storage_start_reports_failed_with_the_reason) {
    logos_test::EventCapture events;
    auto t = LogosTestContext("package_downloader");
    const StorageNode defaultNode = fakeStorageNode;
    fakeStorageNode.start = [](std::function<void(bool)> done) { done(false); };
    PackageDownloaderImpl impl;
    makeContextReady(impl);

    impl.start();
    fireStorageReady();
    downloadFromLogos();
    fakeStorageNode = defaultNode;

    LogosMap state = impl.getStorageState();
    LOGOS_ASSERT_EQ(state["state"].get<std::string>(), std::string("failed"));
    LOGOS_ASSERT_CONTAINS(state["error"].get<std::string>(), std::string("refused"));
    LOGOS_ASSERT_EQ(storageStates(events).back(),
                    std::string("failed:the storage module refused the start command"));
}

// Switching to "http" lets go of the node; switching back watches it again,
// and leaves it off until something needs it.
LOGOS_TEST(switching_to_http_and_back_lets_go_then_watches_storage_again) {
    logos_test::EventCapture events;
    auto t = LogosTestContext("package_downloader");
    bool started = false;
    const StorageNode defaultNode = fakeStorageNode;
    fakeStorageNode = fakeNode(started);
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.start();
    fireStorageReady();
    downloadFromLogos();

    impl.setDownloadSource("http");
    const std::string afterHttp = impl.getStorageState()["state"].get<std::string>();

    started = false;
    fireStorageReady = nullptr;
    impl.setDownloadSource("any");
    const bool rewatched = static_cast<bool>(fireStorageReady);
    if (rewatched) fireStorageReady();
    fakeStorageNode = defaultNode;

    LOGOS_ASSERT_EQ(afterHttp, std::string("off"));
    LOGOS_ASSERT_TRUE(rewatched);
    LOGOS_ASSERT_FALSE(started);
    LOGOS_ASSERT_EQ(impl.getStorageState()["state"].get<std::string>(), std::string("idle"));
}

// storage_module reloaded while the source is "http": a ready edge from a
// watch that outlived its cancellation must not bring the node up.
LOGOS_TEST(a_storage_ready_under_http_starts_nothing) {
    auto t = LogosTestContext("package_downloader");
    bool started = false;
    const StorageNode defaultNode = fakeStorageNode;
    fakeStorageNode = fakeNode(started);
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.start();
    impl.setDownloadSource("http");

    fireStorageReady();
    fakeStorageNode = defaultNode;

    LOGOS_ASSERT_FALSE(started);
    LOGOS_ASSERT_EQ(impl.getStorageState()["state"].get<std::string>(), std::string("off"));
}

LOGOS_TEST(stop_reports_storage_off) {
    auto t = LogosTestContext("package_downloader");
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.start();
    fireStorageReady();

    impl.stop();

    LOGOS_ASSERT_EQ(impl.getStorageState()["state"].get<std::string>(), std::string("off"));
}

// storage_module's ready arrives twice for one load: a second start while the
// first is under way is refused as "busy", and was reported as a failure,
// which sent a "Both" user to GitHub and unloaded the node mid-start.
LOGOS_TEST(a_ready_while_starting_starts_nothing_and_reports_no_failure) {
    logos_test::EventCapture events;
    auto t = LogosTestContext("package_downloader");
    const StorageNode defaultNode = fakeStorageNode;
    int starts = 0;
    std::function<void(bool)> finishFirstStart;
    fakeStorageNode.start = [&](std::function<void(bool)> done) {
        ++starts;
        if (!finishFirstStart) finishFirstStart = done;
        else done(false);   // what storage_module answers: "node is busy"
    };
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.start();

    fireStorageReady();
    downloadFromLogos();
    fireStorageReady();
    if (finishFirstStart) finishFirstStart(true);
    fireStorageStarted(R"({"success":true,"message":""})");
    fakeStorageNode = defaultNode;

    LOGOS_ASSERT_EQ(starts, 1);
    LOGOS_ASSERT_EQ(impl.getStorageState()["state"].get<std::string>(), std::string("running"));
    for (const std::string& state : storageStates(events)) {
        LOGOS_ASSERT_FALSE(state.rfind("failed", 0) == 0);
    }
}

// ── Where the bytes come from ────────────────────────────────────────────

// Every sample names its transport, so the UI can say a download is on Logos
// Storage (and why it may be slower) before any byte arrives.
LOGOS_TEST(downloadPinned_progress_names_the_transport) {
    logos_test::EventCapture events;
    auto t = LogosTestContext("package_downloader");
    t.mockCFunction("downloadPackage").returns("/tmp/wallet_module.lgx");
    mockTransports = {"logos"};
    PackageDownloaderImpl impl;
    impl.start();

    impl.downloadPinned("my-catalog", "wallet_module", "1.0.0", "deadbeef");
    mockTransports = {"http"};

    auto progress = events.all("downloadProgress");
    LOGOS_ASSERT_EQ(progress.size(), static_cast<size_t>(2));
    LOGOS_ASSERT_EQ(progress[0].data, std::string("wallet_module:0/4096@logos"));
    LOGOS_ASSERT_EQ(progress[1].data, std::string("wallet_module:4096/4096@logos"));
}

// A fallback shows as the transport changing, with the count starting over.
LOGOS_TEST(a_fallback_to_http_changes_the_transport_in_progress) {
    logos_test::EventCapture events;
    auto t = LogosTestContext("package_downloader");
    t.mockCFunction("downloadPackage").returns("/tmp/wallet_module.lgx");
    mockTransports = {"logos", "http"};
    PackageDownloaderImpl impl;
    impl.start();

    impl.downloadPinned("my-catalog", "wallet_module", "1.0.0", "deadbeef");
    mockTransports = {"http"};

    auto progress = events.all("downloadProgress");
    LOGOS_ASSERT_EQ(progress.size(), static_cast<size_t>(3));
    LOGOS_ASSERT_EQ(progress[0].data, std::string("wallet_module:0/4096@logos"));
    LOGOS_ASSERT_EQ(progress[1].data, std::string("wallet_module:0/4096@http"));
    LOGOS_ASSERT_EQ(progress[2].data, std::string("wallet_module:4096/4096@http"));
}

// ── The node after the start: storage_module's own events ────────────────

namespace {

std::string storageStateOf(PackageDownloaderImpl& impl) {
    return impl.getStorageState()["state"].get<std::string>();
}

// A node that accepts the start but has not come up yet: storage_module
// finishes it later and says so with storageStart.
StorageNode slowNode() {
    StorageNode node = fakeStorageNode;
    node.isRunning = [](std::function<void(bool)> done) { done(false); };
    node.start = [](std::function<void(bool)> done) { done(true); };
    return node;
}

} // namespace

// Accepted is not up: "running" waits for storageStart.
LOGOS_TEST(an_accepted_start_waits_for_storageStart) {
    auto t = LogosTestContext("package_downloader");
    const StorageNode defaultNode = fakeStorageNode;
    fakeStorageNode = slowNode();
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.start();
    fireStorageReady();
    downloadFromLogos();

    const std::string beforeEvent = storageStateOf(impl);
    fireStorageStarted(R"({"success":true,"message":""})");
    fakeStorageNode = defaultNode;

    LOGOS_ASSERT_EQ(beforeEvent, std::string("starting"));
    LOGOS_ASSERT_EQ(storageStateOf(impl), std::string("running"));
}

LOGOS_TEST(a_failed_storageStart_reports_its_message) {
    auto t = LogosTestContext("package_downloader");
    const StorageNode defaultNode = fakeStorageNode;
    fakeStorageNode = slowNode();
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.start();
    fireStorageReady();
    downloadFromLogos();

    fireStorageStarted(R"({"success":false,"message":"port 8070 is in use"})");
    fakeStorageNode = defaultNode;

    LogosMap state = impl.getStorageState();
    LOGOS_ASSERT_EQ(state["state"].get<std::string>(), std::string("failed"));
    LOGOS_ASSERT_EQ(state["error"].get<std::string>(), std::string("port 8070 is in use"));
}

// Stopped from the Storage app, say: the next download starts it again.
LOGOS_TEST(a_node_stopped_after_running_goes_idle) {
    auto t = LogosTestContext("package_downloader");
    bool started = false;
    const StorageNode defaultNode = fakeStorageNode;
    fakeStorageNode = fakeNode(started);
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.start();
    fireStorageReady();
    downloadFromLogos();
    const std::string beforeStop = storageStateOf(impl);

    fireStorageStopped(R"({"success":true,"message":""})");
    fakeStorageNode = defaultNode;

    LOGOS_ASSERT_EQ(beforeStop, std::string("running"));
    LogosMap state = impl.getStorageState();
    LOGOS_ASSERT_EQ(state["state"].get<std::string>(), std::string("idle"));
    LOGOS_ASSERT_EQ(state["error"].get<std::string>(), std::string());
}

// The network is read from the storage config once storage_module is ready.
LOGOS_TEST(storage_module_ready_emits_catalogChanged) {
    logos_test::EventCapture events;
    auto t = LogosTestContext("package_downloader");
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.start();

    fireStorageReady();

    LOGOS_ASSERT_EQ(events.all("catalogChanged").size(), static_cast<size_t>(1));
}

// Without storage_module there is no network.
LOGOS_TEST(storage_module_going_away_emits_catalogChanged) {
    logos_test::EventCapture events;
    auto t = LogosTestContext("package_downloader");
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.start();
    fireStorageReady();
    const size_t beforeGone = events.all("catalogChanged").size();

    fireStorageGone();

    LOGOS_ASSERT_EQ(events.all("catalogChanged").size(), beforeGone + 1);
}

// A start follows each init. The init may have saved a new network.
LOGOS_TEST(a_storage_node_start_emits_catalogChanged) {
    logos_test::EventCapture events;
    auto t = LogosTestContext("package_downloader");
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.start();
    fireStorageReady();
    const size_t beforeStart = events.all("catalogChanged").size();

    fireStorageStarted(R"({"success":true,"message":""})");

    LOGOS_ASSERT_EQ(events.all("catalogChanged").size(), beforeStart + 1);
}

LOGOS_TEST(a_failed_storage_node_start_emits_no_catalogChanged) {
    logos_test::EventCapture events;
    auto t = LogosTestContext("package_downloader");
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.start();
    fireStorageReady();
    const size_t beforeStart = events.all("catalogChanged").size();

    fireStorageStarted(R"({"success":false,"message":"port 8070 is in use"})");

    LOGOS_ASSERT_EQ(events.all("catalogChanged").size(), beforeStart);
}

// A stop does not change the saved network.
LOGOS_TEST(a_storage_node_stop_emits_no_catalogChanged) {
    logos_test::EventCapture events;
    auto t = LogosTestContext("package_downloader");
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.start();
    fireStorageReady();
    const size_t beforeStop = events.all("catalogChanged").size();

    fireStorageStopped(R"({"success":true,"message":""})");

    LOGOS_ASSERT_EQ(events.all("catalogChanged").size(), beforeStop);
}

// Unloaded or crashed: storage_module leaves "ready".
LOGOS_TEST(storage_module_going_away_reports_failed) {
    auto t = LogosTestContext("package_downloader");
    bool started = false;
    const StorageNode defaultNode = fakeStorageNode;
    fakeStorageNode = fakeNode(started);
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.start();
    fireStorageReady();
    downloadFromLogos();

    fireStorageGone();
    fakeStorageNode = defaultNode;

    LOGOS_ASSERT_EQ(storageStateOf(impl), std::string("failed"));
}

// Nothing running to stop, but downloads cannot use storage until it is back.
LOGOS_TEST(storage_module_going_away_while_idle_reports_failed) {
    auto t = LogosTestContext("package_downloader");
    bool started = false;
    const StorageNode defaultNode = fakeStorageNode;
    fakeStorageNode = fakeNode(started);
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.start();
    fireStorageReady();

    fireStorageGone();
    const bool usable = downloadFromLogos();
    fakeStorageNode = defaultNode;

    LOGOS_ASSERT_FALSE(usable);
    LOGOS_ASSERT_FALSE(started);
    LogosMap state = impl.getStorageState();
    LOGOS_ASSERT_EQ(state["state"].get<std::string>(), std::string("failed"));
    LOGOS_ASSERT_EQ(state["error"].get<std::string>(), std::string("storage_module is not loaded"));
}

// ...and coming back leaves the node to the next download.
LOGOS_TEST(storage_module_coming_back_waits_for_a_download) {
    auto t = LogosTestContext("package_downloader");
    bool started = false;
    const StorageNode defaultNode = fakeStorageNode;
    fakeStorageNode = fakeNode(started);
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.start();
    fireStorageReady();
    downloadFromLogos();
    fireStorageGone();

    started = false;
    fireStorageReady();
    const bool startedByReady = started;
    const bool usable = downloadFromLogos();
    fakeStorageNode = defaultNode;

    LOGOS_ASSERT_FALSE(startedByReady);
    LOGOS_ASSERT_TRUE(usable);
    LOGOS_ASSERT_EQ(storageStateOf(impl), std::string("running"));
}

// GitHub only: what the node does is not the downloader's business.
LOGOS_TEST(storage_events_under_http_change_nothing) {
    auto t = LogosTestContext("package_downloader");
    bool started = false;
    const StorageNode defaultNode = fakeStorageNode;
    fakeStorageNode = fakeNode(started);
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.start();
    fireStorageReady();
    impl.setDownloadSource("http");

    fireStorageStarted(R"({"success":true,"message":""})");
    fireStorageStopped(R"({"success":true,"message":""})");
    fireStorageGone();
    fakeStorageNode = defaultNode;

    LOGOS_ASSERT_EQ(storageStateOf(impl), std::string("off"));
}

// A storageStart sent before the subscription armed is lost: asking for the
// state checks the node, so whoever polls is not stuck on "starting".
LOGOS_TEST(asking_for_the_state_rechecks_a_start_that_never_reported) {
    auto t = LogosTestContext("package_downloader");
    bool up = false;
    const StorageNode defaultNode = fakeStorageNode;
    fakeStorageNode = slowNode();
    fakeStorageNode.isRunning = [&up](std::function<void(bool)> done) { done(up); };
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.start();
    fireStorageReady();
    downloadFromLogos();
    const std::string whileStarting = storageStateOf(impl);

    up = true;
    impl.getStorageState();
    fakeStorageNode = defaultNode;

    LOGOS_ASSERT_EQ(whileStarting, std::string("starting"));
    LOGOS_ASSERT_EQ(storageStateOf(impl), std::string("running"));
}

// ── The node starts for a download ───────────────────────────────────────

LOGOS_TEST(a_logos_download_starts_the_node_and_uses_it) {
    logos_test::EventCapture events;
    auto t = LogosTestContext("package_downloader");
    bool started = false;
    const StorageNode defaultNode = fakeStorageNode;
    fakeStorageNode = fakeNode(started);
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.start();
    fireStorageReady();
    const bool startedBeforeDownload = started;

    const bool usable = downloadFromLogos();
    fakeStorageNode = defaultNode;

    LOGOS_ASSERT_FALSE(startedBeforeDownload);
    LOGOS_ASSERT_TRUE(started);
    LOGOS_ASSERT_TRUE(usable);
    LOGOS_ASSERT_EQ(storageStateOf(impl), std::string("running"));
}

LOGOS_TEST(an_https_url_starts_nothing) {
    auto t = LogosTestContext("package_downloader");
    bool started = false;
    const StorageNode defaultNode = fakeStorageNode;
    fakeStorageNode = fakeNode(started);
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.start();
    fireStorageReady();

    const std::shared_ptr<StorageFetcher> fetcher = fakeStorageFetcher.lock();
    const bool handled = fetcher->canHandle("https://example.com/wallet_module.lgx");
    fakeStorageNode = defaultNode;

    LOGOS_ASSERT_FALSE(handled);
    LOGOS_ASSERT_FALSE(started);
    LOGOS_ASSERT_EQ(storageStateOf(impl), std::string("idle"));
}

// The lib asks about every url of a release, whatever the source.
LOGOS_TEST(a_logos_url_under_http_starts_nothing) {
    auto t = LogosTestContext("package_downloader");
    bool started = false;
    const StorageNode defaultNode = fakeStorageNode;
    fakeStorageNode = fakeNode(started);
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.start();
    fireStorageReady();
    impl.setDownloadSource("http");

    const bool usable = downloadFromLogos();
    fakeStorageNode = defaultNode;

    LOGOS_ASSERT_FALSE(usable);
    LOGOS_ASSERT_FALSE(started);
    LOGOS_ASSERT_EQ(storageStateOf(impl), std::string("off"));
}

// A host without storage_module: every download would wait for nothing.
LOGOS_TEST(a_download_before_storage_is_ready_neither_waits_nor_starts) {
    auto t = LogosTestContext("package_downloader");
    bool started = false;
    const StorageNode defaultNode = fakeStorageNode;
    fakeStorageNode = fakeNode(started);
    fakeStorageStartTimeout = std::chrono::seconds(10);
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.start();

    const auto before = std::chrono::steady_clock::now();
    const bool usable = downloadFromLogos();
    const auto waited = std::chrono::steady_clock::now() - before;
    fakeStorageNode = defaultNode;
    fakeStorageStartTimeout = std::chrono::milliseconds(100);

    LOGOS_ASSERT_FALSE(usable);
    LOGOS_ASSERT_FALSE(started);
    LOGOS_ASSERT_TRUE(waited < std::chrono::seconds(2));
    LOGOS_ASSERT_EQ(storageStateOf(impl), std::string("waiting"));
}

// Accepted is not up: the download waits for storageStart.
LOGOS_TEST(a_download_waits_for_storageStart) {
    auto t = LogosTestContext("package_downloader");
    const StorageNode defaultNode = fakeStorageNode;
    fakeStorageNode = slowNode();
    fakeStorageStartTimeout = std::chrono::seconds(10);
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.start();
    fireStorageReady();

    std::thread storage([]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        fireStorageStarted(R"({"success":true,"message":""})");
    });
    const bool usable = downloadFromLogos();
    storage.join();
    fakeStorageNode = defaultNode;
    fakeStorageStartTimeout = std::chrono::milliseconds(100);

    LOGOS_ASSERT_TRUE(usable);
    LOGOS_ASSERT_EQ(storageStateOf(impl), std::string("running"));
}

// "any" then goes to HTTP; the start goes on for the next download.
LOGOS_TEST(a_download_gives_up_on_a_node_that_does_not_start_in_time) {
    auto t = LogosTestContext("package_downloader");
    const StorageNode defaultNode = fakeStorageNode;
    fakeStorageNode = slowNode();
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.start();
    fireStorageReady();

    const bool usable = downloadFromLogos();
    fakeStorageNode = defaultNode;

    LOGOS_ASSERT_FALSE(usable);
    LOGOS_ASSERT_EQ(storageStateOf(impl), std::string("starting"));
}

LOGOS_TEST(the_next_download_retries_a_failed_start) {
    auto t = LogosTestContext("package_downloader");
    bool started = false;
    const StorageNode defaultNode = fakeStorageNode;
    fakeStorageNode = fakeNode(started);
    fakeStorageNode.start = [](std::function<void(bool)> done) { done(false); };
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.start();
    fireStorageReady();

    const bool firstUsable = downloadFromLogos();
    const std::string afterFailure = storageStateOf(impl);
    fakeStorageNode = fakeNode(started);
    const bool secondUsable = downloadFromLogos();
    fakeStorageNode = defaultNode;

    LOGOS_ASSERT_FALSE(firstUsable);
    LOGOS_ASSERT_EQ(afterFailure, std::string("failed"));
    LOGOS_ASSERT_TRUE(secondUsable);
    LOGOS_ASSERT_EQ(storageStateOf(impl), std::string("running"));
}

// Stopped from the Storage app: a download that needs it starts it again.
LOGOS_TEST(a_download_starts_a_node_stopped_by_the_user_again) {
    auto t = LogosTestContext("package_downloader");
    bool started = false;
    const StorageNode defaultNode = fakeStorageNode;
    fakeStorageNode = fakeNode(started);
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.start();
    fireStorageReady();
    downloadFromLogos();
    fireStorageStopped(R"({"success":true,"message":""})");
    started = false;

    const bool usable = downloadFromLogos();
    fakeStorageNode = defaultNode;

    LOGOS_ASSERT_TRUE(started);
    LOGOS_ASSERT_TRUE(usable);
    LOGOS_ASSERT_EQ(storageStateOf(impl), std::string("running"));
}

LOGOS_TEST(stop_ends_a_download_waiting_for_the_node) {
    auto t = LogosTestContext("package_downloader");
    const StorageNode defaultNode = fakeStorageNode;
    fakeStorageNode = slowNode();
    fakeStorageStartTimeout = std::chrono::seconds(10);
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.start();
    fireStorageReady();

    bool usable = true;
    const auto before = std::chrono::steady_clock::now();
    std::thread download([&usable]() { usable = downloadFromLogos(); });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    impl.stop();
    download.join();
    const auto waited = std::chrono::steady_clock::now() - before;
    fakeStorageNode = defaultNode;
    fakeStorageStartTimeout = std::chrono::milliseconds(100);

    LOGOS_ASSERT_FALSE(usable);
    LOGOS_ASSERT_TRUE(waited < std::chrono::seconds(5));
}

// ── startStorage(): the node up before a download needs it ───────────────

LOGOS_TEST(start_storage_before_start_is_refused) {
    auto t = LogosTestContext("package_downloader");
    PackageDownloaderImpl impl;
    makeContextReady(impl);

    LogosMap result = impl.startStorage();

    LOGOS_ASSERT_FALSE(result["success"].get<bool>());
}

LOGOS_TEST(start_storage_under_http_is_refused) {
    auto t = LogosTestContext("package_downloader");
    bool started = false;
    const StorageNode defaultNode = fakeStorageNode;
    fakeStorageNode = fakeNode(started);
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.setDownloadSource("http");
    impl.start();

    LogosMap result = impl.startStorage();
    fakeStorageNode = defaultNode;

    LOGOS_ASSERT_FALSE(result["success"].get<bool>());
    LOGOS_ASSERT_FALSE(started);
    LOGOS_ASSERT_EQ(storageStateOf(impl), std::string("off"));
}

LOGOS_TEST(start_storage_starts_the_node_once_storage_is_ready) {
    auto t = LogosTestContext("package_downloader");
    bool started = false;
    const StorageNode defaultNode = fakeStorageNode;
    fakeStorageNode = fakeNode(started);
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.start();

    LogosMap result = impl.startStorage();
    const bool startedBeforeReady = started;
    fireStorageReady();
    fakeStorageNode = defaultNode;

    LOGOS_ASSERT_TRUE(result["success"].get<bool>());
    LOGOS_ASSERT_FALSE(startedBeforeReady);
    LOGOS_ASSERT_TRUE(started);
    LOGOS_ASSERT_EQ(storageStateOf(impl), std::string("running"));
}

LOGOS_TEST(start_storage_after_ready_starts_the_node_now) {
    auto t = LogosTestContext("package_downloader");
    bool started = false;
    const StorageNode defaultNode = fakeStorageNode;
    fakeStorageNode = fakeNode(started);
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.start();
    fireStorageReady();
    const std::string beforeAsking = storageStateOf(impl);

    impl.startStorage();
    fakeStorageNode = defaultNode;

    LOGOS_ASSERT_EQ(beforeAsking, std::string("idle"));
    LOGOS_ASSERT_TRUE(started);
    LOGOS_ASSERT_EQ(storageStateOf(impl), std::string("running"));
}

// Asked while ready's isRunning probe is out: the probe's answer starts it.
LOGOS_TEST(start_storage_during_the_ready_probe_is_not_lost) {
    auto t = LogosTestContext("package_downloader");
    bool started = false;
    int probes = 0;
    std::function<void(bool)> answerProbe;
    const StorageNode defaultNode = fakeStorageNode;
    fakeStorageNode = fakeNode(started);
    fakeStorageNode.isRunning = [&](std::function<void(bool)> done) {
        if (probes++ == 0) {
            answerProbe = std::move(done);
            return;
        }
        done(started);
    };
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.start();
    fireStorageReady();

    impl.startStorage();
    const bool startedBeforeAnswer = started;
    if (answerProbe) answerProbe(false);
    fakeStorageNode = defaultNode;

    LOGOS_ASSERT_FALSE(startedBeforeAnswer);
    LOGOS_ASSERT_TRUE(started);
    LOGOS_ASSERT_EQ(storageStateOf(impl), std::string("running"));
}

// As before downloads started it: a storage_module that restarted gets its
// node back.
LOGOS_TEST(start_storage_brings_the_node_back_with_storage_module) {
    auto t = LogosTestContext("package_downloader");
    bool started = false;
    const StorageNode defaultNode = fakeStorageNode;
    fakeStorageNode = fakeNode(started);
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.start();
    fireStorageReady();
    impl.startStorage();
    fireStorageGone();

    started = false;
    fireStorageReady();
    fakeStorageNode = defaultNode;

    LOGOS_ASSERT_TRUE(started);
    LOGOS_ASSERT_EQ(storageStateOf(impl), std::string("running"));
}

LOGOS_TEST(start_storage_holds_across_a_switch_to_http_and_back) {
    auto t = LogosTestContext("package_downloader");
    bool started = false;
    const StorageNode defaultNode = fakeStorageNode;
    fakeStorageNode = fakeNode(started);
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.start();
    fireStorageReady();
    impl.startStorage();
    impl.setDownloadSource("http");

    started = false;
    fireStorageReady = nullptr;
    impl.setDownloadSource("any");
    if (fireStorageReady) fireStorageReady();
    fakeStorageNode = defaultNode;

    LOGOS_ASSERT_TRUE(started);
    LOGOS_ASSERT_EQ(storageStateOf(impl), std::string("running"));
}

// A stop from the Storage app stands until a download needs the node.
LOGOS_TEST(start_storage_leaves_a_stopped_node_to_the_next_download) {
    auto t = LogosTestContext("package_downloader");
    bool started = false;
    const StorageNode defaultNode = fakeStorageNode;
    fakeStorageNode = fakeNode(started);
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.start();
    fireStorageReady();
    impl.startStorage();
    fireStorageStopped(R"({"success":true,"message":""})");
    started = false;
    const std::string afterStop = storageStateOf(impl);

    const bool usable = downloadFromLogos();
    fakeStorageNode = defaultNode;

    LOGOS_ASSERT_EQ(afterStop, std::string("idle"));
    LOGOS_ASSERT_TRUE(started);
    LOGOS_ASSERT_TRUE(usable);
}

// stop() ends what startStorage() asked for: the next run starts the node only
// for a download.
LOGOS_TEST(a_restart_forgets_start_storage) {
    auto t = LogosTestContext("package_downloader");
    bool started = false;
    const StorageNode defaultNode = fakeStorageNode;
    fakeStorageNode = fakeNode(started);
    PackageDownloaderImpl impl;
    makeContextReady(impl);
    impl.start();
    fireStorageReady();
    impl.startStorage();
    impl.stop();

    started = false;
    impl.start();
    fireStorageReady();
    fakeStorageNode = defaultNode;

    LOGOS_ASSERT_FALSE(started);
    LOGOS_ASSERT_EQ(storageStateOf(impl), std::string("idle"));
}
