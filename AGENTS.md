# Repository Guidelines

You are an expert software engineer with guru-like knowledge of C++ audio plugin development using JUCE.

This document outlines the structure, build process, coding style, testing, and contribution guidelines for the Boomerang audio looper plugin repository.

Read the README.md first for an overview of the project, including detailed behavioral requirements, then refer to this document for development-specific information.

**Also read `.session-log.md` for recent session progress and open items.**

Also review the CODE_REVIEW_FINDINGS.md for a summary and details on known issues in the codebase. The JUCE implementation is now on the main branch.

Refer to JUCE_TIPS_AND_TRICKS.md for JUCE-specific best practices, debugging techniques, and common pitfalls.

## Project Structure & Module Organization

- `Source/`: core C++ code (PluginProcessor, PluginEditor, LooperEngine).
- `Tests/`: automated audio tests (`BoomerangTests`), see [Testing Guidelines](#testing-guidelines).
- `build/`: generated build artifacts and Makefile.
- `JUCE/`: JUCE framework (git submodule).
- `archive/plug-n-script/`: archived legacy Plug n Script implementation.
- `Presets/`, `midi/`, `img/`: assets and examples.

## Build, Test, and Development Commands

- Full build: `./build.sh` (cleans, configures, builds, runs the tests, then pluginval; installs via COPY_PLUGIN_AFTER_BUILD).
- Incremental build from build dir: `cd build && make -j8` (builds and auto-installs changed targets).
- After committing: `cd build && make -j8` (git hash updates automatically at build time; only PluginEditor.cpp recompiles).
- Note: Plugins auto-install to system directories when rebuilt via COPY_PLUGIN_AFTER_BUILD.
- Build installer: `./build-installer.sh` (creates macOS .pkg installer with VST3, AU, and Standalone).
- Audio tests: `cmake --build build --target BoomerangTests -j8 && ctest --test-dir build --output-on-failure` (see [Testing Guidelines](#testing-guidelines)).
- Host validation: `cd build && make validate` (builds the VST3 if needed, then runs pluginval at CI's strictness level 5; `./build.sh` runs it automatically at the end). Install with `brew install --cask pluginval`, then re-run cmake so it gets found; the cask doesn't put `pluginval` on `PATH`, but CMake looks in `/Applications`.
- AU validation (macOS): `cd build && make validate-au` (builds and installs the AU, then runs `auval -v aumf BOOM MCMW`).
- Version is set in `CMakeLists.txt` via `VERSION` and `BOOMERANG_VERSION_SUFFIX` variables.
- Link-time optimization: `-DBOOMERANG_LTO=ON` (default). CI builds branches/PRs with `OFF` and only `v*` tag (release) builds with `ON`, because LTO is most of the CI build time (2-4 min of linking per OS; compiling is cached by ccache/sccache). Pass `-DBOOMERANG_LTO=OFF` for faster local iteration.

## Coding Style & Naming Conventions

- C++17 JUCE code; prefer straightforward JUCE patterns.
- Indent with 2 spaces; brace on same line for functions/methods.
- Use `snake_case` for locals/parameters, `CamelCase` for types, `PascalCase` for JUCE components.
- Avoid shadowing class members; keep signed/unsigned consistent for buffer indices.
- Add brief comments when intent isn’t obvious.
- Prefer simpler code over clever constructs. Easy-to-maintain code is better than complex optimizations.
- Re-use existing patterns in the codebase for ease of understanding and consistency. Re-use existing JUCE functionality where possible. Don't reinvent the wheel. Do not introduce new dependencies unless absolutely necessary.
- Follow DRY and YAGNI principles.

## Agent Best Practices

- **Always use absolute paths** in terminal commands (e.g., `/Users/maximiliancascone/github/boomerang-plugin/CMakeLists.txt` not `CMakeLists.txt`). Terminal sessions may be in unexpected directories like `build/`.
- When running `git add`, use full paths or `cd` to repo root first: `cd /Users/maximiliancascone/github/boomerang-plugin && git add file.txt`
- Check paths and filenames for typos and existence before running commands that depend on them.
- Don't chain commands that depend on each other without checking exit status of the first command.
- When asked to "quit and restart GP" or similar, run: `osascript -e 'quit app "GigPerformer5"' && sleep 2 && open -a "GigPerformer5"`
- When asked to "restart standalone" or similar, run: `osascript -e 'quit app "Boomerang+"' && sleep 2 && open -a $BOOM_STANDALONE_PATH` (the env var is exported in my `.alias` file).

## GitHub Actions Best Practices

- Reference actions by their latest full version (`actions/checkout@v7.0.1`), not a floating major tag (`@v7`). Dependabot (`.github/dependabot.yml`) opens a weekly PR for each new release, so versions stay current without floating.
- Action versions are locked to commit SHAs in `.github/workflows/actions.lock` ([gh-actions-lock](https://github.com/github/gh-actions-lock)). Dependabot updates the lockfile in its own PRs. After adding or changing a `uses:` line by hand, run `gh actions-lock` (it rewrites a new `@v7` to the newest full version) and commit the lockfile with the workflow change; never edit it by hand. Check with `gh actions-lock --verify`.

## CI/CD & Release Process

The repository uses GitHub Actions for CI/CD:

1. **Build workflow** (`.github/workflows/build.yml`, runs on PRs, pushes to `main`, and `v*` tag pushes): Builds macOS (universal), Windows, and Linux in parallel. macOS bundles are signed + notarized via `build-installer.sh` BEFORE the zip is packed (the standalone app also gets the notarization ticket stapled). A validate job runs `pluginval` on the artifacts; it does NOT rebuild.
2. **Release workflow** (`.github/workflows/release.yml`, runs on `v*` tag push): waits for the tag-triggered Build run of that commit (`gh run watch`), downloads its artifacts, and creates a GitHub Release with `Boomerang-latest-*` asset aliases for stable Gumroad URLs. A manual `workflow_dispatch` with a tag input re-releases an existing tag.

To create a release:
1. Tag the commit and push the tag: `git tag v3.0.0-alpha.2 && git push origin v3.0.0-alpha.2`
   - No need to wait for the branch build first: the tag push triggers its own Build whose checkout contains the tag, so `git describe` versions the artifact names AND the in-plugin version string with the tag (a branch-push build can only ever produce `<prev-tag>+N.gHASH`).
2. The Release workflow waits for that build, then publishes the release at https://github.com/MC-Music-Workshop/boomerang-plugin/releases. Tags with a `-` are pre-releases; stable tags become Latest, which is what the `releases/latest` download links (Gumroad, KVR) serve.
3. Release notes are generated like midi-captain-max's: a status header from the tag (alpha/beta/rc/stable), GitHub's "What's Changed" since the previous tag, then `tools/release_notes.md` (installation and how to help; `${NOTES}` and `${VERSION}` are filled in). Edit that template, not each release.

Version strings come from `git describe --tags` at CMake configure time (`CMakeLists.txt`); only the git hash refreshes at build time. A local incremental `make` after tagging will NOT update the version — re-run `./build.sh` (re-configure) to pick up a new tag locally.

3. **Homebrew workflow** (`.github/workflows/homebrew.yml`, `workflow_dispatch` only): `release.yml` dispatches it after creating a release (its `GITHUB_TOKEN`-published releases don't fire `release: published`). It bumps `version` + `sha256` in `Casks/boomerang@alpha.rb` (every release), `Casks/boomerang@beta.rb` (every release except alphas) and `Casks/boomerang.rb` (stable releases only: tags without a `-`) of [`MC-Music-Workshop/homebrew-tap`](https://github.com/MC-Music-Workshop/homebrew-tap) using the org secret `HOMEBREW_TAP_TOKEN` (unset → warning, no bump).
   - Backfill or retry: `gh workflow run homebrew.yml -f tag=v2.6.0-alpha.3`
   - The cask expects the pkg named `Boomerang-{version}.pkg` (tag minus the `v`) and the package ids `com.MCMusicWorkshop.Boomerang.{vst3,au,standalone}` from `build-installer.sh`. Renaming either breaks `brew install`/`brew uninstall` until the cask is edited to match.
   - The three casks install the same pkg ids, so they declare `conflicts_with` each other; switching means uninstalling one first.

Local testing with `act` (requires Docker):
- `act -l` — list available jobs
- `act -n push` — dry run the workflow
- `act -n push --matrix os:ubuntu-latest` — dry run specific matrix entry

## Testing Guidelines

`Tests/` holds known-input / known-output audio tests, built as the `BoomerangTests` executable and run by CTest (CI runs them on every platform after the build).

**How:**

```bash
cmake --build build --target BoomerangTests -j8
ctest --test-dir build --output-on-failure        # everything that should pass
BOOMERANG_RUN_KNOWN_BUGS=1 ./build/BoomerangTests  # also run the known-bug tests (these fail)
```

- `Tests/LooperEngineTests.cpp`: the engine on its own (record, play, reverse, half speed, Once, stack, buffer full).
- `Tests/ProcessorTests.cpp`: the processor through its host parameters (input source, mono input, transport, saved state), plus re-recording the way a host-mapped pedal drives it.
- `Tests/EditorTests.cpp`: the plugin window clicked with the mouse, checking what reaches the looper and which LEDs are drawn lit, on every skin.
- `Tests/TestHelpers.h`: test signals, the `EngineDriver` / `ProcessorDriver` that feed audio in blocks, and the `BoomerangTest` base class.

Every change gets a test: an audio test for the engine or processor, an editor test for the window (buttons, LEDs, click handling). `./build.sh`, CI (all three platforms) and the release workflow all run the suite, so a failing test blocks the build and the release.

When adding a test:

- Build inputs from `ramp()`. Its values are exact in float, so copy and passthrough paths compare bit-for-bit; pass `gain_tolerance` only where the stack gain is involved.
- Wrap scenarios in `forEachBlockSize()`. The audio must not depend on the host buffer size, and several bugs only show at some sizes.
- Press buttons only between `run()` calls, as the drivers do.
- If the test exposes a bug you are not fixing now, wrap it in `knownBug("#N description", ...)`. It is skipped by default and runs with `BOOMERANG_RUN_KNOWN_BUGS=1`. When the bug is fixed, turn it back into a normal `beginTest`.
- The tests link the plugin's shared code, so they use the real `LooperEngine` and `BoomerangAudioProcessor`. The test app runs a JUCE message loop on the main thread; `flushMessageQueue()` waits for the engine's state echoes to reach the host parameters.

Editor tests (`EditorTests.cpp`) open the window in a `VirtualWindow`: a desktop window that exists only in memory. Mouse events fed to it run through JUCE's whole mouse handling, the way a real click does, so they reproduce mouse-pipeline bugs such as the release flash below (#71). Nothing appears on screen, the real pointer never moves, and no display is needed (they pass on Linux with no X server). Click footswitches with `EditorDriver::click()` and read the LEDs with `litLeds()`, which samples a picture of the window at each LED's centre.

What they don't cover: anything drawn between events (the virtual window never paints, which matches the invisible footswitches but not visible buttons), hover (JUCE takes it from the real pointer), and host-specific window behaviour. Check those in a plugin host or the JUCE Standalone build (`Boomerang_artefacts/Standalone`). When reproducing issues, note loop length, direction, Once/Stack states, and host buffer size.

## Commit & Pull Request Guidelines

- Keep commits scoped and descriptive (e.g., `Fix reverse playhead wrap`).
- Reference GitHub issues when applicable.
- PRs: include a short summary, reproduction steps, expected/actual behavior, and screenshots/GIFs if UI-visible.
- Call out audio behavior changes and any new warnings/errors.

## Known Pitfalls (Agent Notes)

- Issue #36 (VST3 signing warnings): macOS code signing + notarization now works in CI. Secrets are org-level (MC-Music-Workshop). Local builds are unsigned.
- Issue #55 (Windows Authenticode signing): Tracked but low priority. Windows SmartScreen warnings expected for unsigned builds.
- **Linux GPG signing**: ✅ **COMPLETE** - Implemented and operational in CI as of 2026-02-16. Linux releases are signed with GPG detached signatures (`.asc` files). Key ID: `241C529DF2E79E51`. Requires `GPG_PRIVATE_KEY` and `GPG_PASSPHRASE` secrets. See `docs/GPG_SIGNING.md` for details and `GPG_SIGNING_SUCCESS.md` for verification results.
- Issue #44 (volume controls entire signal) is a known bug being investigated.
- Issue #43 (REC LED when stacking) is an enhancement request.
- Current release: v2.0.0-beta-1 (JUCE port). Beta quality - core functionality stable, polishing phase. Builds shipped: VST3, AU (macOS), Standalone app (macOS); Windows/Linux use VST3. Installation paths: `~/Library/Audio/Plug-Ins/Components`, `~/Library/Audio/Plug-Ins/VST3`. Please file new issues for any problems.
- **Two plugin installs on dev machines**: the pkg installer (and `brew install boomerang@beta`, which runs the same pkg) puts the app in `/Applications` and the plugins in `/Library/Audio/Plug-Ins/`. Local builds copy the plugins to `~/Library/Audio/Plug-Ins/` instead (COPY_PLUGIN_AFTER_BUILD). Both copies have the same plugin ID, so hosts may list it twice or load the dev build. Delete the `~/Library` copies to test the released build.
- **Bundle version (Finder Get Info, AU version)** comes from `juce_add_plugin VERSION`, which is the numeric `X.Y.Z` taken from the git tag. Without it, JUCE falls back to `project(VERSION)`, the placeholder `3.0.0`.
- releases/ folder is git-ignored; use GitHub Releases for distribution instead.
- **Never echo to a button input parameter.** `record`, `play`, `once`, `onceOff`, `stack` and `slow` only carry presses (momentary: act on the 0 → 1 edge). Engine state goes out on a read-only `*State` output (`recordState`, `playState`, `onceState`, `stackState`, `slowMode`). An echo into an input leaves it at 1, so the pedal's next press changes nothing and is lost (issues #66, #71, v3 change). Only the switches `thruMute` and `reverse` echo to their own parameter, because their value is their state. Adding an output: append it to `createParameterLayout()` with a higher version hint than the newest parameter, so existing VST3 indices and AU order stay put.
- **Invisible (alpha 0) footswitch buttons + `onStateChange`**: on mouse-up, JUCE `Button::mouseUp` flashes a button that was never painted in its down state (`lastStatePainted`) back to `buttonDown` for 100ms. Alpha-0 components are never painted, so every click fires a phantom second press/release through `onStateChange`. Gate press detection on `isMouseButtonDown()` (see the STACK handler, issue #71). `onClick` isn't affected.
- **Testing the UI**: write an editor test (see [Testing Guidelines](#testing-guidelines)). Its clicks do reproduce the flash above; scripted `setState()` / engine calls don't. To look at the real window, run a second standalone with isolated settings, `HOME=<tmp dir> "$BOOM_STANDALONE_PATH/Contents/MacOS/Boomerang+" &`, then kill it by PID.
- **Don't drive the standalone with OS-level synthetic clicks** (CGEvent, `cliclick`): they move the user's real pointer and land in whatever window is on top at that point. Feeding events to a real JUCE window in-process doesn't work either: on macOS JUCE asks the window server whether the click point is really on the window, so a covered or off-screen window drops every click. That's why the editor tests use `VirtualWindow`.
- Release notes style preference: concise Markdown with top-level title like `v2.0.0-beta-1 (JUCE port)`, sections for What's new, Installation (macOS and Windows/Linux), Known issues, and How to help (link to new issue form). Tone should be direct and instructional.

## Tech Debt

- **Reusable signing action**: The macOS code signing + notarization logic is duplicated between `boomerang-plugin` and `midi-captain-max`. Extract into a reusable composite action or shared workflow. See `midi-captain-max/.github/workflows/ci.yml` for the canonical pattern. Priority: medium (pay this down before adding a third repo).

## Template Substitution

**Principle: Always do the simple thing until you can't.**

For installer templates (`installer-resources/*.template`), we use `sed` for variable substitution:

```bash
sed -e "s/{{VERSION}}/$VERSION/g" -e "s/{{IDENTIFIER}}/$IDENTIFIER/g" template.xml > output.xml
```

| Tool | When to use |
|------|-------------|
| `sed` | Simple cases, 2-3 variables, values have no special chars |
| `envsubst` | Complex templates, many variables, or values with regex metacharacters. Requires `brew install gettext` (macOS) or `apt-get install gettext-base` (CI). Uses `${VAR}` syntax. |
| `perl -pe` | When `sed` escaping becomes painful |

Upgrade to `envsubst` if templates grow complex or substitution values contain `/`, `&`, or other sed metacharacters.

## Aligned Operators and Symbols

I prefer code to be aligned like this:

```cpp
thruMuteButton.onClick = [this]() { audioProcessor.getLooperEngine()->onThruMuteButtonPressed(); };
recordButton.onClick   = [this]() { audioProcessor.getLooperEngine()->onRecordButtonPressed(); };
playButton.onClick     = [this]() { audioProcessor.getLooperEngine()->onPlayButtonPressed(); };
onceButton.onClick     = [this]() { audioProcessor.getLooperEngine()->onOnceButtonPressed(); };
reverseButton.onClick  = [this]() { audioProcessor.getLooperEngine()->onReverseButtonPressed(); };
```

Notice how the `=` signs are vertically aligned. This makes it easier to scan and compare similar lines of code.

Incorrect:

```cpp
thruMuteButton.onClick = [this]() { audioProcessor.getLooperEngine()->onThruMuteButtonPressed(); };
recordButton.onClick = [this]() { audioProcessor.getLooperEngine()->onRecordButtonPressed(); };
playButton.onClick = [this]() { audioProcessor.getLooperEngine()->onPlayButtonPressed(); };
onceButton.onClick = [this]() { audioProcessor.getLooperEngine()->onOnceButtonPressed(); };
reverseButton.onClick = [this]() { audioProcessor.getLooperEngine()->onReverseButtonPressed(); };
```
