# ModelConverter

## MiniEngine geometry caches

The converter writes one v15 cache per invocation. The application uses the same conversion path for glTF, GLB and H3D sources. For a model named `bistro.gltf` the two commands are

```powershell
.\ModelConverter.exe bistro.gltf bistro.indexed.mini
.\ModelConverter.exe bistro.gltf bistro.meshlet.mini
```

The `.meshlet.mini` suffix selects Mesh Shader geometry. Other `.mini` outputs use Indexed geometry. The application can also read a plain `bistro.mini` by its header. Use the explicit suffixes to keep both encodings next to the source. Each file contains its own scene data and a source identifier. Rebuild both from the same input after source changes. Keep texture paths relative to the output directory.

### Meshlet cache upgrade

The file version stays at v15. Indexed uses encoding 1. Meshlet encoding 2 stores each block’s vertices in local order, with separate position and packed attribute streams. The old Meshlet encoding 1 contains a vertex mapping table and cannot be loaded as encoding 2. Renaming the file does not convert it.

With the original source available, run the second command above or load the source in MiniEngine. The application rebuilds the incompatible Meshlet cache and keeps a matching Indexed cache. Use `-rebuild 1` to regenerate both. If the source is missing, the loader reports the incompatible encoding. Supply a matching Meshlet encoding 2 cache or use a valid Indexed cache.

The application also rebuilds missing or stale encodings from an available source. Without a source it can load one valid cache on a compatible device, including an existing v14 `.mini` for Indexed rendering. A mismatched pair is never combined. Keep the old file for older executables.

## Build dependencies

The Visual Studio project imports the `assimp-v143` package specified in [packages.config](packages.config). Other input formats use the Assimp importer. The native glTF, GLB and H3D conversion path is shared with the [application](../Application/README.md).
