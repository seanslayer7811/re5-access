# Installs RE5 Access into the game folder. Backs up any file it would replace.
# Run with -Uninstall to remove it again.
param([switch]$Uninstall, [string]$GameDir = "C:\Program Files (x86)\Steam\steamapps\common\Resident Evil 5")
$game = $GameDir
$here = $PSScriptRoot
$files = @{ "dinput8.dll" = "$here\build\dinput8.dll"; "nvdaControllerClient.dll" = "$here\nvda\nvdaControllerClient.dll" }
$backup = "$here\backup-game-files"
New-Item -ItemType Directory -Force $backup | Out-Null
$manifest = "$backup\installed.txt"

if ($Uninstall) {
    foreach ($name in $files.Keys + "re5access.ini") {
        $dst = Join-Path $game $name
        if (Test-Path "$backup\$name.original") { Copy-Item "$backup\$name.original" $dst -Force; "restored $name" }
        elseif (Test-Path $dst) { Remove-Item $dst -Force; "removed $name" }
    }
    Remove-Item (Join-Path $game "*.old.dll") -ErrorAction SilentlyContinue
    return
}
foreach ($name in $files.Keys) {
    $dst = Join-Path $game $name
    $installedBefore = (Test-Path $manifest) -and (Select-String -Path $manifest -SimpleMatch $name -Quiet)
    if ((Test-Path $dst) -and -not $installedBefore -and -not (Test-Path "$backup\$name.original")) {
        Copy-Item $dst "$backup\$name.original"; "backed up original $name"
    }
    $old = [IO.Path]::ChangeExtension($dst, ".old.dll")
    if (Test-Path $old) { Remove-Item $old -ErrorAction SilentlyContinue }
    if ((Test-Path $dst) -and (Get-FileHash $dst).Hash -eq (Get-FileHash $files[$name]).Hash) { "$name already current"; continue }
    # A running game locks the DLL; it can still be renamed, and the new one loads next launch.
    try { Copy-Item $files[$name] $dst -Force -ErrorAction Stop } catch { Rename-Item $dst $old; Copy-Item $files[$name] $dst }
    "installed $name"
    if (-not $installedBefore) { Add-Content $manifest $name }
}
$ini = Join-Path $game "re5access.ini"
if (-not (Test-Path $ini)) {
    Set-Content $ini "[RE5Access]`r`n; Set Enabled=0 to turn the mod off without uninstalling.`r`nEnabled=1`r`n; DumpCode=1 saves an unpacked copy of the game's code to %LOCALAPPDATA%\RE5 Access.`r`nDumpCode=0" -Encoding ascii
    "created re5access.ini"
} elseif (Select-String -Path $ini -Pattern '^DumpCode=1' -Quiet) {
    # 0.1 turned the code dump on; it's done, so it's turned off again.
    (Get-Content $ini) -replace '^DumpCode=1', 'DumpCode=0' -replace "^; Saves an unpacked.*", "; DumpCode=1 saves an unpacked copy of the game's code to %LOCALAPPDATA%\RE5 Access." | Set-Content $ini -Encoding ascii
    "turned off the code dump in re5access.ini"
}
