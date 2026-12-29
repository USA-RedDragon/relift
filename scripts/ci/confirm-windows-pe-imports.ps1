param(
    [Parameter(Mandatory)][string]$Pairs,
    [Parameter(Mandatory)][string]$Manifest
)

$ErrorActionPreference = 'Stop'
Add-Type -Namespace Relift -Name WindowsExports -MemberDefinition @'
[DllImport("kernel32.dll", CharSet=CharSet.Unicode, ExactSpelling=true)]
public static extern IntPtr LoadLibraryExW(string name, IntPtr file, uint flags);
[DllImport("kernel32.dll", CharSet=CharSet.Ansi, ExactSpelling=true)]
public static extern IntPtr GetProcAddress(IntPtr module, string name);
[DllImport("kernel32.dll", ExactSpelling=true)]
public static extern IntPtr GetProcAddress(IntPtr module, IntPtr ordinal);
'@

$kernel = [Relift.WindowsExports]::LoadLibraryExW('kernel32.dll', [IntPtr]::Zero, 0x800)
if ($kernel -eq [IntPtr]::Zero -or
    [Relift.WindowsExports]::GetProcAddress($kernel, 'ReliftMissingImportControl') -ne [IntPtr]::Zero) {
    throw 'Windows import probe failed its missing-symbol control'
}

$modules = @{}
$verified = [System.Collections.Generic.SortedSet[string]]::new([StringComparer]::Ordinal)
$missing = $false
foreach ($line in Get-Content -LiteralPath $Pairs) {
    if ($line -notmatch '^([a-z0-9_.-]+\.dll) (\S+)$') {
        throw "Invalid PE import pair: $line"
    }
    $dll, $name = $Matches[1].ToLowerInvariant(), $Matches[2]
    if (-not $modules.ContainsKey($dll)) {
        $modules[$dll] = [Relift.WindowsExports]::LoadLibraryExW($dll, [IntPtr]::Zero, 0x800)
    }
    $handle = $modules[$dll]
    $address = [IntPtr]::Zero
    if ($handle -ne [IntPtr]::Zero) {
        if ($name -match '^#([0-9]{1,5})$') {
            $ordinal = [int]$Matches[1]
            if ($ordinal -lt 1 -or $ordinal -gt 65535) { throw "Invalid ordinal: $line" }
            $address = [Relift.WindowsExports]::GetProcAddress($handle, [IntPtr]$ordinal)
        } else {
            $address = [Relift.WindowsExports]::GetProcAddress($handle, $name)
        }
    }
    if ($address -ne [IntPtr]::Zero) {
        [void]$verified.Add("$dll $name")
    } else {
        [Console]::Error.WriteLine("Missing Windows import: $dll $name")
        $missing = $true
    }
}
if ($missing -or $verified.Count -eq 0) { exit 1 }
$os = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion'
$build = "$($os.CurrentMajorVersionNumber).$($os.CurrentMinorVersionNumber).$($os.CurrentBuildNumber).$($os.UBR)"
@("# Windows $build") + @($verified) | Set-Content -LiteralPath $Manifest -Encoding Ascii
Write-Output "Verified $($verified.Count) Windows $build imports"
