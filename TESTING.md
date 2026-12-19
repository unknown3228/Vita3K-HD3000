# Testing and compatibility policy

## Test-result vocabulary

- **Builds:** compilation and linking completed.
- **Starts:** emulator process initializes and remains alive.
- **Launches title:** title boot sequence begins.
- **Renders:** visible graphics are produced; artifacts must be recorded.
- **Playable:** sustained gameplay works with usable input and no blocking defects during the stated test.
- **Completable:** a completion criterion was reached.
- **Not verified:** insufficient evidence exists for a stronger claim.

A successful build is not evidence that a game works. A title reaching its intro is not evidence that it is playable.

## Primary baseline procedure

1. Record Git commit, branch, dirty-tree state and build configuration.
2. Record exact binary path, file size and SHA256.
3. Record OS, kernel, CPU, RAM, GPU, Mesa version, driver and effective GL/GLSL versions.
4. Record renderer backend and relevant runtime feature flags.
5. Use an isolated config/cache for reproducibility, but do not publish its contents.
6. Test Minecraft: PlayStation Vita Edition (`PCSE00491`) v1.00 using the known baseline conditions.
7. Record whether the title starts, renders, accepts input and remains playable; list artifacts explicitly.
8. Preserve the raw log privately and a sanitized summary separately.

## MK9 gate

Mortal Kombat 9 (`PCSB00106`) remains **not verified**. A new test must record exact binary hash, source commit, title version, launch procedure, exit/crash outcome and relevant renderer log. Do not merge a test-specific workaround into the main branch only because it changes crash behavior; establish cause and run regressions first.

## Regression set

At minimum, check every candidate mainline change against:

- Minecraft primary launch and sustained-rendering baseline.
- Shader compilation on the actual GL 3.3 implementation.
- UBO fallback allocation and page bounds.
- Framebuffer fetch / blending paths changed by the patch.
- A title or test exercising the changed renderer operation.

Keep full raw logs private when they contain local paths or game-specific data. Publish only a reviewed summary and redacted evidence.
