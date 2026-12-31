# Makes a zip that runs on a PC without a development setup.
# usage: package-windows.ps1 -Scanner <veilcast-scan.exe> -Version 0.1.0-beta1
param([Parameter(Mandatory)][string]$Scanner, [Parameter(Mandatory)][string]$Version)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
$out = "$root\release\Veilcast-$Version-windows-x64"
if (Test-Path $out) { throw "$out already exists" }
cmake --install "$root\build_x64" --config RelWithDebInfo --prefix $out | Out-Null
if ($LASTEXITCODE) { throw 'install failed' }
Get-ChildItem $out -Recurse -Include *.pdb, *.lib | Remove-Item
# Without the scanner the app only ever shows the protection screen.
Copy-Item $Scanner "$out\bin\64bit\veilcast-scan.exe"
Copy-Item "$root\COPYING" "$out\LICENSE.txt"
$commit = git -C $root rev-parse HEAD
"Veilcast $Version`r`nBased on OBS Studio, GNU GPL version 2 or later. Not affiliated with the OBS Project.`r`nBuilt from commit $commit`r`nStart: bin\64bit\obs64.exe" | Set-Content "$out\README.txt" -Encoding utf8
$private = Get-ChildItem $out -Recurse -Include service.json, simulcast.json, user.ini, global.ini
if ($private) { throw "settings found in the package: $private" }
Push-Location $out; try { & "$env:SystemRoot\System32\tar.exe" -a -c -f "$out.zip" * } finally { Pop-Location }
Get-FileHash "$out.zip" -Algorithm SHA256 | ForEach-Object { "$($_.Hash)  $([IO.Path]::GetFileName($_.Path))" } | Tee-Object "$out.zip.sha256"
"{0:N0} MB" -f ((Get-Item "$out.zip").Length / 1MB)
