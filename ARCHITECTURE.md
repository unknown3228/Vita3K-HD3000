# Architecture overview

Vita3K separates emulation, shader translation and rendering. The OpenGL renderer lives under vita3k/renderer, shader translation under vita3k/shader, and GL shader utilities under vita3k/glutil.

The HD3000 work touches capability state, GL draw and synchronization paths, surface caching, uniform handling and shader translation. Recorded experiments use uniform buffers where shader storage buffers are unavailable. Framebuffer-fetch experiments have synchronization limitations and remain experimental. CPU fallback is a project goal; individual paths require verification against the current source and hardware.

This overview describes the areas touched by the working tree. A complete implementation-level review remains outstanding.
