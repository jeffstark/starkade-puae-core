# PUAE for Starkade

The source code of PUAE as used in [Starkade](https://starkade.app), an app for iPhone, iPad and Apple TV. It is
published here to meet the project's license. For PUAE itself, go to the upstream project.

## Upstream

- puae: https://github.com/libretro/libretro-uae.git at d366f77c60e5a5f059f129cc3773d3048306083b

## Changes

The first commit is the upstream source, unmodified. Later commits contain Starkade's changes, made in 2026, along with
the scripts that build it. System ROM files that upstream includes but the build does not use are left out.

## Building

On a Mac with Xcode, CMake and Ninja:

    SKIP_FETCH=1 Cores/build-cores.sh puae

The result is in `Cores/out` (iPhone and iPad) and `Cores/out-tv` (Apple TV).

## License

See `LICENSE.txt`. Starkade's changes are released under the same license as the code they modify. The software comes
without warranty. Starkade is not affiliated with the upstream project or with any console maker.

Questions about this copy: support@starkade.app
