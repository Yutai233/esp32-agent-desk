# Windows PowerShell 5.1 worker, started by headset.py. Stdout is a private,
# numeric/enum-only JSONL stream. Device IDs and names never leave this process.
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Runtime.WindowsRuntime
Add-Type -Path $env:BUDDY_HEADSET_NATIVE
$null = [Windows.Devices.Bluetooth.BluetoothDevice, Windows.Devices.Bluetooth, ContentType=WindowsRuntime]
$null = [Windows.Devices.Bluetooth.BluetoothLEDevice, Windows.Devices.Bluetooth, ContentType=WindowsRuntime]
$null = [Windows.Devices.Bluetooth.BluetoothConnectionStatus, Windows.Devices.Bluetooth, ContentType=WindowsRuntime]
$null = [Windows.Devices.Enumeration.DeviceInformation, Windows.Devices.Enumeration, ContentType=WindowsRuntime]
$null = [Windows.Devices.Enumeration.DeviceInformationCollection, Windows.Devices.Enumeration, ContentType=WindowsRuntime]
$null = [Windows.Devices.Enumeration.DeviceInformationKind, Windows.Devices.Enumeration, ContentType=WindowsRuntime]
$asTask = [System.WindowsRuntimeSystemExtensions].GetMethods() | Where-Object {
    $_.Name -eq 'AsTask' -and $_.IsGenericMethod -and $_.GetParameters().Count -eq 1 -and
    $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncOperation`1'
} | Select-Object -First 1
$listTask = $asTask.MakeGenericMethod([Windows.Devices.Enumeration.DeviceInformationCollection])
$itemTask = $asTask.MakeGenericMethod([Windows.Devices.Enumeration.DeviceInformation])
# Windows PowerShell 5.1 exposes the WinRT property map as a bare COM
# object. $map[$key] silently returns null; invoke the projected indexer.
$propertyItem = [Windows.Devices.Enumeration.DeviceInformation].GetProperty('Properties').PropertyType.GetProperty('Item')
$connected = [Windows.Devices.Bluetooth.BluetoothConnectionStatus]::Connected
$selectors = @([Windows.Devices.Bluetooth.BluetoothDevice]::GetDeviceSelectorFromConnectionStatus($connected),
               [Windows.Devices.Bluetooth.BluetoothLEDevice]::GetDeviceSelectorFromConnectionStatus($connected))
$batteryKey = 'System.Devices.BatteryLife'
[string[]]$properties = @('System.Devices.Aep.ContainerId','System.Devices.Aep.DeviceAddress',
                         'System.Devices.Aep.IsConnected','System.Devices.Aep.Category',$batteryKey)
[string[]]$batteryProperties = @($batteryKey)
$name = $env:AGENT_BUDDY_HEADSET_NAME
$clock = [Diagnostics.Stopwatch]::StartNew()

function Emit($kind, $epoch, $value) {
    [Console]::WriteLine((ConvertTo-Json -Compress -InputObject @{ kind=$kind; epoch=$epoch; value=$value }))
}
function ReadDeviceProperty($map, [string]$property) {
    if ($null -eq $map) { return $null }
    try { return $propertyItem.GetValue($map, @($property)) } catch { return $null }
}
function ValidBattery($value) {
    if ($null -ne $value -and ($value -is [byte] -or $value -is [uint32] -or $value -is [int]) -and
        $value -ge 0 -and $value -le 100) { return [int]$value }
    return $null
}
function SelectHeadset($devices, $audio, $oldKey) {
    $containers = [BuddyHeadsetAudio]::BluetoothContainers()
    $ends = @()
    if ($null -ne $audio) { try { $ends = @($audio.Endpoints()) } catch {} }
    $choices = @{}
    foreach ($device in $devices) {
        $p = $device.Properties
        if ((ReadDeviceProperty $p 'System.Devices.Aep.IsConnected') -ne $true) { continue }
        if ($name -and $device.Name -ne $name) { continue }
        $address = ([string](ReadDeviceProperty $p 'System.Devices.Aep.DeviceAddress')) -replace '[:-]', ''
        $cid = [guid]::Empty
        $null = [guid]::TryParse([string](ReadDeviceProperty $p 'System.Devices.Aep.ContainerId'), [ref]$cid)
        $matched = @($ends | Where-Object {
            ($cid -ne [guid]::Empty -and $_.Container -eq $cid) -or
            ($address -and $containers.ContainsKey($address) -and $containers[$address].Contains($_.Container))
        } | Sort-Object @{Expression='IsDefault';Descending=$true}, @{Expression='IsHeadphone';Descending=$true}, Id)
        $end = if ($matched.Count) { $matched[0] } else { $null }
        $key = if ($address) { $address } elseif ($cid -ne [guid]::Empty) { $cid.ToString() } else { $device.Id }
        $category = ReadDeviceProperty $p 'System.Devices.Aep.Category'
        $known = ($category -match '^(Audio|Communication)\.Head(phone|set)s?(\.|$)') -or
                 @($matched | Where-Object IsHeadphone).Count -gt 0 -or $oldKey -eq $key
        if (!$name -and !$known) { continue }
        $battery = ValidBattery (ReadDeviceProperty $p $batteryKey)
        $pnpcid = if ($end) { $end.Container } elseif ($address -and $containers.ContainsKey($address)) {
            $containers[$address] | Sort-Object | Select-Object -First 1
        } else { [guid]::Empty }
        $entry = $choices[$key]
        if (!$entry) {
            $choices[$key] = @{ Key=$key; End=$end; Battery=$battery; Container=$pnpcid; Default=[bool]($end -and $end.IsDefault) }
        } else {
            if ($null -eq $entry.Battery) { $entry.Battery = $battery }
            if (!$entry.End -or ($end -and $end.IsDefault)) {
                $entry.End = $end; $entry.Container = $pnpcid; $entry.Default = [bool]($end -and $end.IsDefault)
            }
        }
    }
    return ($choices.Values | Sort-Object @{Expression={$_.Default};Descending=$true},
            @{Expression={$_.Key -eq $oldKey};Descending=$true}, @{Expression={$_.Key}} | Select-Object -First 1)
}

$audio = $null
try { $audio = New-Object BuddyHeadsetAudio } catch {}
$epoch = 0
$state = 'unknown'
$key = $null
$endpoint = $null
$nextScan = $nextAudio = $nextBattery = 0
$scans = $batteryScan = $null
try {
    while ($true) {
        $now = $clock.ElapsedMilliseconds
        if (!$scans -and $now -ge $nextScan) {
            $scans = @($selectors | ForEach-Object {
                $op = [Windows.Devices.Enumeration.DeviceInformation]::FindAllAsync($_, $properties,
                    [Windows.Devices.Enumeration.DeviceInformationKind]::AssociationEndpoint)
                $listTask.Invoke($null, @($op))
            })
            $nextScan = $now + 1000
        }
        if ($scans -and !@($scans | Where-Object { !$_.IsCompleted }).Count) {
            $devices = @($scans | Where-Object { !$_.IsFaulted -and !$_.IsCanceled } | ForEach-Object { $_.Result })
            $allSucceeded = !@($scans | Where-Object { $_.IsFaulted -or $_.IsCanceled }).Count
            $scans = $null
            $choice = SelectHeadset $devices $audio $key
            $newState = if ($choice) { 'connected' } elseif ($allSucceeded) { 'disconnected' } else { 'unknown' }
            if ($key -ne $choice.Key -or $state -ne $newState) {
                $epoch++
                $key = $choice.Key
                $nextBattery = 0
                $batteryScan = $null
            }
            $state = $newState
            $newEndpoint = if ($choice.End) { $choice.End.Id } else { $null }
            Emit 'conn' $epoch $state
            if ($newEndpoint -ne $endpoint -and $state -eq 'connected') { Emit 'audio' $epoch $null }
            $endpoint = $newEndpoint
            if ($choice -and $now -ge $nextBattery) {
                $nextBattery = $now + 15000
                $battery = $choice.Battery
                if ($null -eq $battery) {
                    try {
                        $sample = [BuddyHeadsetAudio]::ReadBluetoothBattery([string]$choice.Key, $choice.Container)
                        if ($sample -ge 0) { $battery = $sample }
                    } catch {}
                }
                if ($null -ne $battery) { Emit 'battery' $epoch $battery }
                elseif ($choice.Container -ne [guid]::Empty) {
                    try {
                        $op = [Windows.Devices.Enumeration.DeviceInformation]::CreateFromIdAsync(
                            $choice.Container.ToString('B'), $batteryProperties,
                            [Windows.Devices.Enumeration.DeviceInformationKind]::DeviceContainer)
                        $batteryScan = $itemTask.Invoke($null, @($op))
                    } catch { Emit 'battery' $epoch $null }
                } else { Emit 'battery' $epoch $null }
            }
        } elseif ($scans -and $now -gt $nextScan + 2000) {
            # Let the Python supervisor restart a wedged Windows query.
            break
        }
        if ($batteryScan -and $batteryScan.IsCompleted) {
            $battery = $null
            if (!$batteryScan.IsFaulted -and !$batteryScan.IsCanceled -and $batteryScan.Result) {
                $battery = ValidBattery (ReadDeviceProperty $batteryScan.Result.Properties $batteryKey)
            }
            Emit 'battery' $epoch $battery
            $batteryScan = $null
        }
        if ($now -ge $nextAudio) {
            if ($null -ne $audio) {
                $level = -1
                try { $level = $audio.Level($endpoint) } catch {}
                if ($state -eq 'connected') { Emit 'audio' $epoch $(if ($level -ge 0) { $level } else { $null }) }
            }
            $nextAudio = $now + 100
        }
        Start-Sleep -Milliseconds 20
    }
} finally { if ($null -ne $audio) { $audio.Dispose() } }
