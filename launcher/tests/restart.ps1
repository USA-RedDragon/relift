# Run from an interactive Windows desktop with two real launcher builds.
# Build using RELIFT_LAUNCHER_VERSION=1.2.5 and 1.2.6 respectively.
# powershell -NoProfile -File tests\restart.ps1 C:\builds\v5.exe C:\builds\v6.exe
param([Parameter(Mandatory)] [string]$Before, [Parameter(Mandatory)] [string]$After)
$ErrorActionPreference='Stop'
$work=Join-Path $env:TEMP ('launcher-test-' + [guid]::NewGuid())
New-Item -Type Directory $work | Out-Null
Copy-Item $Before "$work\v5.exe"
Copy-Item $After "$work\v6.exe"
Push-Location $work
try {
    $env:APPDATA=$pwd.Path
    $env:LOCALAPPDATA=$pwd.Path
    $env:TEMP=$pwd.Path
    $env:TMP=$pwd.Path
    $root='relift\fixture-updates'
    $asset='relift-launcher-windows-x64.exe'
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
