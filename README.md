# logos-package-downloader-module

Logos module that wraps [logos-package-downloader](https://github.com/logos-co/logos-package-downloader) as a process-isolated service, exposing its **multi-repository** catalog + download functionality via LogosAPI.

> 📖 The `logos-repo.json` / `index.json` formats behind this API are
> specified in
> [logos-modules-release-tool/docs/catalog-format.md](https://github.com/logos-co/logos-modules-release-tool/blob/main/docs/catalog-format.md).

The underlying `logos-package-downloader` library is plain C++17 with libcurl (no Qt). The module's own implementation (`PackageDownloaderImpl`) is also pure C++ — it lives in `src/package_downloader_impl.{h,cpp}` and uses `std::string` / `std::vector` / `LogosList` (alias for `nlohmann::json`) instead of Qt types. The Qt plugin glue layer is auto-generated at build time by `logos-cpp-generator --from-header`, driven by `"interface": "universal"` in `metadata.json`. All library calls are synchronous — the Logos runtime auto-generates async wrappers for IPC, so callers never block.

## Module API

All methods are accessible via LogosAPI from other modules and UI
plugins. They're synchronous in the library; the Logos runtime
auto-generates `*Async` wrappers for IPC, so callers never block.

### Lifecycle

Loading the module does nothing: it reads no configuration and leaves
`storage_module` alone. A consumer calls `start()` before its first call, and
every other method is refused with `the downloader is not started` until then
(the list getters answer empty). The exception is `setDownloadSource()`: before
`start()` it is held and saved by `start()`, so a first run can pick `"http"`
before the downloader watches the storage node.

The storage node starts only when a download needs it: the first download that
picks a `logos:` URL starts the node if it is not running, and waits up to 10 s
for it. Under `"any"` a node that does not come up in time falls back to HTTPS;
under `"logos"` the download fails. A failed start is tried again by the next
download, and so is a node stopped in the Storage app.

A consumer that wants the node sooner calls `startStorage()` after `start()`.
The node then starts at once, or as soon as `storage_module` is ready, and
again whenever `storage_module` comes back, until `stop()`. A switch to `"http"`
and back keeps the request. Basecamp asks for the node this way when its source
is not `"http"`; logosctl leaves it to the first download.

| Method | Return | Description |
|--------|--------|-------------|
| `start()` | `QVariantMap` | Load the repository configuration and, when the download source is not `"http"`, watch `storage_module`. It does not start the node. Idempotent: a second call succeeds and does nothing |
| `startStorage()` | `QVariantMap` | Start the storage node now, or once `storage_module` is ready, and again each time it comes back, until `stop()`. Refused before `start()` and under `"http"` |
| `stop()` | `QVariantMap` | Cancel the downloads in flight and let go of the storage node, without stopping it: it is shared |
| `getState()` | `QString` | `"stopped"` or `"running"` |
| `getStorageState()` | `QVariantMap` | `{ state, error }`: the downloader's use of the storage node. `state` is `"off"` (stopped, or the source is `"http"`), `"waiting"` (for `storage_module` to be ready), `"idle"` (not running; the next download from a `logos:` URL starts it), `"starting"`, `"running"` or `"failed"`, with `error` saying why |

`stateChanged(state)` is emitted when `start()` or `stop()` changes the state,
with the new one (`"running"` or `"stopped"`). A call that changes nothing emits
nothing, and neither does an unload.

`storageStateChanged(state, error)` is emitted on each change of
`getStorageState()`. Switching the source to `"http"` lets go of the node
(`"off"`) without stopping it; switching back watches it again (`"idle"`, or
`"running"` if something else started it, or `"starting"` after `startStorage()`).
A node stopped elsewhere goes back to `"idle"`.

### Repositories

A repository is the URL of a `logos-repo.json`. The built-in default repo
is always present; user repos are added/removed/toggled here and persisted
under the module's data directory. Mutating calls return
`{ success: bool, error?: string }`.

| Method | Return | Description |
|--------|--------|-------------|
| `addRepository(url)` | `QVariantMap` | Add a user repository by its `logos-repo.json` URL |
| `removeRepository(url)` | `QVariantMap` | Remove a user repository (the default can't be removed) |
| `setRepositoryEnabled(url, enabled)` | `QVariantMap` | Enable / disable a repository |
| `listRepositories()` | `QVariantList` | Configured repos: `{url, enabled, isDefault, name, displayName, description, homepage, indexUrl, trustedSignerDids[], resolveError}` |
| `refreshCatalog()` | `QVariantMap` | Re-fetch every enabled repo's `logos-repo.json` + `index.json` |

### Catalog

| Method | Return | Description |
|--------|--------|-------------|
| `getCatalog()` | `QVariantList` | Merged catalog across all enabled repos. Each entry: `{repositoryUrl, repositoryName, repositoryDisplayName, name, type, category, author, description, icon, versions[]}` (versions newest-first) |
| `getCatalogForRepo(urlOrName)` | `QVariantList` | Same shape, scoped to one repository |
| `getLogosNames()` | `QVariantList` | The names only Logos publishes under: every package Logos's own index lists with a release of its own, and each of its apps' `<name>_backend`. Learned whenever that index is read; turning Logos's catalog off or removing it with none known reads it first. Saved with the repositories, and they only grow. Empty until it has been read, and before `start()` |

### Resolve & download

| Method | Return | Description |
|--------|--------|-------------|
| `resolveDependencies(depsJson, installedJson)` | `QVariantList` | **Preview, no download.** Resolve a manifest-style dep list into install-ordered entries `{name, version, rootHash, repositoryUrl, url, topLevel}`. `installedJson` (optional `[{name,version,rootHash}]`) lets it omit transitive deps already satisfied on-disk |
| `downloadResolvedDependencies(depsJson, installedJson)` | `QVariantList` | Resolve **and** download every entry in install order. Each result: `{name, path, error?}` |
| `downloadPinned(repoUrlOrName, name, version, rootHash)` | `QVariantMap` | Download one exact build. Empty args mean "any": empty repo → any enabled repo, empty version → newest, empty rootHash → don't disambiguate. Returns `{name, path, error?}` |

### Usage from another module

```cpp
LogosModules logos(logosAPI);

// Once, before the first call
logos.package_downloader.start();

// Add a repository, then browse the merged catalog
logos.package_downloader.addRepository("https://example.com/my/logos-repo.json");
QVariantList catalog = logos.package_downloader.getCatalog();

// Preview what installing chat_module would change (no download yet)
QVariantList plan = logos.package_downloader.resolveDependencies(
    R"([{"name":"chat_module"}])", /*installedJson*/"");

// Resolve + download chat_module and its deps, then install each
QVariantList results = logos.package_downloader.downloadResolvedDependencies(
    R"([{"name":"chat_module"}])", /*installedPackagesJson*/"");
for (const auto& r : results) {
    QVariantMap item = r.toMap();
    if (!item.contains("error"))
        logos.package_manager.installPlugin(item["path"].toString(), false);
}

// Download one exact build (pin repo + version)
QVariantMap one = logos.package_downloader.downloadPinned(
    "my-catalog", "wallet_module", "1.0.0", /*rootHash*/"");
```

## Storage downloads

A catalog entry can advertise its package over two protocols in its `urls`
array: a `logos:<network>:<cid>` and an HTTPS URL. When the storage node runs
on that network, the package is fetched from the storage network. Otherwise,
and on failure, the HTTPS URL is used.

## Building

```bash
nix build          # module plugin + auto-generated headers (single combined output)
ws build logos-package-downloader-module --auto-local   # workspace-aware build with local overrides
```

The build produces `lib/package_downloader_plugin.{so,dylib}` (the Qt plugin) plus `lib/libpackage_downloader_lib.{so,dylib}` (the bundled external library) and `include/*.h` (auto-generated client API headers consumed by other modules).

## Doc-test

`doctests/package-downloader-storage.test.yaml` runs an end-to-end test by
creating a local setup with a storage node, a local repo, and a module
instance. It verifies that the module can fetch a package from the storage
network.

```bash
cd doctests && ./run.sh
```

## Dependencies

Direct flake inputs (`flake.nix`):

- `logos-module-builder` — provides `mkLogosModule`, the Qt plugin glue generator, and brings in `logos-cpp-sdk` + `logos-module` transitively.
- `logos-package-downloader` — the underlying C++ download library (plain C++ + libcurl), staged into `lib/` at build time and linked into the plugin.
- `storage_module` — the storage node, reached through the generated `modules().storage_module` client. The input name matches the `metadata.json` optional dependency; the first download from a `logos:` URL, or `startStorage()`, configures and starts the node (`launchStorage`).
- `modules_state` — tells the downloader when `storage_module` is ready, through `modules().modules_state`. Also an optional dependency in `metadata.json`.

Resolved transitively through the builder:

- `logos-cpp-sdk` — LogosAPI, IPC, `LogosMap`/`LogosList` aliases, `logos-cpp-generator`.
- `logos-module` — plugin introspection (`PluginInterface`).
