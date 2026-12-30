$ErrorActionPreference = 'Stop'
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$compiler = (Get-Command g++ -ErrorAction Stop).Source
$output = Join-Path $PSScriptRoot 'core_tests.exe'
& $compiler '-std=c++17' '-O2' '-Wall' '-Wextra' '-Werror' '-pthread' `
    "-I$(Join-Path $PSScriptRoot 'stubs')" "-I$(Join-Path $root 'include')" `
    (Join-Path $root 'src\core.cpp') (Join-Path $root 'src\probe_core.cpp') (Join-Path $root 'src\state.cpp') `
    (Join-Path $PSScriptRoot 'host_tests.cpp') '-o' $output
if ($LASTEXITCODE -ne 0) { throw 'Host test compilation failed.' }
& $output
if ($LASTEXITCODE -ne 0) { throw 'Host tests failed.' }
$photoOutput = Join-Path $PSScriptRoot 'photo_tests.exe'
& $compiler '-std=c++17' '-O2' '-Wall' '-Wextra' '-Werror' '-pthread' '-DAPP_PHOTO_TEST=1' `
    "-I$(Join-Path $PSScriptRoot 'stubs')" "-I$(Join-Path $root 'include')" `
    (Join-Path $root 'src\core.cpp') (Join-Path $root 'src\probe_core.cpp') (Join-Path $root 'src\state.cpp') `
    (Join-Path $PSScriptRoot 'host_tests.cpp') '-o' $photoOutput
if ($LASTEXITCODE -ne 0) { throw 'Photo transport test compilation failed.' }
& $photoOutput
if ($LASTEXITCODE -ne 0) { throw 'Photo transport tests failed.' }
$productionOutput = Join-Path $PSScriptRoot 'production_tests.exe'
& $compiler '-std=c++17' '-O2' '-Wall' '-Wextra' '-Werror' '-pthread' '-DAPP_PRODUCTION=1' `
    "-I$(Join-Path $PSScriptRoot 'stubs')" "-I$(Join-Path $root 'include')" `
    (Join-Path $root 'src\core.cpp') (Join-Path $root 'src\probe_core.cpp') (Join-Path $root 'src\state.cpp') `
    (Join-Path $PSScriptRoot 'host_tests.cpp') '-o' $productionOutput
if ($LASTEXITCODE -ne 0) { throw 'Production transport test compilation failed.' }
& $productionOutput
if ($LASTEXITCODE -ne 0) { throw 'Production transport tests failed.' }
$probeOutput = Join-Path $PSScriptRoot 'probe_tests.exe'
& $compiler '-std=c++17' '-O2' '-Wall' '-Wextra' '-Werror' '-pthread' '-DAPP_PROBE_ONLY=1' `
    "-I$(Join-Path $PSScriptRoot 'stubs')" "-I$(Join-Path $root 'include')" `
    (Join-Path $root 'src\core.cpp') (Join-Path $root 'src\probe_core.cpp') `
    (Join-Path $root 'src\state.cpp') (Join-Path $PSScriptRoot 'probe_tests.cpp') '-o' $probeOutput
if ($LASTEXITCODE -ne 0) { throw 'Probe test compilation failed.' }
& $probeOutput
if ($LASTEXITCODE -ne 0) { throw 'Probe tests failed.' }
$diagnosticOutput = Join-Path $PSScriptRoot 'diagnostic_tests.exe'
& $compiler '-std=c++17' '-O2' '-Wall' '-Wextra' '-Werror' '-pthread' `
    '-DAPP_PROBE_ONLY=1' '-DAPP_USB_DIAGNOSTIC=1' `
    "-I$(Join-Path $root 'include')" `
    (Join-Path $root 'src\core.cpp') (Join-Path $root 'src\probe_core.cpp') `
    (Join-Path $PSScriptRoot 'diagnostic_tests.cpp') '-o' $diagnosticOutput
if ($LASTEXITCODE -ne 0) { throw 'Diagnostic test compilation failed.' }
& $diagnosticOutput
if ($LASTEXITCODE -ne 0) { throw 'Diagnostic tests failed.' }
$otaOutput = Join-Path $PSScriptRoot 'wireless_ota_tests.exe'
& $compiler '-std=c++17' '-O2' '-Wall' '-Wextra' '-Werror' '-pthread' '-DAPP_PRODUCTION=1' `
    "-I$(Join-Path $PSScriptRoot 'stubs')" "-I$(Join-Path $root 'include')" `
    (Join-Path $root 'src\core.cpp') (Join-Path $root 'src\probe_core.cpp') `
    (Join-Path $root 'src\state.cpp') (Join-Path $PSScriptRoot 'wireless_ota_tests.cpp') '-o' $otaOutput
if ($LASTEXITCODE -ne 0) { throw 'Wireless OTA test compilation failed.' }
& $otaOutput
if ($LASTEXITCODE -ne 0) { throw 'Wireless OTA tests failed.' }
$logOutput = Join-Path $PSScriptRoot 'rolling_log_tests.exe'
& $compiler '-std=c++17' '-O2' '-Wall' '-Wextra' '-Werror' '-pthread' '-DAPP_PRODUCTION=1' `
    "-I$(Join-Path $PSScriptRoot 'stubs')" "-I$(Join-Path $root 'include')" `
    (Join-Path $root 'src\core.cpp') (Join-Path $root 'src\probe_core.cpp') `
    (Join-Path $root 'src\state.cpp') (Join-Path $root 'src\rolling_log_core.cpp') `
    (Join-Path $PSScriptRoot 'rolling_log_tests.cpp') '-o' $logOutput
if ($LASTEXITCODE -ne 0) { throw 'Rolling-log test compilation failed.' }
& $logOutput
if ($LASTEXITCODE -ne 0) { throw 'Rolling-log tests failed.' }
$quietOutput = Join-Path $PSScriptRoot 'quiet_hours_tests.exe'
& $compiler '-std=c++17' '-O2' '-Wall' '-Wextra' '-Werror' '-pthread' '-DAPP_PRODUCTION=1' `
    "-I$(Join-Path $PSScriptRoot 'stubs')" "-I$(Join-Path $root 'include')" `
    (Join-Path $root 'src\core.cpp') (Join-Path $root 'src\state.cpp') `
    (Join-Path $PSScriptRoot 'quiet_hours_tests.cpp') '-o' $quietOutput
if ($LASTEXITCODE -ne 0) { throw 'Quiet-hours test compilation failed.' }
& $quietOutput
if ($LASTEXITCODE -ne 0) { throw 'Quiet-hours tests failed.' }
$timerOutput = Join-Path $PSScriptRoot 'maintenance_timer_tests.exe'
$timerArgs = @('-std=c++17', '-O2', '-Wall', '-Wextra', '-Werror',
    "-I$(Join-Path $root 'include')",
    (Join-Path $root 'src\core.cpp'), (Join-Path $PSScriptRoot 'maintenance_timer_tests.cpp'),
    '-o', $timerOutput)
& $compiler @timerArgs
if ($LASTEXITCODE -ne 0) { throw 'Maintenance timer test compilation failed.' }
& $timerOutput
if ($LASTEXITCODE -ne 0) { throw 'Maintenance timer tests failed.' }
$recoveryOutput = Join-Path $PSScriptRoot 'recovery_tests.exe'
& $compiler '-std=c++17' '-O2' '-pthread' '-DAPP_PRODUCTION=1' `
  "-I$PSScriptRoot/stubs" "-I$root/include" "$root/src/core.cpp" "$root/src/state.cpp" `
  "$PSScriptRoot/recovery_tests.cpp" '-o' $recoveryOutput
if ($LASTEXITCODE -ne 0) { throw 'Recovery compilation failed.' }
& $recoveryOutput
if ($LASTEXITCODE -ne 0) { throw 'Recovery tests failed.' }
