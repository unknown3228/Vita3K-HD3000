# Intel HD Graphics 3000 / OpenGL 3.3 limitations

## Reference platform

The recorded test platform is an Intel Core i5-2520M system with Intel HD Graphics 3000 (Sandy Bridge / SNB GT2), Debian GNU/Linux 13 (trixie), Mesa 25.0.7-2+deb13u1 and the `crocus` driver.

The runtime log reports an effective **OpenGL 3.3 Core Profile** and **GLSL 3.30**. Do not mistake a context-creation message or requested version for the effective implementation version. Runtime capability checks are authoritative.

## Known capability gaps

| Capability | Observed state | Consequence |
|---|---|---|
| Shader Storage Buffer Objects (SSBO) | Unavailable | Renderer uses a UBO fallback; capacity and paging limits apply |
| Uniform Buffer Objects fallback | Available; 65,536-byte page size and up to 14 pages per shader stage in recorded logs | Large shader data layouts may exceed fallback limits |
| Image load/store | Unavailable | Image-based blending paths cannot be used natively |
| Programmable blending / shader interlock | Required extensions unavailable | Some blending effects need another implementation or remain unsupported |
| Newer GLSL operations | Some functions unavailable in the effective GLSL path | Newer shaders may fail to compile or need compatibility rewrites |
| FSR shader path | Recorded compile errors for `bitfieldExtract`, `bitfieldInsert`, `textureGather` | Do not advertise FSR as working on this target without a corrected, tested path |

## Engineering approach

- Query runtime extensions and limits; do not infer support from a requested context version.
- Prefer native OpenGL 3.3 implementations for supported operations.
- Use CPU fallbacks only where correctness is possible and performance cost is understood.
- Disable or clearly report features that cannot be emulated safely.
- Keep diagnostic workarounds behind explicit capability flags and label incomplete synchronization semantics.
- Add tests for shader compilation, buffer bounds, framebuffer behavior and readback correctness.

The project targets a specific legacy GPU and driver capability set. It does not turn the HD 3000 into an OpenGL 4.x device, and it does not guarantee acceptable performance for every fallback. Assign every feature a status: native, emulated, disabled, experimental or unsupported.
