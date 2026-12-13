$ErrorActionPreference = 'Continue'
try {
    # 加载 WinRT 蓝牙广告监听
    $watcherType = [Windows.Devices.Bluetooth.Advertisement.BluetoothLEAdvertisementWatcher]
} catch {
    Write-Output "WINRT_NOT_AVAILABLE: $($_.Exception.Message)"
    exit 0
}

$found = @{}
$watcher = New-Object Windows.Devices.Bluetooth.Advertisement.BluetoothLEAdvertisementWatcher
$job = Register-ObjectEvent -InputObject $watcher -EventName Received -Action {
    $b = $EventArgs.BluetoothAddress
    $mac = ($b -band 0xFFFFFFFFFFFF).ToString('X12')
    $name = $EventArgs.Advertisement.LocalName
    $rssi = $EventArgs.RawSignalStrengthInDBm
    $svc = ($EventArgs.Advertisement.ServiceUuids | ForEach-Object { $_.ToString() }) -join ','
    Write-Output "BLE_DEVICE MAC=$mac NAME='$name' RSSI=$rssi SERVICES=[$svc]"
}
$watcher.Start()
Write-Output "Scanning BLE for 10 seconds..."
Start-Sleep -Seconds 10
$watcher.Stop()
Start-Sleep -Seconds 1
Write-Output "DONE"
