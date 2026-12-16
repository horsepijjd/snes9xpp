<#
.SYNOPSIS
Registers Snes9x++ as the handler of snes9xpp:// links for the current Windows user.

.DESCRIPTION
ZBattle II's web listing links Snes9x++ waiting games as snes9xpp://host:port (with ?transport=udp
for UDP games). Opening a link starts Snes9x++ and opens Connect to Server with the address,
port and transport from the link. Press OK to join.
The handler goes to HKCU\Software\Classes\snes9xpp, so no administrator rights are needed. An
existing handler for another program is left alone. Review the key before changing it.
Without -ClientExe the script uses snes9xpp-x64.exe or snes9xpp.exe in its own folder (release ZIP),
then win32\snes9xpp-x64.exe of a source checkout.
Runs in Windows PowerShell 5.1 and PowerShell 7.

.EXAMPLE
.\register-links.ps1
.\register-links.ps1 -ClientExe 'C:\Games\Snes9x++\snes9xpp-x64.exe'
#>
param([string]$ClientExe = '')
$ErrorActionPreference = 'Stop'
if (!$ClientExe) {
	$candidates = @(
		(Join-Path $PSScriptRoot 'snes9xpp-x64.exe'),
		(Join-Path $PSScriptRoot 'snes9xpp.exe'),
		(Join-Path $PSScriptRoot '..\win32\snes9xpp-x64.exe')
	)
	$ClientExe = $candidates | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
	if (!$ClientExe) { throw 'Snes9x++ was not found beside this script. Pass -ClientExe with the path of snes9xpp-x64.exe or snes9xpp.exe.' }
}
$exe = (Resolve-Path -LiteralPath $ClientExe).Path
$key = 'HKCU:\Software\Classes\snes9xpp'
$command = '"' + $exe + '" "%1"'
if (Test-Path -LiteralPath $key) {
	$current = Get-Item -LiteralPath "$key\shell\open\command" -ErrorAction SilentlyContinue
	if (!$current -or $current.GetValue('') -ne $command) {
		throw "An existing Snes9x++ URL handler is registered. Review $key before changing it."
	}
}
New-Item -Path "$key\shell\open\command" -Force | Out-Null
Set-Item -LiteralPath $key -Value 'URL:Snes9x++ netplay'
New-ItemProperty -LiteralPath $key -Name 'URL Protocol' -Value '' -Force | Out-Null
Set-Item -LiteralPath "$key\shell\open\command" -Value $command
"Registered snes9xpp:// with $exe"
