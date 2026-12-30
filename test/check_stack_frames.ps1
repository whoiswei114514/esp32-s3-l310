param(
    [string]$Environment = 'l310_diagnostic'
)
$ErrorActionPreference = 'Stop'
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$elf = Join-Path $root ".pio\build\$Environment\firmware.elf"
$tools = Join-Path $env:USERPROFILE '.platformio\packages\toolchain-xtensa-esp32s3\bin'
$symbols = & (Join-Path $tools 'xtensa-esp32s3-elf-nm.exe') -n -C $elf
if ($LASTEXITCODE -ne 0) { throw 'ELF symbol inspection failed.' }
$checks = @(
    @{ Name = 'Probe::device'; Pattern = 'app::Probe::device\('; Limit = 512 },
    @{ Name = 'resetProbeRecord'; Pattern = 'l310::resetProbeRecord\('; Limit = 128 },
    @{ Name = 'inspectProbeConfiguration'; Pattern = 'l310::inspectProbeConfiguration\('; Limit = 256 },
    @{ Name = 'UsbPrinter::openDevice'; Pattern = 'UsbPrinter.*openDevice'; Limit = 1024 }
)
if ($Environment -eq 'l310_photo_test') {
    $checks = @(
        @{ Name = 'USB clientTask (inlined run/openDevice)'; Pattern = 'app::\(anonymous namespace\)::clientTask\('; Limit = 1024 },
        @{ Name = 'photo task'; Pattern = 'photo_test::.*::task\('; Limit = 512 },
        @{ Name = 'photo printPage'; Pattern = 'photo_test::.*::printPage\('; Limit = 512 },
        @{ Name = 'photo validatePage (includes SHA buffer)'; Pattern = 'photo_test::.*::validatePage\('; Limit = 2048 },
        @{ Name = 'photo decodePage'; Pattern = 'photo_test::.*::decodePage\('; Limit = 512 },
        @{ Name = 'inflatePrint'; Pattern = 'l310::inflatePrint\('; Limit = 512 },
        @{ Name = 'loop'; Pattern = '\bloop\(\)'; Limit = 1024 }
    )
}
if ($Environment -eq 'l310_production') {
    $checks = @(
        @{ Name = 'USB clientTask'; Pattern = 'app::\(anonymous namespace\)::clientTask\('; Limit = 1024 },
        @{ Name = 'setup'; Pattern = '\bsetup\(\)'; Limit = 2048 },
        @{ Name = 'loop'; Pattern = '\bloop\(\)'; Limit = 1024 },
        @{ Name = 'IPP initialization'; Pattern = 'raster_print::.*::initialize\('; Limit = 1024 },
        @{ Name = 'maintenance asset'; Pattern = 'raster_print::prepareMaintenanceTemplate\('; Limit = 2048 },
        @{ Name = 'dry renderer task'; Pattern = 'raster_print::.*::dryTask\('; Limit = 1024 },
        @{ Name = 'ESC/P2 band'; Pattern = 'l310::escp2::Page::passes\('; Limit = 512 },
        @{ Name = 'renderRaster'; Pattern = 'l310::renderRaster\('; Limit = 1024 },
        @{ Name = 'ESC/P2 scanline'; Pattern = 'l310::escp2::Page::push\('; Limit = 512 },
        @{ Name = 'IPP connection'; Pattern = '\bconn_thread\b'; Limit = 8192 },
        @{ Name = 'IPP listener'; Pattern = '\blisten_thread\b'; Limit = 2048 },
        @{ Name = 'raster decoder'; Pattern = '\braster_decode\b'; Limit = 1024 }
    )
}
$results = foreach ($check in $checks) {
    $symbol = @($symbols | Where-Object { $_ -match '\s[Tt]\s' -and $_ -match $check.Pattern }) | Select-Object -First 1
    if (-not $symbol -or $symbol -notmatch '^([0-9a-f]+)\s') {
        throw "Missing stack-budget symbol: $($check.Name)"
    }
    $address = [Convert]::ToUInt32($Matches[1], 16)
    $start = '--start-address=0x{0:x}' -f $address
    $stop = '--stop-address=0x{0:x}' -f ($address + 64)
    $assembly = & (Join-Path $tools 'xtensa-esp32s3-elf-objdump.exe') -d $start $stop $elf
    if ($LASTEXITCODE -ne 0) { throw 'ELF disassembly failed.' }
    $entry = @($assembly | Where-Object { $_ -match '\bentry\s+a1,\s+(0x[0-9a-f]+|\d+)' }) |
        Select-Object -First 1
    if (-not $entry -or $entry -notmatch '\bentry\s+a1,\s+(0x[0-9a-f]+|\d+)') {
        throw "Cannot determine Xtensa stack frame: $($check.Name)"
    }
    $sizeText = $Matches[1]
    $bytes = if ($sizeText.StartsWith('0x')) {
        [Convert]::ToUInt32($sizeText.Substring(2), 16)
    } else { [uint32]$sizeText }
    if ($bytes -gt $check.Limit) {
        throw "$($check.Name) uses $bytes stack bytes, exceeding $($check.Limit)"
    }
    [pscustomobject]@{ Function = $check.Name; StackFrameBytes = $bytes; Limit = $check.Limit; Passed = $true }
}
$results | ConvertTo-Json
