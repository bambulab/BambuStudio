# Build Bambu Studio for Windows on Arm

Use Windows 11 on Arm with Visual Studio 2022 and the Desktop development with C++ workload. Install the MSVC ARM64 and ARM64EC components, a Windows 11 SDK, CMake, Git, Perl and pkg-config. Start an ARM64 Native Tools command prompt, then run PowerShell. Put Perl on PATH. If you use Strawberry Perl, add its perl/bin directory only so CMake does not find the unrelated MinGW libraries in its c directory. Make pkg-config.exe discoverable on PATH.

Run the following from the repository root. Set the platform to ARM64 or ARM64EC and repeat these commands for the other variant. The variants use separate build and install directories.

```powershell
$platform = 'ARM64'
$arch = $platform.ToLowerInvariant()
$depsBuild = "$PWD/deps/build-$arch"
$prefix = "$depsBuild/stage/usr/local"
$pkgConfig = (Get-Command pkg-config.exe -ErrorAction Stop).Source
$mpfr = if ($platform -eq 'ARM64') { 'libmpfr-6.lib' } else { 'libmpfr-4.lib' }

cmake -S deps -B $depsBuild -G 'Visual Studio 17 2022' -A $platform "-DDESTDIR=$depsBuild/stage" -DDEP_DEBUG=OFF
if ($LASTEXITCODE) { throw 'Dependency configuration failed.' }
cmake --build $depsBuild --config Release --parallel
if ($LASTEXITCODE) { throw 'Dependency build failed.' }

cmake -S . -B "build-$arch" -G 'Visual Studio 17 2022' -A $platform `
    "-DCMAKE_PREFIX_PATH=$prefix" "-DPKG_CONFIG_EXECUTABLE=$pkgConfig" `
    "-DGMP_LIBRARY_RELEASE=$prefix/lib/libgmp-10.lib" "-DMPFR_LIBRARIES=$prefix/lib/$mpfr" `
    "-DCMAKE_INSTALL_PREFIX=$PWD/install-$arch" -DBBL_RELEASE_TO_PUBLIC=1 -DBBL_INTERNAL_TESTING=0
if ($LASTEXITCODE) { throw 'Bambu Studio configuration failed.' }
cmake --build "build-$arch" --config Release --target install --parallel
if ($LASTEXITCODE) { throw 'Bambu Studio build failed.' }
```

Open bambu-studio.exe from the resulting install directory.

A native ARM64 process needs an ARM64 networking plug-in. The current Windows ARM download for plug-in 02.09.02.50 contains x64 DLLs. Those DLLs load in ARM64EC on Windows 11 on Arm. Printer authorization still applies, and an unsigned local build may be refused with error -26 when it submits a print.
