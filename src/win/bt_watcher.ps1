# LIN4CRE Audio Studio — Windows Bluetooth AEP Association Endpoint Watcher.
#
# Uses Windows.Devices.Enumeration.DeviceInformation.CreateWatcher on Bluetooth
# Classic ({e0cbf06c-cd8b-4647-bb8a-263b43f0f974}) and Bluetooth LE
# ({bb7bb05e-5972-42b5-94fc-76eaa7084d49}) Association Endpoints, requesting:
#   System.Devices.Aep.IsConnected
#   System.Devices.Aep.IsPaired
#   System.Devices.Aep.IsPresent
#   System.Devices.Aep.Category
#   System.Devices.Aep.ContainerId
#   System.Devices.Aep.DeviceAddress
#
# Never pairs, connects, disconnects, enables devices, or alters default audio.
param([int]$ParentPid = 0)

$ErrorActionPreference = 'Stop'
try { [Console]::OutputEncoding = New-Object System.Text.UTF8Encoding($false) } catch { }

function Write-Line([string]$s) {
    [Console]::Out.WriteLine($s)
    [Console]::Out.Flush()
}

function Emit-Obj($h) {
    try { Write-Line (ConvertTo-Json -InputObject $h -Compress -Depth 4) }
    catch { Write-Line '{"event":"error","msg":"json"}' }
}

try {
    Add-Type -AssemblyName System.Runtime.WindowsRuntime | Out-Null
    $null = [Windows.Devices.Enumeration.DeviceInformation, Windows.Devices.Enumeration, ContentType = WindowsRuntime]
    $null = [Windows.Devices.Enumeration.DeviceInformationKind, Windows.Devices.Enumeration, ContentType = WindowsRuntime]
} catch {
    Emit-Obj ([ordered]@{ event = 'error'; msg = $_.Exception.Message })
    exit 1
}

$aqs = '(System.Devices.Aep.ProtocolId:="{e0cbf06c-cd8b-4647-bb8a-263b43f0f974}" OR System.Devices.Aep.ProtocolId:="{bb7bb05e-5972-42b5-94fc-76eaa7084d49}")'
$props = [string[]]@(
    'System.Devices.Aep.IsConnected',
    'System.Devices.Aep.IsPaired',
    'System.Devices.Aep.IsPresent',
    'System.Devices.Aep.Category',
    'System.Devices.Aep.ContainerId',
    'System.Devices.Aep.DeviceAddress'
)

$kind = [Windows.Devices.Enumeration.DeviceInformationKind]::AssociationEndpoint
$watcher = [Windows.Devices.Enumeration.DeviceInformation]::CreateWatcher($aqs, $props, $kind)

$snapshot = @{}

function Format-PropVal($val) {
    if ($null -eq $val) { return $null }
    if ($val -is [System.Guid]) { return ('{' + $val.ToString() + '}').ToLowerInvariant() }
    if ($val -is [System.Array]) { return ($val -join ',') }
    return $val
}

function Emit-Device($evName, $id, $name, $propsDict) {
    $obj = [ordered]@{
        event = $evName
        aep_id = [string]$id
    }
    if ($null -ne $name -and [string]$name -ne '') {
        $obj['name'] = [string]$name
    }
    if ($null -ne $propsDict) {
        if ($propsDict.ContainsKey('System.Devices.Aep.IsConnected')) {
            $obj['is_connected'] = [bool]$propsDict['System.Devices.Aep.IsConnected']
        }
        if ($propsDict.ContainsKey('System.Devices.Aep.IsPaired')) {
            $obj['is_paired'] = [bool]$propsDict['System.Devices.Aep.IsPaired']
        }
        if ($propsDict.ContainsKey('System.Devices.Aep.IsPresent')) {
            $obj['is_present'] = [bool]$propsDict['System.Devices.Aep.IsPresent']
        }
        if ($propsDict.ContainsKey('System.Devices.Aep.Category')) {
            $cat = Format-PropVal $propsDict['System.Devices.Aep.Category']
            if ($null -ne $cat) { $obj['category'] = [string]$cat }
        }
        if ($propsDict.ContainsKey('System.Devices.Aep.ContainerId')) {
            $cid = Format-PropVal $propsDict['System.Devices.Aep.ContainerId']
            if ($null -ne $cid) { $obj['container_id'] = [string]$cid }
        }
        if ($propsDict.ContainsKey('System.Devices.Aep.DeviceAddress')) {
            $addr = Format-PropVal $propsDict['System.Devices.Aep.DeviceAddress']
            if ($null -ne $addr) { $obj['address'] = [string]$addr }
        }
    }
    Emit-Obj $obj
}

$null = Register-ObjectEvent -InputObject $watcher -EventName Added -SourceIdentifier 'BtAdded'
$null = Register-ObjectEvent -InputObject $watcher -EventName Updated -SourceIdentifier 'BtUpdated'
$null = Register-ObjectEvent -InputObject $watcher -EventName Removed -SourceIdentifier 'BtRemoved'
$null = Register-ObjectEvent -InputObject $watcher -EventName EnumerationCompleted -SourceIdentifier 'BtDone'
$null = Register-ObjectEvent -InputObject $watcher -EventName Stopped -SourceIdentifier 'BtStopped'

$watcher.Start()
Emit-Obj ([ordered]@{ event = 'watcher_started' })

try {
    while ($true) {
        if ($ParentPid -gt 0) {
            $p = Get-Process -Id $ParentPid -ErrorAction SilentlyContinue
            if ($null -eq $p) { break }
        }
        $ev = Wait-Event -Timeout 1
        if ($null -eq $ev) { continue }
        try {
            switch ($ev.SourceIdentifier) {
                'BtAdded' {
                    $di = $ev.SourceEventArgs
                    $snapshot[$di.Id] = $di.Name
                    Emit-Device 'added' $di.Id $di.Name $di.Properties
                }
                'BtUpdated' {
                    $upd = $ev.SourceEventArgs
                    $nm = if ($snapshot.ContainsKey($upd.Id)) { $snapshot[$upd.Id] } else { $null }
                    Emit-Device 'updated' $upd.Id $nm $upd.Properties
                }
                'BtRemoved' {
                    $rem = $ev.SourceEventArgs
                    $null = $snapshot.Remove($rem.Id)
                    Emit-Obj ([ordered]@{ event = 'removed'; aep_id = [string]$rem.Id })
                }
                'BtDone' {
                    Emit-Obj ([ordered]@{ event = 'enumeration_completed' })
                }
                'BtStopped' {
                    Emit-Obj ([ordered]@{ event = 'watcher_stopped' })
                    break
                }
            }
        } finally {
            Remove-Event -EventIdentifier $ev.EventIdentifier -ErrorAction SilentlyContinue
        }
    }
} finally {
    try { $watcher.Stop() } catch { }
    @('BtAdded', 'BtUpdated', 'BtRemoved', 'BtDone', 'BtStopped') | ForEach-Object {
        Unregister-Event -SourceIdentifier $_ -ErrorAction SilentlyContinue
    }
}
