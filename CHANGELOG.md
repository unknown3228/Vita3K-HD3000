# Development record

## December 2026

The December 9 handoff records a Minecraft Vita test on Intel HD Graphics 3000 with OpenGL 3.3. The recorded result includes blue pixels in leaves and purple lines along some block edges.

The consolidated status records an unsuccessful Mortal Kombat 9 run. A December 14 discussion records Walking Dead Season Two reaching an outdoor scene with severe geometry distortion. Neither is confirmed playable.

The current working tree contains uncommitted changes beyond its recorded base commit. These entries describe dated records, and do not represent separate Git commits. Earlier chronology remains to be established from the available handoff and logs.

### Evidence and discrepancies

The December 9 handoff's original version history describes a change to GL register-format attribute component counts in sync_state. It reports a visible Minecraft scene, low performance and font problems. That scene was described as free of visible artifacts. The later status draft reports artifacts in other observations. These records do not establish that every scene renders correctly.

The handoff records a SHA256 for the test executable and warns that a backup bearing an earlier name contained the promoted binary. Filenames alone cannot establish build provenance.

The source repository is shallow. Its current HEAD is b123d9ddc974a5e81fdfba92f0eed9c4428d11d4 on hd3000-opengl33. The working tree has 25 tracked modifications and 40 untracked files. No commits have been invented to represent these changes.

## Earlier discussion record

The following milestones summarize the development discussions. Dates follow the available records. Probe binaries and hypotheses were experimental and are not separate Git commits.

### November 25–26

- Prepared the Linux build environment and checked available disk space, filesystem behavior and compiler versions.
- Investigated the OpenGL 3.3 path with Minecraft. Early runs reached the running state but failed on repeated game shader compilation errors. Screen shaders and game shader translation were examined separately.

### November 27–29

- A Super Meat Boy / Mortal Kombat 9 test reported SIGILL, exit code 132. The investigation shifted to the generated CPU instructions and the Sandy Bridge CPU.
- Built isolated shader-analysis and framebuffer-fetch probes. Recorded builds and launchers separately to keep the baseline intact. Some checks exposed limitations in the effective GL feature set and mask handling.

### November 30 – December 1

- Presentation diagnostics recorded frames through a 720×408 RGBA8 texture. A delayed readback of one texture returned zeros, which did not establish that it was the displayed frame.
- Examined depth/stencil load state and vertex shader uniform inputs, including the matrix used by a Minecraft shader.

### December 8–9

- Linked separate GXP metadata and raw-parameter probes. The recorded shader pair was invoked repeatedly, and the investigation focused on vertex uniform data.
- The December 9 handoff records a visible Minecraft scene after the register-format component-count change. It also notes low performance and font issues. Later observations recorded blue pixels in leaves and purple lines at block edges.

### December 11–14

- Examined repeated compilation of identical generated GLSL under different GXM hashes. The recorded cache keys used the original GXM hashes.
- Investigated a Minecraft regression and a TWD2 depth/stencil experiment. The December 13 discussion identified that the existing BeginSceneEx delegation did not pass the separate store surface.
- A December 14 TWD2 run reached an outdoor scene, with severe geometry distortion. The log showed alternating depth surfaces and a shader using skinning matrices. Neither observation established a complete fix.
