# Makes the Windows installer from build_x64. The version comes from frontend/CMakeLists.txt.
# usage: package-windows.ps1 -Scanner <castcloak-scan.exe> -Iscc <ISCC.exe of Inno Setup 6.6 or later>
param([Parameter(Mandatory)][string]$Scanner, [Parameter(Mandatory)][string]$Iscc)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
if (git -C $root status --porcelain) { throw 'commit first: README.txt names the commit the binary was built from' }
$cmake = Get-Content "$root\frontend\CMakeLists.txt" -Raw
$version = [regex]::Match($cmake, 'set\(CASTCLOAK_VERSION "(.+?)"\)').Groups[1].Value
$build = [regex]::Match($cmake, 'set\(CASTCLOAK_BUILD (\d+)\)').Groups[1].Value
$out = "$root\release\Castcloak-$version-windows-x64"
if (Test-Path $out) { throw "$out already exists" }
cmake --install "$root\build_x64" --config RelWithDebInfo --prefix $out | Out-Null
if ($LASTEXITCODE) { throw 'install failed' }
$exe = "$out\bin\64bit\obs64.exe"
if ((Get-Item $exe).VersionInfo.ProductVersion -ne $version) { throw 'build_x64 holds another version: build again' }
Get-ChildItem $out -Recurse -Include *.pdb, *.lib | Remove-Item
# Without the scanner the app only ever shows the protection screen.
Copy-Item $Scanner "$out\bin\64bit\castcloak-scan.exe"
Copy-Item "$root\COPYING" "$out\LICENSE.txt"
$commit = git -C $root rev-parse HEAD
"Castcloak $version`r`nBased on OBS Studio, GNU GPL version 2 or later. Not affiliated with the OBS Project.`r`nSource: https://github.com/Castcloak/castcloak/tree/$commit" | Set-Content "$out\README.txt" -Encoding utf8
$private = Get-ChildItem $out -Recurse -Include service.json, simulcast.json, user.ini, global.ini
if ($private) { throw "settings found in the package: $private" }
# Some programs carry the path of the source folder, which names the Windows account. Same length, so offsets stay valid.
$latin = [Text.Encoding]::GetEncoding(28591)
$filler = 'C:\src\'.PadRight($root.Length, '_')
$folder = [regex]::Escape($root) -replace '\\\\', '[\\/]'
foreach ($file in Get-ChildItem $out -Recurse -Include *.exe, *.dll, *.pyd) {
	$text = $latin.GetString([IO.File]::ReadAllBytes($file))
	$clean = [regex]::Replace($text, $folder, $filler, 'IgnoreCase')
	if ($clean -match "Users[\\/]$([regex]::Escape($env:USERNAME))") { throw "$file still names the Windows account" }
	if ($clean -cne $text) { [IO.File]::WriteAllBytes($file, $latin.GetBytes($clean)); "cleaned $($file.Name)" }
}
# The runtime must not be older than the compiler, whose version the linker writes into the program.
$bytes = [IO.File]::ReadAllBytes($exe)
$runtime = $bytes[[BitConverter]::ToInt32($bytes, 0x3c) + 27]
& $Iscc /Qp "/DVersion=$version" "/DBuild=$build" "/DRuntimeMinor=$runtime" "/DSource=$out" "/DOutput=$root\release" "$PSScriptRoot\castcloak.iss"
if ($LASTEXITCODE) { throw 'installer failed' }
$setup = Get-Item "$out-setup.exe"
"{0}  {1:N0} MB  {2}" -f $setup.Name, ($setup.Length / 1MB), (Get-FileHash $setup).Hash
