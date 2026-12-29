<#
Builds the program, the DLL and the MSI for each processor type into the "out" folder.

  .\build.ps1                                 unsigned test build
  .\build.ps1 -CertThumbprint <thumbprint>    signed with a certificate from
                                              your Windows certificate store
  .\build.ps1 -Step Package                   only the MSIs, from the program and
                                              the DLL already in "out"
#>
param(
    [string]$Version = '1.0.0',
    [string]$Manufacturer = 'Hijri Calendar',
    [string[]]$Architectures = @('arm64', 'x64'),
    [string]$CertThumbprint,
    [string]$TimestampUrl = 'http://timestamp.digicert.com',
    [ValidateSet('All', 'Package')][string]$Step = 'All',
    [string]$Clang = "$env:ProgramFiles\Windhawk\Compiler\bin\clang++.exe",
    [string]$SdkBin
)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$out = "$root\out"
$dll = "HijriCalendar.$Version.dll"
if (-not $SdkBin) {
    # The newest Windows SDK, with the tools for this PC's processor.
    $hostArch = if ($env:PROCESSOR_ARCHITECTURE -eq 'ARM64') { 'arm64' } else { 'x64' }
    $SdkBin = Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\bin\10.*\$hostArch\rc.exe" |
        Sort-Object { [version]$_.Directory.Parent.Name } | Select-Object -Last 1 | ForEach-Object DirectoryName
    if (-not $SdkBin) { throw 'The Windows SDK was not found' }
}
New-Item -ItemType Directory -Force $out | Out-Null
Get-ChildItem $out -File | Remove-Item -Force

if ($Step -eq 'All') {
# Version information shown in the files' properties.
$numbers = ($Version -replace '\.', ',') + ',0'
@"
1 VERSIONINFO
FILEVERSION $numbers
PRODUCTVERSION $numbers
BEGIN
  BLOCK "StringFileInfo"
  BEGIN
    BLOCK "040904b0"
    BEGIN
      VALUE "CompanyName", "$Manufacturer"
      VALUE "FileDescription", "Hijri Calendar"
      VALUE "FileVersion", "$Version"
      VALUE "ProductName", "Hijri Calendar"
      VALUE "ProductVersion", "$Version"
    END
  END
  BLOCK "VarFileInfo"
  BEGIN
    VALUE "Translation", 0x409, 1200
  END
END
"@ | Out-File "$out\version.rc" -Encoding ascii
$rc = "$SdkBin\rc.exe"
& $rc /nologo /fo "$out\version.res" "$out\version.rc"
if ($LASTEXITCODE) { throw 'Compiling the version information failed' }

$flags = '-std=c++23', '-O2', '-Wall', '-DUNICODE', '-D_UNICODE', '-DWINVER=0x0A00',
    '-D_WIN32_WINNT=0x0A00', '-DNTDDI_VERSION=0x0A000008', "-DAPP_VERSION=L\`"$Version\`"",
    '-static', '-s', '-Wl,--high-entropy-va'
# The C++/WinRT headers, for compilers that don't come with them (Windhawk's does).
$winrt = Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\Include\10.*\cppwinrt" -Directory |
    Sort-Object { [version]$_.Parent.Name } | Select-Object -Last 1 | ForEach-Object FullName
if ($winrt) { $flags += '-idirafter', $winrt }
$targets = @{ arm64 = 'aarch64-w64-mingw32'; x64 = 'x86_64-w64-mingw32' }
Push-Location $root
try {
    foreach ($arch in $Architectures) {
        New-Item -ItemType Directory -Force "$out\$arch" | Out-Null
        Get-ChildItem "$out\$arch" -File | Remove-Item -Force
        & $Clang @flags -target $targets[$arch] -shared -Isrc/shim src/payload.cpp out/version.res -o "out/$arch/$dll" -lole32 -loleaut32 -lruntimeobject
        if ($LASTEXITCODE) { throw "Compiling the $arch DLL failed" }
        & $Clang @flags -target $targets[$arch] -municode -mwindows src/loader.cpp out/version.res -o "out/$arch/HijriCalendar.exe" -ldbghelp -lurlmon -ladvapi32
        if ($LASTEXITCODE) { throw "Compiling the $arch program failed" }
    }
} finally { Pop-Location }
Remove-Item "$out\version.rc", "$out\version.res"
}

function Add-Signature([string[]]$Files) {
    if (-not $CertThumbprint) { return }
    & "$SdkBin\signtool.exe" sign /sha1 $CertThumbprint /fd SHA256 /tr $TimestampUrl /td SHA256 /d 'Hijri Calendar' @Files
    if ($LASTEXITCODE) { throw 'Signing failed' }
}

foreach ($arch in $Architectures) {
    # The files must be signed before they go into the MSI.
    Add-Signature "$out\$arch\HijriCalendar.exe", "$out\$arch\$dll"
    $msi = "$out\HijriCalendar-$Version-$arch.msi"
    & "$root\build-msi.ps1" -Folder "$out\$arch" -Dll $dll -Version $Version -Manufacturer $Manufacturer -Architecture $arch -Output $msi
    Add-Signature $msi
}
Get-ChildItem $out -File -Recurse | Select-Object @{ n = 'File'; e = { $_.FullName.Substring($out.Length + 1) } }, Length
