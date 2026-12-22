# Run from an interactive Windows desktop with two real launcher builds.
# Build using RELIFT_LAUNCHER_VERSION=1.2.5 and 1.2.6 respectively.
# powershell -NoProfile -File tests\restart.ps1 C:\builds\v5.exe C:\builds\v6.exe
# Add -AssetOnly to check the pair without staging or launching either build.
param([Parameter(Mandatory)] [string]$Before, [Parameter(Mandatory)] [string]$After,
      [switch]$AssetOnly)
$ErrorActionPreference='Stop'

# The updater uses the running launcher's target, not the architecture of
# PowerShell or Windows (an x64 launcher can run on ARM64 Windows).
function Get-LauncherAsset([string]$Path) {
    $file = Get-Item -LiteralPath $Path
    $reader = [IO.BinaryReader]::new($file.OpenRead())
    try {
        if ($reader.ReadUInt16() -ne 0x5a4d) { throw "Missing MZ header: $Path" }
        $reader.BaseStream.Position = 0x3c
        $offset = $reader.ReadUInt32()
        $reader.BaseStream.Position = $offset
        if ($offset -lt 64 -or $reader.ReadUInt32() -ne 0x4550) { throw "Invalid PE header: $Path" }
        $machine = $reader.ReadUInt16()
        if ($machine -eq 0x8664) { return 'relift-launcher-windows-x64.exe' }
        if ($machine -eq 0xaa64) { return 'relift-launcher-windows-arm64.exe' }
        throw "Unsupported launcher machine $machine in $Path"
    } finally {
        $reader.Dispose()
    }
}

$asset = Get-LauncherAsset $Before
if ($asset -ne (Get-LauncherAsset $After)) { throw 'Launcher architectures must match' }
if ($AssetOnly) { return $asset }

$work=Join-Path $env:TEMP ('launcher-test-' + [guid]::NewGuid())
New-Item -Type Directory $work | Out-Null
Copy-Item -LiteralPath $Before -Destination "$work\v5.exe"
Copy-Item -LiteralPath $After -Destination "$work\v6.exe"
Push-Location $work
try {
    $env:APPDATA=$pwd.Path
    $env:LOCALAPPDATA=$pwd.Path
    $env:TEMP=$pwd.Path
    $env:TMP=$pwd.Path
    $root='relift\fixture-updates'

    New-Item -Force -ItemType Directory "$root\staged" | Out-Null
    Copy-Item v6.exe "$root\staged\$asset" -Force
    Copy-Item v5.exe launcher.exe -Force
    $hash=(Get-FileHash v6.exe).Hash.ToLower()
    $offer=@{version='1.2.6'; note=''; hash=$hash; size=(Get-Item v6.exe).Length; url=$asset}
    [IO.File]::WriteAllText("$pwd\$root\preferences.json",(@{manual=$true;skipped=$null;later=$offer}|ConvertTo-Json))
    [IO.File]::WriteAllText("$pwd\releases.json",'[]')
    $old=Start-Process .\launcher.exe -ArgumentList '--components-index releases.json --size 960x640' -PassThru -RedirectStandardError "$pwd\stderr.log"
    $null=$old.Handle
    Write-Output "initial PID=$($old.Id) expected=$hash"
    if (!$old.WaitForExit(90000)){throw 'parent launcher stayed open'}
    Write-Output "initial exit=$($old.ExitCode)"
    $child=Get-CimInstance Win32_Process -Filter "ParentProcessId=$($old.Id) AND Name='launcher.exe'"
    if (!$child -or $child.ExecutablePath -ne "$pwd\launcher.exe"){throw 'missing child'}
    $p=Get-Process -Id $child.ProcessId
    Write-Output "child PID=$($p.Id) path=$($p.Path) window=$($p.MainWindowHandle) title=$($p.MainWindowTitle)"
    $actual=(Get-FileHash launcher.exe).Hash.ToLower()
    Write-Output "installed=$actual"
    if ($actual -ne $hash -or !$p.MainWindowHandle -or $p.HasExited -or $old.ExitCode -ne 0){throw 'restart failed'}
    $limit=[DateTime]::UtcNow.AddSeconds(10)
    while ((Get-ChildItem -Force .relift-update-*) -and [DateTime]::UtcNow -lt $limit) {
        Start-Sleep -Milliseconds 100
    }
    if (Get-ChildItem -Force .relift-update-*) { throw 'old executable left behind' }
    Write-Output 'PASS'
} finally {
    Pop-Location
    Get-Process -Name launcher -ErrorAction SilentlyContinue | Where-Object {
        $_.Path -eq "$work\launcher.exe"
    } | ForEach-Object {
        $_.Kill()
        $_.WaitForExit()
    }
    Remove-Item -LiteralPath $work -Recurse -Force
}
