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

## License

[MIT](LICENSE)
