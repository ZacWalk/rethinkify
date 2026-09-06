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

On Debian amd64, with the Linux build dependencies, `dpkg-dev`, and `file`:

```sh
cmake --preset linux-release -DDD_SIBLINGS=OFF
cmake --build --preset linux-release
ctest --preset linux-release -L headless --no-tests=error
cpack --config build/linux-release/CPackConfig.cmake -G DEB
```

Publish the verified Windows setup and `rethinkify_<version>_amd64.deb` on the same release. The app checks
GitHub for a newer stable release at desktop startup; the title-bar lightbulb opens the downloads.
Agent sessions do not check automatically. Use **Help > Check for Updates** to run a manual check.
