# Building release packages

Use the version in the root `CMakeLists.txt` for the package names and the GitHub tag (`v<version>`). Build
against the published pins with `-DDD_SIBLINGS=OFF`, and run the headless gate before packaging.

On Windows, with Visual Studio and NSIS installed:

```powershell
. .\dd.ps1 env
cmake --preset release -DDD_SIBLINGS=OFF
cmake --build --preset release
ctest --preset release -L headless --no-tests=error
cpack --config build\release\CPackConfig.cmake -G NSIS
```

Sign `exe\rethinkify-64.exe` before `cpack` packs it, and the setup `cpack` writes, with the Certum code-signing
certificate and a timestamp. The setup's icon, the robot on its welcome and finish pages and the one in its pages'
header are drawn by `tools/generate_icon.py` (`packaging/installer-*.bmp`).

On Debian amd64, with the Linux build dependencies, `dpkg-dev`, and `file`:

```sh
cmake --preset linux-release -DDD_SIBLINGS=OFF
cmake --build --preset linux-release
ctest --preset linux-release -L headless --no-tests=error
cpack --config build/linux-release/CPackConfig.cmake -G DEB
```

Publish the verified Windows setup and `rethinkify_<version>_amd64.deb` on the same release, then run
rethinkify-site's `tools\sync-releases.ps1` and deploy it, so rethinkify.com's downloads lead to them. The app checks
GitHub for a newer stable release at desktop startup; the title-bar lightbulb opens the downloads.
Agent sessions do not check automatically. Use **Help > Check for Updates** to run a manual check.

Crash reports are sent automatically while **Help > Send Crash Reports** is on, as it is unless the user turns it
off. A crash leaves a report in the data folder - with a minidump on Windows - that the next desktop start sends to
diffractor.com as `Rethinkify CRASH report`, with the crashed run's log, in an uncompressed zip that leaves the
minidump out past 10 MB. Turning the command off removes them unsent. The self-test and an agent session without
`network` report nothing (libdesktop's `platform/crash_send.h`). No local code files are ever uploaded;
[rethinkify.com/legal](https://rethinkify.com/legal) says what a report holds, and must change with it.
