# Deployment

How a release of Rethinkify is built and published, how the builds before it find it, and what the crash path sends.
The build commands are dd's ([build.md](../../dd/docs/build.md#the-wrappers)); this document holds what is
Rethinkify's own.

## Building the packages

The version is the root `CMakeLists.txt`'s `project(rethinkify LANGUAGES C VERSION ...)`. It names the packages, the
program compares it with GitHub's latest release, and the release's tag is `v<version>`.

A release builds against the pins in `cmake/dd-dependencies.json`, with `-DDD_SIBLINGS=OFF`
([build.md](../../dd/docs/build.md#dependencies)), and passes the headless tests before it is packed. The libdesktop pin
must name a commit with the C API the code includes - `libdesktop/sys/`, `libdesktop/web/` and the other layers'
headers - and is raised first where it does not.

On Windows, with Visual Studio and NSIS:

```powershell
. .\dd.ps1 env
cmake --preset release -DDD_SIBLINGS=OFF
cmake --build --preset release
ctest --preset release -L headless --no-tests=error
cpack --config build\release\CPackConfig.cmake -G NSIS
```

Sign `exe\rethinkify-64.exe` before `cpack` packs it, and then the setup it writes,
`rethinkify-<version>-windows-x64-setup.exe`, each with a timestamp. The setup installs into a `Rethinkify` folder,
with the notices in `Licenses`: the program's licence as `copyright`, libdesktop's, the icon font's, and
`cmake/dd-dependencies.json`.

The robot on the setup - its icon, the whole figure on the welcome and finish pages, and the head in the other pages'
header - is drawn by `tools/generate_icon.py`, which writes `src/res/app.ico`, the other icons and logos in `src/res/`,
and `packaging/installer-header.bmp` and `packaging/installer-welcome.bmp`. The build does not run it: run it after
changing the drawing, and `--check` names each file that differs from the drawing without writing any.

On Debian amd64, with the Linux build dependencies
([libdesktop's README](../../libdesktop/README.md#building-and-testing)), `dpkg-dev` and `file`:

```sh
cmake --preset linux-release -DDD_SIBLINGS=OFF
cmake --build --preset linux-release
ctest --preset linux-release -L headless --no-tests=error
cpack --config build/linux-release/CPackConfig.cmake -G DEB
```

The package is `rethinkify_<version>_amd64.deb`, in section `devel`, its dependencies found by `dpkg-shlibdeps` and its
files stripped. It installs the program into `/usr/bin`, `packaging/rethinkify.desktop` into `/usr/share/applications`,
`src/res/logo.svg` as the scalable `rethinkify.svg` icon, and the same notices with SDL's into
`/usr/share/doc/rethinkify`.

Stage the package on a Linux file system with Unix permissions: under WSL, give `cpack -B` a folder on that file
system, not one under `/mnt/c`. Check the payload's modes with `dpkg-deb -c` before publishing.

## Publishing

1. Attach the signed Windows setup, the `.deb` and their checksums to one GitHub release, tagged `v<version>` to match
   `CMakeLists.txt`.
2. Publish it as a stable release - the program takes a draft or a prerelease for no release - and mark it latest only
   once the assets are attached.
3. Run the rethinkify-site repository's `tools\sync-releases.ps1`, which writes the release the site's downloads read,
   and deploy the site.
4. Confirm that the [latest release API](https://api.github.com/repos/ZacWalk/rethinkify/releases/latest) returns the
   new tag and assets, then check for updates from an older desktop build.

## Updates

The program asks GitHub's latest-release API for the newest stable release and never downloads or installs one:

- **A desktop start** checks on a worker (`RT_JOB_UPDATES`). An agent's session, a `-tool:` call, the self-test and
  the console modes do not check. It asks once a day: an answer is kept in `Help/LastUpdateCheck`, the day and any
  newer version found, and a later start that day shows that version again without asking. A check that failed is not
  kept, so the next start asks.
- The tag is read without its leading `v` and compared with the compiled version; only a strictly newer one counts.
  The title bar's lightbulb and **Help > Open Update Downloads** then show, and both open the latest release's page in
  the browser.
- **Help > Check for Updates** asks again and reports the outcome in a question: the new version, with Download and
  Later; that no newer release is available; or the error. It asks whatever the day. GitHub limits the requests of a
  network that has not signed in (403 or 429), and the message then says to try later. A failed check at the start is
  only logged.
- The fetch, as each registry check's, gives up on an answer over 64 MB or a transfer longer than two minutes, and
  closing the program cancels it.

## Crash reports

The desktop program enables libdesktop's crash reporter. It writes to the application data folder. Logs stay local
and record delivery outcomes. The site's `diffractor` form field carries the release of Rethinkify that crashed.

- **The run's text.** Early in `rt_start`, the program gives the platform the text a report carries: the release,
  whether the run's reports may be sent, the system with its word size and build configuration, and an id that is the
  CRC-32C of the user's name. The self-test, and an agent's session without the `network` tier, say theirs may not.
- **Sending.** A desktop start that is not an agent's sends, on a job of its own (`RT_JOB_CRASH`), the reports earlier
  runs left in the data folder, to diffractor.com as `Rethinkify CRASH report`
  ([libdesktop's crash sending](../../libdesktop/docs/web.md#crash-sending); a report's contents are
  [sys's crash capture](../../libdesktop/docs/sys.md#crash-capture)).
- **The user's choice.** **Help > Send Crash Reports** (`Help/SendCrashReports`, on by default), saved the moment it
  changes so that a crash before the window closes still honours it: with it off, the next desktop start removes the
  reports unsent. A report whose run said it may not be sent is removed by any start, and one
  that cannot be sent for want of a network is kept for the next.
- **Closing** cancels a send under way, and its reports are kept for the next start.

## Where this lives

- `CMakeLists.txt`: the version, the output name and the tests' labels; `CMakePresets.json`: the presets.
- `cmake/Packaging.cmake`: the NSIS setup and the Debian package; `packaging/`: the installer's art, the desktop entry
  and the icon font's licence.
- `tools/generate_icon.py` and `tools/iconlib.py`: the robot, the icons and the installer's art.
- `src/rt_updates.c`: the release check (`rt_updates_startup`, `rt_updates_check_now`) and the crash sending
  (`rt_crash_start`, `rt_crash_send_in`, `rt_crash_send_pending`); `tests/updates_tests.c` tests the check, a send
  with no report and the send's job.
- `src/rt_main.c`: `rt_start` and the run's crash text (`set_crash_text`); `src/main.c`: the `pf_config`.
- `src/rt_settings.c`: `Help/SendCrashReports` and `Help/LastUpdateCheck`; `src/rt_cmd.c`: the Help commands.
