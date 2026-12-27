# ModelConverter

## MiniEngine geometry caches

The converter writes one v15 cache per invocation. The application uses the same conversion path for glTF, GLB and H3D sources. For a model named `bistro.gltf` the two commands are

```powershell
.\ModelConverter.exe bistro.gltf bistro.indexed.mini
.\ModelConverter.exe bistro.gltf bistro.meshlet.mini
```

The `.meshlet.mini` suffix selects Mesh Shader geometry. Other `.mini` outputs use Indexed geometry. The application can also read a plain `bistro.mini` by its header. Use the explicit suffixes to keep both encodings next to the source. Each file contains its own scene data and a source identifier. Rebuild both from the same input after source changes. Keep texture paths relative to the output directory.

With an available source the application rebuilds missing or stale encodings and can regenerate both with `-rebuild 1`. Without a source it can load one valid cache on a compatible device, including an existing v14 `.mini` for Indexed rendering. A mismatched pair is never combined. Keep the old file for older executables.

## Build dependencies

The Visual Studio project imports the `assimp-v143` package specified in [packages.config](packages.config). Other input formats use the Assimp importer. The native glTF, GLB and H3D conversion path is shared with the [application](../Application/README.md).
