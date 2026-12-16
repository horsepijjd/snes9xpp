<#
.SYNOPSIS
Builds the bundled wolfSSL (third_party/wolfssl) as a static library for the Win32 Snes9x++ build.

.DESCRIPTION
Uses CMake 3.16+ and Visual Studio NMake. The library goes to
build\wolfssl\<Platform>\<Configuration>\wolfssl.lib and its generated options header to
build\wolfssl\<Platform>\<Configuration>\include\wolfssl\options.h, which win32\snes9xw.vcxproj uses.
Release uses the static release C runtime (/MT) and Debug the static debug runtime (/MTd),
matching snes9xw.vcxproj. The library targets Windows XP (_WIN32_WINNT=0x0501) and uses
the C implementations of the ciphers (no assembly, no AES-NI).

.EXAMPLE
.\scripts\build-wolfssl.ps1 -Platform x64
.\scripts\build-wolfssl.ps1 -Platform Win32 -Configuration Debug
#>
param(
    [ValidateSet('x64', 'Win32')]
    [string]$Platform = 'x64',
    [ValidateSet('Release', 'Debug')]
    [string]$Configuration = 'Release',
    # Visual Studio 2017 installation directory. Found with vswhere when omitted.
    [string]$VisualStudio = ''
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$source = Join-Path $root 'third_party\wolfssl'
if (!(Test-Path -LiteralPath (Join-Path $source 'CMakeLists.txt'))) {
    throw 'third_party\wolfssl is empty. Run: git submodule update --init third_party/wolfssl'
}

if (!$VisualStudio) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path -LiteralPath $vswhere) {
        $VisualStudio = & $vswhere -version '[15.0,)' -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
    }
    if (!$VisualStudio) { $VisualStudio = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\2017\Professional' }
}
$vcvars = Join-Path $VisualStudio 'VC\Auxiliary\Build\vcvarsall.bat'
$cmake = Join-Path $VisualStudio 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
$local = Join-Path $root 'build\tools\cmake\data\bin\cmake.exe'
if (Test-Path -LiteralPath $local) { $cmake = $local }
elseif (Get-Command cmake.exe -ErrorAction SilentlyContinue) { $cmake = (Get-Command cmake.exe).Source }
foreach ($tool in $vcvars, $cmake) {
    if (!(Test-Path -LiteralPath $tool)) { throw "Visual Studio 2017 tool not found: $tool" }
}

$output = Join-Path $root "build\wolfssl\$Platform\$Configuration"
$work = Join-Path $output 'cmake'

New-Item -ItemType Directory -Force -Path $work | Out-Null

$arch = if ($Platform -eq 'x64') { 'x64' } else { 'x86' }
$runtime = if ($Configuration -eq 'Debug') { 'MultiThreadedDebug' } else { 'MultiThreaded' }
$buildType = if ($Configuration -eq 'Debug') { 'Debug' } else { 'Release' }
$cflags = '/D_WIN32_WINNT=0x0501 /DWINVER=0x0501'
if ($Platform -eq 'Win32') {
    # wolfSSL marks unaligned loads with MSVC's __unaligned, which x86 ignores but reports as error C4235.
    $cflags += ' /arch:IA32 /wd4235'
}

$options = @(
    '-G', '"NMake Makefiles"',
    "-DCMAKE_BUILD_TYPE=$buildType",
    '-DCMAKE_POLICY_DEFAULT_CMP0091=NEW',
    "-DCMAKE_MSVC_RUNTIME_LIBRARY=$runtime",
    "`"-DCMAKE_C_FLAGS=$cflags`"",
    '-DBUILD_SHARED_LIBS=OFF',
    '-DWOLFSSL_INSTALL=no', '-DWOLFSSL_EXAMPLES=no', '-DWOLFSSL_CRYPT_TESTS=no',
    '-DWOLFSSL_ASM=no', '-DWOLFSSL_X86_64_BUILD_ASM=no',
    '-DWOLFSSL_TLS13=yes', '-DWOLFSSL_DTLS=yes', '-DWOLFSSL_DTLS13=yes', '-DWOLFSSL_DTLS_MTU=yes',
    '-DWOLFSSL_TLSV12=no', '-DWOLFSSL_OLD_TLS=no', '-DWOLFSSL_SSLV3=no', '-DWOLFSSL_TLSV10=no',
    '-DWOLFSSL_CURVE25519=yes', '-DWOLFSSL_MLKEM=yes', '-DWOLFSSL_PQC_HYBRIDS=yes',
    '-DWOLFSSL_AESCBC=no', '-DWOLFSSL_ARC4=no', '-DWOLFSSL_DES3=no', '-DWOLFSSL_DSA=no',
    '-DWOLFSSL_AESGCM=yes', '-DWOLFSSL_SHA384=yes', '-DWOLFSSL_CHACHA=yes', '-DWOLFSSL_POLY1305=yes',
    '-DWOLFSSL_KEYGEN=yes', '-DWOLFSSL_CERTGEN=yes', '-DWOLFSSL_OPENSSLEXTRA=yes',
    '-DWOLFSSL_SESSION_TICKET=yes', '-DWOLFSSL_SNI=yes', '-DWOLFSSL_IP_ALT_NAME=yes',
    '-DWOLFSSL_SYS_CA_CERTS=yes',
    # Session ticket nonces of any length: rustls (ZBattle II's TLS listener) sends 32-byte nonces,
    # which the default 8-byte buffer rejects (INVALID_PARAMETER after the handshake).
    '-DWOLFSSL_TICKET_NONCE_MALLOC=yes'
)

$script = Join-Path $work 'build.cmd'
@(
    '@echo off',
    "call `"$vcvars`" $arch >nul || exit /b 1",
    "`"$cmake`" -S `"$source`" -B `"$work`" $($options -join ' ') || exit /b 1",
    "`"$cmake`" --build `"$work`" --target wolfssl || exit /b 1"
) | Set-Content -LiteralPath $script -Encoding ASCII

& cmd.exe /d /c "`"$script`" 2>&1"
if ($LASTEXITCODE -ne 0) { throw "wolfSSL build failed ($Platform $Configuration)." }

$library = Get-ChildItem -LiteralPath $work -Recurse -Filter 'wolfssl.lib' | Select-Object -First 1
$optionsHeader = Join-Path $work 'wolfssl\options.h'
if (!$library -or !(Test-Path -LiteralPath $optionsHeader)) { throw 'The wolfSSL build did not produce wolfssl.lib and wolfssl\options.h.' }
$include = Join-Path $output 'include\wolfssl'
New-Item -ItemType Directory -Force -Path $include | Out-Null
Copy-Item -LiteralPath $library.FullName -Destination (Join-Path $output 'wolfssl.lib') -Force
Copy-Item -LiteralPath $optionsHeader -Destination (Join-Path $include 'options.h') -Force
Write-Host "wolfSSL $Platform $Configuration -> $output"
