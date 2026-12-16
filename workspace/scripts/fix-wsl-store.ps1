# Repair the CBS component-store corruption that blocks WSL installation.
#
# Symptom (measured on this machine, Win11 build 26300, 2026-10-21):
#   Store corruption, manifest missing for package:
#     UserExperience-Recall-Package~31bf3856ad364e35~amd64~~10.0.26100.9549
#   [HRESULT = 0x800f0831 - CBS_E_STORE_CORRUPTION]
#   -> Microsoft-Windows-Foundation-Package cannot be resolved -> DISM reports
#      "feature name VirtualMachinePlatform is unknown" for every feature.
#
# This is NOT a BIOS virtualization problem (VirtualizationFirmwareEnabled = True here).
#
# Run from an elevated PowerShell:
#   powershell -ExecutionPolicy Bypass -File "C:\Users\L1872\Desktop\nuwa ios\scripts\fix-wsl-store.ps1"
#
# Takes 20-40 minutes, mostly in RestoreHealth (downloads repair payloads from Windows Update).
# NOTE: this file is deliberately ASCII-only; PowerShell 5.1 reads .ps1 as ANSI (GBK) and
#       non-ASCII bytes would corrupt string literals and break parsing.

#Requires -RunAsAdministrator

$ErrorActionPreference = 'Continue'
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$log = Join-Path $env:USERPROFILE ("wsl-repair-{0}.log" -f $stamp)

function Say {
    param([string]$Message)
    $line = "[{0}] {1}" -f (Get-Date -Format 'HH:mm:ss'), $Message
    Write-Host $line
    Add-Content -Path $log -Value $line -Encoding UTF8
}

function Invoke-Tool {
    param([string]$Exe, [string[]]$Arguments)
    Say ("run: {0} {1}" -f $Exe, ($Arguments -join ' '))
    $output = & $Exe @Arguments 2>&1
    $code = $LASTEXITCODE
    # Write-Host keeps the function's return value equal to the exit code alone;
    # piping the tool output out of here would make callers receive an array.
    foreach ($line in $output) {
        Write-Host $line
        Add-Content -Path $log -Value $line -Encoding UTF8
    }
    Say ("exit code: {0}" -f $code)
    return $code
}

Say ("log: {0}" -f $log)
$os = Get-CimInstance Win32_OperatingSystem
Say ("OS: {0} build {1}" -f $os.Caption, $os.BuildNumber)

# ---- Step 0: can DISM still enumerate features at all? ----
Say "== step 0: enumerate features =="
$features = & dism.exe /online /get-features /format:table 2>&1
$features | Out-File -FilePath $log -Append -Encoding UTF8
if ($features -match 'VirtualMachinePlatform') {
    Say "VirtualMachinePlatform is listed; the store is damaged but enumerable."
} else {
    Say "VirtualMachinePlatform is missing from the list; store damage is severe."
    Say "RestoreHealth must succeed, otherwise use the ISO source path below."
}

# ---- Step 1: sfc ----
Say "== step 1: sfc /scannow (5-10 min) =="
Invoke-Tool 'sfc.exe' @('/scannow') | Out-Null

# ---- Step 2: DISM scan + repair ----
Say "== step 2: DISM ScanHealth =="
Invoke-Tool 'dism.exe' @('/Online', '/Cleanup-Image', '/ScanHealth') | Out-Null

Say "== step 3: DISM RestoreHealth (slowest, needs network) =="
$rc = Invoke-Tool 'dism.exe' @('/Online', '/Cleanup-Image', '/RestoreHealth')
if ($rc -ne 0) {
    Say ("RestoreHealth returned {0}." -f $rc)
    Say "If it reported 0x800f081f (source not found), mount an ISO of the SAME build and run:"
    Say '  dism /online /enable-feature /featurename:VirtualMachinePlatform /all /source:WIM:E:\sources\install.wim:1 /LimitAccess'
    Say "  (replace E: with the mounted drive; this machine is build 26300, an Insider build)"
}

# ---- Step 4: enable the two required components ----
Say "== step 4: enable VirtualMachinePlatform and the WSL component =="
$r1 = Invoke-Tool 'dism.exe' @('/online', '/enable-feature', '/featurename:VirtualMachinePlatform', '/all', '/norestart')
$r2 = Invoke-Tool 'dism.exe' @('/online', '/enable-feature', '/featurename:Microsoft-Windows-Subsystem-Linux', '/all', '/norestart')

$ok1 = ($r1 -eq 0) -or ($r1 -eq 3010)
$ok2 = ($r2 -eq 0) -or ($r2 -eq 3010)

if ($ok1 -and $ok2) {
    Say "Both components enabled. Reboot, then in an elevated PowerShell run:"
    Say '  wsl --update'
    Say '  wsl --install -d Ubuntu-24.04'
} else {
    Say ("Components still failed (DISM returned {0} / {1}). Two options:" -f $r1, $r2)
    Say '  A) retry with an ISO source of the same build (dism /source:WIM:... command above)'
    Say '  B) skip local WSL and build in GitHub Actions instead'
}

Say ("done. log: {0}" -f $log)
