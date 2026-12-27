# MiniEngine

MiniEngine is a DirectX 12 engine starter kit from Microsoft's DirectX Graphics Samples.

See the [MiniEngine Application guide](MiniEngine/Application/README.md) (`MiniEngine/MiniEngine.slnx`) for building and running the scene application with Bistro and custom `.scene.json` scenes. The [MiniEngine ModelViewer guide](MiniEngine/readme.md) covers the standalone ModelViewer example.

## Clustered Forward+

With 95 point lights in Bistro, Clustered Forward+ cut GPU frame time by **44.2%** while matching Forward's image.

| Bistro · Point lights off | Bistro · 95 point lights on |
|:---:|:---:|
| [![Bistro street without point lights](docs/images/bistro-0-lights.png)](docs/images/bistro-0-lights.png) | [![Street lamps and colored bulbs lighting the Bistro storefronts](docs/images/bistro-95-lights.png)](docs/images/bistro-95-lights.png) |

Both benchmarks use **95 lights** at the default camera position, 1080p on an RTX 2060 SUPER.

| GPU time per frame | Forward | Clustered Forward+ | Change |
|---|---:|---:|---:|
| Light culling | Skipped | 0.057 ms | +0.057 ms |
| Main color | 4.787 ms | 1.454 ms | −69.6% |
| Transparency | 0.307 ms | 0.106 ms | −65.4% |
| **Three stages combined** | **5.087 ms** | **1.620 ms** | **−68.2%** |
| **Full frame** | **7.745 ms** | **4.319 ms** | **−44.2%** |

Nsight GPU Trace measures each stage and their per-frame sum. Full-frame times come from engine CSV logs without a profiler. All values are medians. [Full benchmark and other views](profile-result/2026-12-23-Clustered-Forward-Plus/README.md)

## Mesh Shaders

Switching from indexed drawing to mesh shaders cut GPU frame time by **4.2%** in [Bistro with 95 point lights](docs/images/bistro-95-lights.png). The two paths produced identical depth and shadow maps. Before post-processing, only 192 of 2,073,600 pixels differed in color.

Both paths cull whole objects on the GPU. The mesh shader path also skips small groups of triangles (meshlets) outside the current view.

| Bistro · Main view | Bistro · Shadow map |
|:---:|:---:|
| 3,003,198 → 2,649,399 triangles (**−11.8%**) | 1,853,150 → 1,128,487 triangles (**−39.1%**) |

The comparison uses **Clustered Forward+** at the default camera position, 1080p on an RTX 2060 SUPER with fixed GPU and memory clocks.

| GPU time per frame | Indexed drawing | Mesh shaders | Change |
|---|---:|---:|---:|
| Depth prepass | 0.628 ms | 0.461 ms | −26.5% |
| Shadow map | 0.385 ms | 0.334 ms | −13.1% |
| Main color | 1.462 ms | 1.521 ms | +4.0% |
| **Full frame** | **4.385 ms** | **4.200 ms** | **−4.2%** |

Stage times are medians from Nsight GPU Trace. Full-frame times are medians from engine CSV logs without a profiler. The CPU time difference was within measurement noise. [Full benchmark and other views](profile-result/2026-12-27-Bistro-Meshlet-AS/README.md)

## License

[MIT](LICENSE)
