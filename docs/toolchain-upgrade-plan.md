# Toolchain upgrade plan

Status: **deferred** until the next screen-off ride has been measured on
`0.2.0`. The current build is validated; the ride is the experiment, and the
toolchain should not change underneath it.

## Why upgrade at all

The current stack is a coherent, supported matrix:

```
AGP 8.13.0  <->  Gradle 8.13  <->  JDK 17  <->  Kotlin 2.0.21
```

It is not broken. The Android Studio "Unresolved reference: switchAudio" error
was not an old-version bug: Studio's bundled JBR 25 ran Gradle 8.13, which
supports at most Java 23, so the Gradle sync failed and the view-binding class
was never regenerated. Pinning the Gradle JDK to 17 fixed it (`.idea/gradle.xml`,
local only).

Upgrading is still worthwhile because Gradle 9.1+ supports Java 25, so Studio's
default JBR works without a pin, and the IDE/tooling story gets simpler.

## Target stack (December 2026)

| Component | Current | Target | Note |
|---|---|---|---|
| Gradle | 8.13 | **9.9.3** | Java 25 supported since 9.1 |
| AGP | 8.13.0 | **9.5.3** | requires Gradle >= 9.6, JDK 17+, max API 37 |
| Kotlin | 2.0.21 | **2.4.21** | built-in Kotlin; AGP 9.5 is tested on 2.4.x |
| Build JDK | 17 | **25** | Studio's bundled JBR; app bytecode stays 17 |
| compileSdk | 36 | 36 | platform 37 is not installed; not needed yet |
| targetSdk | 36 | **36** | do not raise yet, see below |
| minSdk | 28 | 28 | unchanged |

Kotlin 2.5.0 exists but is days old; take it only after 2.4.21 is proven.

## Do not raise targetSdk to 37 yet

Android 17 adds background-audio hardening. At target 37, background audio
playback requires a foreground service with *while-in-use* capability. The
silent-audio keep-alive is exactly that kind of playback, and after a system
restart the WIU grant may be absent, which could silently disable the
keep-alive. Revisit target 37 only after a ride has proven the current
mechanism, and re-test screen-off behaviour after raising it.

## Steps

1. Branch `toolchain/agp9` so `main` keeps the validated build.
2. `./gradlew wrapper --gradle-version=9.9.3`.
3. AGP `9.5.3` in `gradle/libs.versions.toml`.
4. Built-in Kotlin migration:
   - remove the `org.jetbrains.kotlin.android` plugin alias and its `apply`
     from the root and app build files;
   - remove `kotlinOptions`;
   - pin KGP `2.4.21` (AGP 9.5 defaults to 2.2.10; built-in Kotlin needs
     >= 2.2.10).
5. Set the Gradle JDK to 25 in Studio (or let the bundled JBR be used), then
   sync.
6. `./gradlew :app:assembleDebug`, install, and repeat the screen-off bench
   test: start recording, sleep 75 s, stop, and check the analyzer's
   **Keep-alive** section for a max heartbeat gap under ~10 s.
7. Merge only if the build and the bench test both pass. Otherwise revert the
   branch.

## Then

- Optional: Kotlin 2.5.0, compileSdk 37 (install platform 37 first), and
  AndroidX updates (`core-ktx` 1.13 is old).
- Keep the `targetSdk 37` decision separate from the toolchain upgrade so a
  failure can be attributed to one change.
